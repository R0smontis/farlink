#include "farlink_native_plugin.h"

#include <flutter/flutter_engine.h>
#include <flutter/plugin_registrar.h>
#include <flutter/plugin_registrar_windows.h>
#include <flutter/standard_method_codec.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <limits>
#include <mutex>
#include <new>
#include <unordered_map>
#include <utility>
#include <vector>

#include "farlink_core.h"

namespace {
constexpr char kNativeChannel[] = "cn.farlink.app/native";
constexpr size_t kMaximumTextureBytes = 512u * 1024u * 1024u;

using VideoCallbackSetter =
    void(__cdecl*)(FarlinkCore*, FarlinkVideoFrameCallback, void*);

struct PixelFrame {
  size_t width = 0;
  size_t height = 0;
  std::vector<uint8_t> rgba;
};

struct PixelBufferLease {
  std::shared_ptr<const PixelFrame> frame;
  FlutterDesktopPixelBuffer buffer{};
};

void ReleasePixelBuffer(void* context) {
  delete static_cast<PixelBufferLease*>(context);
}

uint8_t ClampByte(int value) {
  return static_cast<uint8_t>(value < 0 ? 0 : value > 255 ? 255 : value);
}

// Flutter uploads kFlutterDesktopPixelBufferTexture as GL_RGBA, not BGRA.
// The ABI provides contiguous studio-range NV12 planes with the same stride.
bool ConvertNv12ToRgba(const uint8_t* nv12, size_t width, size_t height,
                       size_t pixel_count, uint8_t* rgba) {
  if (!nv12 || !rgba) return false;
  const uint8_t* y_plane = nv12;
  const uint8_t* uv_plane = nv12 + pixel_count;
  for (size_t row = 0; row < height; ++row) {
    const uint8_t* y_row = y_plane + row * width;
    const uint8_t* uv_row = uv_plane + (row / 2) * width;
    uint8_t* dst = rgba + row * width * 4;
    for (size_t col = 0; col < width; col += 2) {
      const int u = static_cast<int>(uv_row[col]) - 128;
      const int v = static_cast<int>(uv_row[col + 1]) - 128;
      for (size_t dx = 0; dx < 2; ++dx) {
        const int y = std::max(0, static_cast<int>(y_row[col + dx]) - 16);
        const int c = 298 * y;
        dst[(col + dx) * 4] = ClampByte((c + 409 * v + 128) >> 8);
        dst[(col + dx) * 4 + 1] =
            ClampByte((c - 100 * u - 208 * v + 128) >> 8);
        dst[(col + dx) * 4 + 2] = ClampByte((c + 516 * u + 128) >> 8);
        dst[(col + dx) * 4 + 3] = 255;
      }
    }
  }
  return true;
}

class VideoTextureState final {
 public:
  VideoTextureState(flutter::TextureRegistrar* registrar, std::string remote_id)
      : registrar_(registrar), remote_id_(std::move(remote_id)) {}

  void SetTextureId(int64_t texture_id) {
    std::lock_guard lock(mutex_);
    texture_id_ = texture_id;
  }

  void Deactivate() {
    std::lock_guard lock(mutex_);
    active_ = false;
    latest_frame_.reset();
  }

  const FlutterDesktopPixelBuffer* CopyPixelBuffer() {
    std::lock_guard lock(mutex_);
    if (!active_ || !latest_frame_) return nullptr;
    auto* lease = new (std::nothrow) PixelBufferLease;
    if (!lease) return nullptr;
    lease->frame = latest_frame_;
    lease->buffer.buffer = lease->frame->rgba.data();
    lease->buffer.width = lease->frame->width;
    lease->buffer.height = lease->frame->height;
    lease->buffer.release_callback = ReleasePixelBuffer;
    lease->buffer.release_context = lease;
    return &lease->buffer;
  }

  void Submit(const char* remote_id, const uint8_t* nv12, size_t nv12_size,
              int32_t width, int32_t height) {
    if (!remote_id || remote_id_ != remote_id || !nv12 ||
        width <= 0 || height <= 0 || (width & 1) || (height & 1) ||
        width > 16384 || height > 16384) {
      return;
    }
    const size_t w = static_cast<size_t>(width);
    const size_t h = static_cast<size_t>(height);
    if (w > std::numeric_limits<size_t>::max() / h) return;
    const size_t pixels = w * h;
    if (pixels > std::numeric_limits<size_t>::max() / 4 ||
        pixels > std::numeric_limits<size_t>::max() - pixels / 2) {
      return;
    }
    const size_t nv12_required = pixels + pixels / 2;
    const size_t rgba_size = pixels * 4;
    if (nv12_size < nv12_required || rgba_size > kMaximumTextureBytes) return;

    std::lock_guard lock(mutex_);
    if (!active_ || !registrar_) return;

    std::shared_ptr<PixelFrame> writable;
    for (auto& frame : frame_pool_) {
      if (!frame) {
        frame = std::make_shared<PixelFrame>();
        writable = frame;
        break;
      }
      const long owners = frame == latest_frame_ ? 2 : 1;
      if (frame.use_count() <= owners) {
        writable = frame;
        break;
      }
    }
    if (!writable) return;
    if (writable->rgba.size() != rgba_size) {
      writable->rgba.resize(rgba_size);
    }
    if (!ConvertNv12ToRgba(nv12, w, h, pixels, writable->rgba.data())) return;
    writable->width = w;
    writable->height = h;
    latest_frame_ = std::move(writable);

    // Serialize against Deactivate(): after it returns no producer can touch
    // the registrar, even if the core had already snapshotted our callback.
    registrar_->MarkTextureFrameAvailable(texture_id_);
  }

 private:
  std::mutex mutex_;
  flutter::TextureRegistrar* registrar_ = nullptr;
  const std::string remote_id_;
  int64_t texture_id_ = -1;
  bool active_ = true;
  std::array<std::shared_ptr<PixelFrame>, 3> frame_pool_{};
  std::shared_ptr<PixelFrame> latest_frame_;
};

class VideoRegistrationRegistry final {
 public:
  static VideoRegistrationRegistry& Instance() {
    static VideoRegistrationRegistry registry;
    return registry;
  }

  uintptr_t Insert(const std::shared_ptr<VideoTextureState>& state) {
    std::lock_guard lock(mutex_);
    const auto token = ++last_token_;
    states_.emplace(token, state);
    return token;
  }

  void Remove(uintptr_t token) {
    std::lock_guard lock(mutex_);
    states_.erase(token);
  }

  std::shared_ptr<VideoTextureState> Find(uintptr_t token) {
    std::lock_guard lock(mutex_);
    const auto found = states_.find(token);
    return found == states_.end() ? nullptr : found->second;
  }

 private:
  std::mutex mutex_;
  uintptr_t last_token_ = 0;
  std::unordered_map<uintptr_t, std::shared_ptr<VideoTextureState>> states_;
};

void __cdecl OnVideoFrame(void* user_data, const char* remote_id,
                          int32_t width, int32_t height,
                          const uint8_t* nv12_data, size_t nv12_size,
                          void* /* native_pixel_buffer */, uint64_t /* sequence */) {
  auto state = VideoRegistrationRegistry::Instance().Find(
      reinterpret_cast<uintptr_t>(user_data));
  if (state) state->Submit(remote_id, nv12_data, nv12_size, width, height);
}

const flutter::EncodableValue* FindValue(const flutter::EncodableMap& map,
                                         const char* key) {
  const auto found = map.find(flutter::EncodableValue(std::string(key)));
  return found == map.end() ? nullptr : &found->second;
}

bool ReadString(const flutter::EncodableMap& map, const char* key,
                std::string* output) {
  const auto* value = FindValue(map, key);
  if (!value) return false;
  const auto* text = std::get_if<std::string>(value);
  if (!text) return false;
  *output = *text;
  return true;
}

bool ReadInt64(const flutter::EncodableMap& map, const char* key,
               int64_t* output) {
  const auto* value = FindValue(map, key);
  if (!value) return false;
  if (const auto* number = std::get_if<int64_t>(value)) {
    *output = *number;
    return true;
  }
  if (const auto* number = std::get_if<int32_t>(value)) {
    *output = *number;
    return true;
  }
  return false;
}
}  // namespace

struct FarlinkNativePlugin::VideoRegistration {
  FarlinkCore* core = nullptr;
  VideoCallbackSetter setter = nullptr;
  int64_t texture_id = -1;
  uintptr_t token = 0;
  std::shared_ptr<VideoTextureState> state;
  std::shared_ptr<flutter::TextureVariant> texture;
};

FarlinkNativePlugin::FarlinkNativePlugin(flutter::FlutterEngine* engine) {
  if (!engine) return;
  const auto registrar_ref = engine->GetRegistrarForPlugin("FarlinkNativePlugin");
  auto* registrar = flutter::PluginRegistrarManager::GetInstance()
                        ->GetRegistrar<flutter::PluginRegistrarWindows>(registrar_ref);
  texture_registrar_ = registrar->texture_registrar();
  channel_ = std::make_unique<flutter::MethodChannel<flutter::EncodableValue>>(
      engine->messenger(), kNativeChannel,
      &flutter::StandardMethodCodec::GetInstance());
  channel_->SetMethodCallHandler(
      [this](const auto& call, auto result) {
        HandleMethodCall(call, std::move(result));
      });
}

FarlinkNativePlugin::~FarlinkNativePlugin() {
  if (channel_) channel_->SetMethodCallHandler(nullptr);
  while (!registrations_.empty()) {
    UnregisterVideoTexture(registrations_.begin()->first, false);
  }
}

void FarlinkNativePlugin::HandleMethodCall(
    const flutter::MethodCall<flutter::EncodableValue>& call,
    std::unique_ptr<flutter::MethodResult<flutter::EncodableValue>> result) {
  const auto* args = call.arguments();
  const auto* map = args ? std::get_if<flutter::EncodableMap>(args) : nullptr;
  if (call.method_name() == "registerVideoTexture") {
    std::string remote_id;
    int64_t core_address = 0;
    int64_t setter_address = 0;
    if (!map || !ReadString(*map, "remoteId", &remote_id) || remote_id.empty() ||
        remote_id.find('\0') != std::string::npos ||
        !ReadInt64(*map, "coreHandleAddress", &core_address) ||
        !ReadInt64(*map, "videoCallbackSetterAddress", &setter_address)) {
      result->Success(flutter::EncodableValue());
      return;
    }
    const int64_t texture_id =
        RegisterVideoTexture(remote_id, core_address, setter_address);
    if (texture_id < 0) {
      result->Success(flutter::EncodableValue());
      return;
    }
    result->Success(flutter::EncodableValue(texture_id));
    return;
  }

  if (call.method_name() == "unregisterVideoTexture") {
    std::string remote_id;
    if (map && ReadString(*map, "remoteId", &remote_id)) {
      UnregisterVideoTexture(remote_id, true);
    }
    result->Success();
    return;
  }
  result->NotImplemented();
}

int64_t FarlinkNativePlugin::RegisterVideoTexture(
    const std::string& remote_id, int64_t core_address,
    int64_t setter_address) {
  if (!texture_registrar_ || core_address <= 0 || setter_address <= 0) return -1;
  auto* core = reinterpret_cast<FarlinkCore*>(
      static_cast<uintptr_t>(core_address));
  auto setter = reinterpret_cast<VideoCallbackSetter>(
      static_cast<uintptr_t>(setter_address));

  const auto existing = registrations_.find(remote_id);
  if (existing != registrations_.end()) {
    if (existing->second->core == core && existing->second->setter == setter) {
      return existing->second->texture_id;
    }
    UnregisterVideoTexture(remote_id, existing->second->core == core);
  }

  auto registration = std::make_shared<VideoRegistration>();
  registration->core = core;
  registration->setter = setter;
  registration->state = std::make_shared<VideoTextureState>(texture_registrar_, remote_id);
  registration->texture = std::make_shared<flutter::TextureVariant>(
      std::in_place_type<flutter::PixelBufferTexture>,
      [state = registration->state](size_t /* width */, size_t /* height */) {
        return state->CopyPixelBuffer();
      });
  registration->texture_id = texture_registrar_->RegisterTexture(
      registration->texture.get());
  if (registration->texture_id < 0) return -1;

  registration->state->SetTextureId(registration->texture_id);
  registration->token = VideoRegistrationRegistry::Instance().Insert(registration->state);
  registrations_.emplace(remote_id, registration);
  setter(core, OnVideoFrame, reinterpret_cast<void*>(registration->token));
  return registration->texture_id;
}

void FarlinkNativePlugin::UnregisterVideoTexture(const std::string& remote_id,
                                                 bool detach_core) {
  const auto found = registrations_.find(remote_id);
  if (found == registrations_.end()) return;
  auto registration = std::move(found->second);
  registrations_.erase(found);

  // Mark inactive before removing the registry entry or detaching the core.
  // An already-snapshotted callback only uses this shared state and never
  // dereferences its userdata, so this also closes the unregister race.
  registration->state->Deactivate();
  VideoRegistrationRegistry::Instance().Remove(registration->token);
  if (detach_core) registration->setter(registration->core, nullptr, nullptr);

  auto texture = std::move(registration->texture);
  if (texture_registrar_ && registration->texture_id >= 0) {
    texture_registrar_->UnregisterTexture(
        registration->texture_id,
        [texture = std::move(texture)]() mutable { texture.reset(); });
  }
}
