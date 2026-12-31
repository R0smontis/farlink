#include <jni.h>
#include <android/native_window_jni.h>
#include <libyuv.h>
#include <minirtc.h>
#include <android_ice_network.h>
#include <arpa/inet.h>
#include <remote_action.h>
#include <mobile_cursor.h>
#include <gamepad_wire.h>
#include <stream_names.h>
#include <display_stream_id.h>
#include <nlohmann/json.hpp>
#include <atomic>
#include <algorithm>
#include <cstring>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <stdexcept>
#include <vector>
#include "android_host.h"
#include "controller_protocol.h"
#include "display_invite.h"
#include "lan_identity.h"
#include "mobile_direct_connection.h"
#include "../../../libs/controller/include/mobile_device_trust.h"
#include "file_transfer_session.h"
#include <file_transfer_network.h>
#include "latest_frame_worker.h"
#include "video_picture.h"
#include "video_timing.h"
#include "rd_log.h"

namespace {
using namespace crossdesk;
using nlohmann::json;
JavaVM* vm = nullptr;
struct Environment {
  JNIEnv* env = nullptr;
  bool attached = false;
  Environment() {
    if (vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) != JNI_OK) {
      attached = vm->AttachCurrentThread(&env, nullptr) == JNI_OK;
    }
  }
  ~Environment() { if (attached) vm->DetachCurrentThread(); }
};
std::string String(JNIEnv* env, jstring value) {
  if (!value) return {};
  const char* bytes = env->GetStringUTFChars(value, nullptr);
  std::string result = bytes ? bytes : "";
  if (bytes) env->ReleaseStringUTFChars(value, bytes);
  return result;
}
std::string ControllerLabel(JNIEnv* env, jbyteArray label) {
  const auto size = label ? env->GetArrayLength(label) : 0;
  if (size < 1 || size > 63) return "Android";
  std::string value(size, 0);
  env->GetByteArrayRegion(label, 0, size, reinterpret_cast<jbyte*>(value.data()));
  return value;
}
struct Session;
using android_controller::VideoPicture;
void RenderVideo(Session* s, VideoPicture picture);
struct CallbackContext { Session* owner; bool controller; };
struct Session {
  jobject owner = nullptr;
  jmethodID event_method = nullptr, audio_method = nullptr, frame_method = nullptr;
  mobile_controller::DirectConnection direct;
  mobile_controller::MobileDeviceLogin identity_login_exchange, controller_login_exchange;
  MiniRtcPeerPtr* identity = nullptr;
  // Published only during a local, explicitly initiated wait.
  std::shared_ptr<android_host::Gate> incoming;
  MiniRtcPeerPtr* controller = nullptr;
  CallbackContext identity_context{this, false}, controller_context{this, true};
  std::string host, log_path, custom_ca_path, identity_login, controller_login, remote, controller_label;
  std::string client_info;
  std::unique_ptr<mobile_controller::DeviceTrustIdentity> trust;
  int port;
  std::atomic<bool> stopping{false};
  bool account_trust_only = false;
  std::atomic<uint32_t> expected_file{0};
  std::atomic<uint32_t> sending_file{0};
  std::atomic<uint64_t> signal_generation{0};
  std::atomic<int> signal_status{-1};
  std::atomic<int> display{0};
  std::atomic<bool> surface_ready{false};
  std::atomic<uint64_t> video_generation{0};
  std::mutex render_mutex;
  ANativeWindow* window = nullptr;
  uint32_t width = 0, height = 0;
  bool surface_hdr = false;
  uint64_t frame_id = 0;
  std::optional<VideoPicture> surface_picture;
  void DetachDecoderSurface() {
    if (surface_picture) surface_picture->RenderSurface(nullptr);
    surface_picture.reset();
  }
  std::set<int> pressed_keys;
  unsigned pressed_buttons = 0;
  std::atomic<bool> supports_mouse_side_buttons{false};
  std::atomic<uint64_t> gamepad_ticket{0};
  uint32_t gamepad_sequence = 0;
  float pointer_x = .5f, pointer_y = .5f;
  std::mutex wallpaper_chunk_mutex;
  uint64_t wallpaper_chunk_id = 0;
  int wallpaper_chunk_w = 0, wallpaper_chunk_h = 0;
  size_t wallpaper_chunk_total = 0, wallpaper_chunk_received = 0;
  std::vector<std::string> wallpaper_chunks;
  android_controller::LatestFrameWorker<VideoPicture> renderer{
      [this](VideoPicture picture) { RenderVideo(this, std::move(picture)); }};
  const std::shared_ptr<file_transfer::FilePacer> file_pacer = std::make_shared<file_transfer::FilePacer>();
  std::vector<char> file_packet;
  android_controller::FileTransferSession files{
      [this](const char* stream, const char* data, size_t size) {
        return controller && !stopping
            ? MiniRtcSendReliableDataFrame(controller, data, size, stream) : -1;
      },
      [this](const std::string& name, double progress, bool sending, const std::string& path) {
        const auto id = sending ? sending_file.load() : expected_file.load();
        if (id) Event(10, {{"file_id", id}, {"name", name}, {"progress", progress},
                          {"sending", sending}, {"path", path}});
      }};

  void Event(int type, const char* data, size_t size) {
    if (stopping || !owner || !event_method || !data || size > 4 * 1024 * 1024) return;
    Environment scope;
    if (!scope.env) return;
    jbyteArray bytes = scope.env->NewByteArray(static_cast<jsize>(size));
    if (!bytes) return;
    scope.env->SetByteArrayRegion(bytes, 0, size, reinterpret_cast<const jbyte*>(data));
    scope.env->CallVoidMethod(owner, event_method, type, bytes);
    scope.env->DeleteLocalRef(bytes);
    if (scope.env->ExceptionCheck()) scope.env->ExceptionClear();
  }
  void Event(int type, const json& value) {
    const std::string data = value.dump(-1, ' ', false, json::error_handler_t::replace); Event(type, data.data(), data.size());
  }
  void Send(const char* stream, const std::string& data) {
    if (controller && !stopping && !data.empty())
      MiniRtcSendReliableDataFrame(controller, data.data(), data.size(), stream);
  }
  void Surface(JNIEnv* env, jobject surface) {
    std::lock_guard<std::mutex> lock(render_mutex);
    ++video_generation;
    surface_ready = false;
    renderer.Clear();
    DetachDecoderSurface();
    if (window) ANativeWindow_release(window);
    window = surface ? ANativeWindow_fromSurface(env, surface) : nullptr;
    surface_ready = window != nullptr;
    width = height = 0;
  }
  void ReleaseInput() {
    if (!controller) return;
    for (int key : pressed_keys) {
      RemoteAction action{}; action.type = keyboard;
      action.k = {static_cast<size_t>(key), 0, false, key_up};
      const auto data = action.to_json();
      MiniRtcSendReliableDataFrame(controller, data.data(), data.size(), kKeyboardStream);
    }
    for (int button = 0; button < kMouseButtonCount; ++button) {
      if (!(pressed_buttons & (1u << button))) continue;
      RemoteAction action{}; action.type = mouse;
      action.m = {pointer_x, pointer_y, 0, kMouseButtons[button].up};
      const auto data = action.to_json();
      MiniRtcSendReliableDataFrame(controller, data.data(), data.size(), kMouseStream);
    }
    pressed_keys.clear();
    pressed_buttons = 0;
  }
  ~Session() {
    // Stop callbacks before releasing input or tearing down peers. The peer
    // handles remain valid until MiniRtcDestroyPeer returns, so the final
    // releases can still be queued without using the normal stopping guard.
    stopping = true;
    ReleaseInput();
    renderer.Stop();
    if (controller) {
      if (remote.find(':') != std::string::npos) direct.Stop();
      else MiniRtcLeaveConnection(controller, remote.c_str());
      MiniRtcDestroyPeer(&controller);
    }
    if (identity) MiniRtcDestroyPeer(&identity);
    mobile_controller::DeviceTrustIdentity::ClearSecret(identity_login);
    Environment scope;
    Surface(scope.env, nullptr);
    if (scope.env && owner) scope.env->DeleteGlobalRef(owner);
  }
};

void Signal(MiniRtcSignalStatus status, const char*, size_t, void* user) {
  auto* ctx = static_cast<CallbackContext*>(user);
  if (!ctx || !ctx->owner || ctx->owner->stopping) return;
  if (!ctx->controller && status == MiniRtcSignalStatus::MiniRtcSignalConnected &&
      !ctx->owner->stopping && ctx->owner->identity) {
    // Report after every identity login, including reconnects. The server
    // ignores client_info sent through the temporary C- controller peer.
    const auto& info = ctx->owner->client_info;
    MiniRtcSendSignalMessage(ctx->owner->identity, info.data(), info.size());
  }
  if (!ctx->controller && ctx->owner->signal_status.exchange(status) != status)
    ++ctx->owner->signal_generation;
  const auto generation = ctx->owner->signal_generation.load();
  ctx->owner->Event(1, {{"controller", ctx->controller}, {"status", status}, {"generation", generation}});
}
int SignalExchange(MiniRtcSignalExchangeStage stage, const char* data, size_t size,
                   char* response, size_t capacity, void* user) {
  auto* ctx = static_cast<CallbackContext*>(user);
  if (!ctx || !ctx->owner || ctx->owner->stopping || !data) return -1;
  if (ctx->controller && stage == MiniRtcSignalExchangeStage::PrepareLogin) {
    // The controller transport is open. Do not expose the login payload.
    ctx->owner->Event(13, json::object());
  }
  auto& exchange = ctx->controller ? ctx->owner->controller_login_exchange
                                   : ctx->owner->identity_login_exchange;
  return exchange.Exchange(stage, std::string_view(data, size), ctx->owner->trust.get(),
                           response, capacity);
}
void SignalMessage(const char* data, size_t size, void* user) {
  auto* ctx = static_cast<CallbackContext*>(user);
  if (!ctx || !ctx->owner || ctx->owner->stopping || ctx->controller || !data || !size || size > 1024 * 1024) return;
  const auto generation = ctx->owner->signal_generation.load();
  auto message = json::parse(data, data + size, nullptr, false);
  if (!message.is_object() || !message.contains("type") || !message["type"].is_string()) return;
  const auto type = message["type"].get<std::string>();
  if (type == "presence" || type == "presence_update") {
    message["generation"] = generation;
    ctx->owner->Event(9, message);
  } else if ((type == "account_control_activity" || type == "account_control_policy_changed") && size <= 16384 &&
             ctx->owner->signal_status == MiniRtcSignalConnected) {
    ctx->owner->Event(14, {{"generation", generation}, {"activity", message}});
  } else if (type == "display_invite" || type == "account_device_updated") {
    auto* s = ctx->owner;
    if (!s->identity || !s->trust || s->signal_status != MiniRtcSignalConnected ||
        s->signal_generation != generation) return;
    auto invite = mobile_controller::VerifiedDisplayInvite(message, s->trust->PublicKey());
    if (invite && s->signal_status == MiniRtcSignalConnected && s->signal_generation == generation)
      s->Event(12, {{"generation", generation}, {"invite", *invite}});
  }
}
void Connection(MiniRtcConnectionStatus status, const char* id, size_t size, void* user) {
  auto* ctx = static_cast<CallbackContext*>(user);
  if (!ctx || !ctx->owner || ctx->owner->stopping) return;
  if (!ctx->controller && status == MiniRtcConnectionConnected && id && size && size <= 256) {
    auto* s = ctx->owner;
    const std::string remote(id, size);
    const auto instance = MiniRtcGetConnectedPeerInstance(s->identity, remote.c_str());
    const auto incoming = std::atomic_load(&s->incoming);
    if (instance && (!incoming || !incoming->Connect(false, instance, remote))) {
      // Retire on the serialized RTC executor, never on the ICE callback thread.
      s->Event(11, {{"id", remote}, {"instance", instance}});
    }
  }
  if (ctx->controller && !ctx->owner->direct.Status(status)) ctx->owner->Event(2, {{"status", status}});
}
void Network(const char* id, size_t size, MiniRtcTraversalMode mode,
             const MiniRtcNetTrafficStats* stats, const char*, size_t, void* user) {
  auto* ctx = static_cast<CallbackContext*>(user);
  if (!ctx || !ctx->owner || ctx->owner->stopping) return;
  if (!ctx->controller && mode == MiniRtcTraversalUnknown && id && size) {
    ctx->owner->Event(3, id, size);
  } else if (ctx->controller && stats) {
    if (mode != MiniRtcTraversalUnknown)
      ctx->owner->file_pacer->Observe(file_transfer::TransferNetwork(mode, *stats));
    ctx->owner->Event(7, android_controller::NetworkReport(*stats, mode));
  }
}
void Data(const char* data, size_t size, const char* id, size_t id_size,
          const char* stream, size_t stream_size, void* user) {
  auto* ctx = static_cast<CallbackContext*>(user);
  if (ctx && !ctx->controller && ctx->owner && !ctx->owner->stopping) {
    const auto incoming = std::atomic_load(&ctx->owner->incoming);
    if (!incoming || !id || !id_size || id_size > 160 || !stream || !data) return;
    const auto instance = MiniRtcGetConnectedPeerInstance(ctx->owner->identity,
                                                         std::string(id, id_size).c_str());
    if (instance) incoming->Receive(false, instance, {stream, stream_size}, {data, size});
    return;
  }
  constexpr size_t kMaxWallpaperControlBytes = 2200 * 1024;
  if (!ctx || !ctx->owner || ctx->owner->stopping || !ctx->controller || !data || !stream || size > kMaxWallpaperControlBytes) return;
  const std::string name(stream, stream_size);
  if (name == kDataStream) {
    if (mobile_cursor::IsPosition({data, size})) ctx->owner->Event(15, data, size);
    return;
  }
  if (name == kMouseStream) {
    if (size > kMaxCursorImageEncodedBytes + 2048) return;
    RemoteAction action{};
    if (action.from_json(std::string(data, size))) {
      auto bytes = mobile_cursor::Appearance(action);
      if (!bytes.empty()) ctx->owner->Event(16, bytes.data(), bytes.size());
      FreeRemoteAction(action);
    }
    return;
  }
  if (name == kFileStream) {
    if (size > kMaxClipboardBytes) return;
    const auto expected = ctx->owner->expected_file.load();
    FileChunkView chunk;
    if (expected && DecodeFileChunk(data, size, &chunk) && chunk.header.file_id == expected)
      ctx->owner->files.Receive(data, size);
    return;
  }
  if (name == kFileFeedbackStream) {
    if (size > kMaxClipboardBytes) return;
    ctx->owner->files.Ack(data, size);
    return;
  }
  if (name == kControlStream) {
    const auto message = json::parse(data, data + size, nullptr, false);
    if (message.is_object() && size <= 512 &&
        message.value("type", json{}) == "host_restarting" &&
        message.value("reason", json{}) == "update") {
      ctx->owner->Event(4, data, size);
      return;
    }
    if (message.is_object() && message.value("type", json{}) == "host_disconnect") {
      // Distinguish an explicit removal from the transport bye after an update.
      ctx->owner->Event(4, json{{"type", "host_disconnect"}});
      ctx->owner->Event(2, {{"status", MiniRtcConnectionClosed}, {"reason", "RemoteClosed"}});
      return;
    }
    if (ctx->owner->account_trust_only && message.is_object() &&
        (message.value("type", json{}) == "desktop_wallpaper_preview" ||
         message.value("type", json{}) == "desktop_wallpaper_preview_chunk")) return;
    if (message.is_object() && message.value("type", json{}) == "desktop_wallpaper_preview") {
      ctx->owner->Event(4, data, size);
      return;
    }
    if (message.is_object() && (message.value("type", json{}) == "automation_result" ||
                                message.value("type", json{}) == "file_browser" ||
                                message.value("type", json{}) == "deskhub_preview_status")) {
      if (size <= 131072) {
        ctx->owner->Event(4, data, size);
      }
      return;
    }
    if (message.is_object() && message.value("type", json{}) == "desktop_wallpaper_preview_chunk") {
      const uint64_t id = message.value("id", uint64_t{0});
      const size_t idx = message.value("index", size_t{0});
      const size_t total = message.value("total", size_t{0});
      const int w = message.value("width", 0);
      const int h = message.value("height", 0);
      const std::string piece = message.value("data", std::string{});
      if (id && total > 0 && total <= 64 && idx < total && w > 0 && h > 0 && !piece.empty()) {
        std::string completed;
        {
          std::lock_guard<std::mutex> lock(ctx->owner->wallpaper_chunk_mutex);
          auto* b = ctx->owner;
          if (b->wallpaper_chunk_id != id || b->wallpaper_chunk_total != total) {
            b->wallpaper_chunk_id = id;
            b->wallpaper_chunk_w = w;
            b->wallpaper_chunk_h = h;
            b->wallpaper_chunk_total = total;
            b->wallpaper_chunk_received = 0;
            b->wallpaper_chunks.assign(total, {});
          }
          if (b->wallpaper_chunks[idx].empty()) {
            b->wallpaper_chunks[idx] = piece;
            ++b->wallpaper_chunk_received;
          }
          if (b->wallpaper_chunk_received == b->wallpaper_chunk_total) {
            std::string joined;
            for (const auto& c : b->wallpaper_chunks) joined.append(c);
            completed = json{{"type", "desktop_wallpaper_preview"}, {"mime", "image/jpeg"},
                             {"width", b->wallpaper_chunk_w}, {"height", b->wallpaper_chunk_h},
                             {"data_b64", std::move(joined)}}.dump();
            b->wallpaper_chunk_id = 0;
            b->wallpaper_chunks.clear();
          }
        }
        if (!completed.empty()) {
          ctx->owner->Event(4, completed.data(), completed.size());
        }
      }
      return;
    }
    if (size > kMaxClipboardBytes) return;


    if (message.is_object() && message.value("type", json{}) == "device_trust_rejected") {
      const auto value = message.find("reason");
      const std::string reason = value != message.end() && value->is_string()
          ? value->get<std::string>() : "rejected";
      const bool policy_failure = reason == "remote_assistance_disabled" ||
          reason == "confirmation_denied" || reason == "confirmation_timeout";
      ctx->owner->Event(2, {{"status", policy_failure ? MiniRtcConnectionFailed
                                                   : MiniRtcConnectionIncorrectPassword},
                             {"trust_reason", reason}});
      return;
    }
    if (auto proof = ctx->owner->trust->ChallengeResponse(std::string_view(data, size),
            ctx->owner->controller_login.size() > 2
                ? ctx->owner->controller_login.substr(2) : "android", ctx->owner->controller_label)) {
      ctx->owner->Send(kControlStream, *proof);
      return;
    }
    // RemoteAction serializes restored only for request zero. Never turn a
    // contradictory restoration into a completion of a pending local command.
    const auto vd = message.find("virtual_display");
    if (vd != message.end() && vd->is_object() && vd->value("restored", json{}) == true &&
        vd->value("request_id", json{}) != 0) return;
    RemoteAction action{};
    if (action.from_json(std::string(data, size))) {
      if (action.type == ControlType::host_infomation) {
        ctx->owner->supports_mouse_side_buttons = action.i.supports_mouse_side_buttons;
        ctx->owner->gamepad_ticket = action.i.gamepad_ticket;
      }
      const auto message = action.to_json();
      ctx->owner->Event(4, message.data(), message.size());
      FreeRemoteAction(action);
    }
  }
  if (name == kClipboardStream) ctx->owner->Event(6, data, size);
}
void Audio(const char* data, size_t size, const char*, size_t,
           const char*, size_t, void* user) {
  auto* ctx = static_cast<CallbackContext*>(user);
  if (!ctx || !ctx->owner || ctx->owner->stopping || !ctx->controller || !data || !size || size > 23040) return;
  auto* s = ctx->owner;
  if (!s->owner || !s->audio_method) return;
  Environment scope;
  if (!scope.env) return;
  auto bytes = scope.env->NewByteArray(size);
  if (!bytes) return;
  scope.env->SetByteArrayRegion(bytes, 0, size, reinterpret_cast<const jbyte*>(data));
  scope.env->CallVoidMethod(s->owner, s->audio_method, bytes);
  scope.env->DeleteLocalRef(bytes);
  if (scope.env->ExceptionCheck()) scope.env->ExceptionClear();
}
void Video(const MiniRtcVideoFrame* frame, const char*, size_t,
           const char* stream, size_t stream_size, void* user) {
  auto* ctx = static_cast<CallbackContext*>(user);
  if (!ctx || !ctx->owner || ctx->owner->stopping || !ctx->controller || !frame || !stream) return;
  auto* s = ctx->owner;
  const auto generation = s->video_generation.load();
  const auto slot = s->display.load();
  if (!s->surface_ready || slot < 0 || std::string_view(stream, stream_size) != MakeDisplayStreamId(slot)) return;
  auto picture = VideoPicture::RetainOrCopy(*frame, generation);
  if (picture) s->renderer.Submit(std::move(*picture));
}
void RenderVideo(Session* s, VideoPicture picture) {
  const auto w = picture.width, h = picture.height;
  const auto captured_us = picture.captured_us;
  const auto received_us = picture.received_us;
  std::lock_guard<std::mutex> lock(s->render_mutex);
  if (s->stopping || !s->window || picture.generation != s->video_generation) return;
  const bool size_changed = s->width != w || s->height != h;
  const bool hdr = picture.IsSurface() && picture.media_codec.hdr10;
  if (picture.IsSurface()) {
    if (picture.RenderSurface(s->window) != 0) return;
    // Keep a consumed token to detach the codec before Surface destruction,
    // monitor switching, or CPU rendering after a software fallback.
    s->surface_picture = std::move(picture);
  } else {
    const bool was_surface = s->surface_picture.has_value();
    s->DetachDecoderSurface();
    if ((size_changed || was_surface) &&
        ANativeWindow_setBuffersGeometry(s->window, w, h, WINDOW_FORMAT_RGBA_8888) != 0) return;
    ANativeWindow_Buffer buffer{};
    if (ANativeWindow_lock(s->window, &buffer, nullptr) != 0) return;
    const bool rendered = buffer.width == static_cast<int>(w) && buffer.height == static_cast<int>(h) &&
      libyuv::NV12ToABGR(picture.Y(), picture.YStride(), picture.UV(), picture.UVStride(),
                       static_cast<uint8_t*>(buffer.bits), buffer.stride * 4, w, h) == 0;
    if (ANativeWindow_unlockAndPost(s->window) != 0 || !rendered) return;
  }
  if (size_changed || s->surface_hdr != hdr) {
    s->width = w; s->height = h;
    s->surface_hdr = hdr;
    s->Event(5, {{"width", w}, {"height", h}, {"hdr", hdr},
                 {"frame_display", s->display.load()}});
  }
  // Measure through display submission, using MiniRTC's calibrated capture clock.
  const auto now = MiniRtcGetSystemTimeMicros(s->controller);
  const double latency = android_controller::VideoLatencyMilliseconds(
      captured_us, received_us, now);
  Environment scope;
  if (scope.env && s->owner && s->frame_method) {
    scope.env->CallVoidMethod(s->owner, s->frame_method, static_cast<jlong>(++s->frame_id), latency, static_cast<jint>(w), static_cast<jint>(h));
    if (scope.env->ExceptionCheck()) scope.env->ExceptionClear();
  }
}
MiniRtcParams Parameters(Session* s, bool controller) {
  MiniRtcParams p{};
  std::snprintf(p.signal_server_ip, sizeof(p.signal_server_ip), "%s", s->host.c_str());
  std::snprintf(p.log_path, sizeof(p.log_path), "%s", s->log_path.c_str());
  p.signal_server_port = s->port;
  p.signal_server_ca_cert_path = s->custom_ca_path.empty() ? nullptr : s->custom_ca_path.c_str();
  p.hardware_acceleration = true;
  // MediaCodec returns retained Surface buffers; software fallback returns
  // pooled CPU NV12 with the same ownership contract.
  p.native_video_output = controller;
  p.turn_mode = MiniRtcTurnAutoUdpTcp;
  p.enable_srtp = true;
  p.video_content_type = MiniRtcVideoContentType::ScreenContent;
  p.video_quality = controller ? MiniRtcVideoQualityMedium : MiniRtcVideoQualityHigh;
  p.video_frame_rate = 60;
  p.video_degradation_preference = MiniRtcVideoDegradationPreference::MaintainResolution;
  p.on_signal_status = Signal; p.on_connection_status = Connection;
  p.on_signal_message = SignalMessage;
  p.on_signal_exchange = SignalExchange;
  p.on_net_status_report = Network; p.on_receive_data_buffer = Data;
  p.on_receive_video_frame = Video; p.on_receive_audio_buffer = Audio;
  p.user_id = (controller ? s->controller_login : s->identity_login).c_str();
  p.user_data = controller ? &s->controller_context : &s->identity_context;
  return p;
}
Session* From(jlong handle) { return reinterpret_cast<Session*>(handle); }
} // namespace

extern "C" JNIEXPORT jint JNI_OnLoad(JavaVM* java_vm, void*) {
  vm = java_vm;
  if (MiniRtcSetAndroidJavaVm(java_vm) != 0) return JNI_ERR;
  return JNI_VERSION_1_6;
}
#define JNI_METHOD(name) Java_cn_crossdesk_mobile_NativeSession_##name
extern "C" JNIEXPORT jstring JNICALL JNI_METHOD(nInspectServerCertificate)(
    JNIEnv* env, jclass, jstring host, jint port, jstring custom_ca_path) {
  try {
    const auto hostname = String(env, host);
    const auto ca_path = String(env, custom_ca_path);
    std::unique_ptr<char, decltype(&MiniRtcFreeString)> inspection(
        MiniRtcInspectServerCertificate(hostname.c_str(), port,
            ca_path.empty() ? nullptr : ca_path.c_str(), 10000), MiniRtcFreeString);
    return inspection ? env->NewStringUTF(inspection.get()) : nullptr;
  } catch (const std::exception&) { return nullptr; }
}
extern "C" JNIEXPORT jstring JNICALL JNI_METHOD(nGenerateTrustKey)(JNIEnv* env, jclass) {
  try {
    auto seed = mobile_controller::DeviceTrustIdentity::GeneratePrivateKey();
    auto result = env->NewStringUTF(seed.c_str());
    mobile_controller::DeviceTrustIdentity::ClearSecret(seed);
    return result;
  } catch (const std::exception&) { return nullptr; }
}
extern "C" JNIEXPORT jstring JNICALL JNI_METHOD(nTrustInfo)(
    JNIEnv* env, jclass, jstring key, jstring device_id, jbyteArray label) {
  try {
    auto seed = String(env, key);
    // Clean the temporary JNI copy even when key validation fails.
    struct Clean { std::string& value; ~Clean() { mobile_controller::DeviceTrustIdentity::ClearSecret(value); } } clean{seed};
    mobile_controller::DeviceTrustIdentity trust(seed);
    const auto info = json{{"pairing", trust.PairingInfo(String(env, device_id), ControllerLabel(env, label))},
                           {"fingerprint", trust.Fingerprint()}}.dump(-1, ' ', true);
    return env->NewStringUTF(info.c_str());
  } catch (const std::exception&) { return nullptr; }
}
extern "C" JNIEXPORT jbyteArray JNICALL JNI_METHOD(nSignAccountBind)(
    JNIEnv* env, jclass, jstring key, jbyteArray username, jbyteArray device_id, jlong timestamp) {
  try {
    auto seed = String(env, key);
    struct Clean { std::string& value; ~Clean() { mobile_controller::DeviceTrustIdentity::ClearSecret(value); } } clean{seed};
    mobile_controller::DeviceTrustIdentity trust(seed);
    const auto utf8 = [env](jbyteArray bytes) {
      const auto size = env->GetArrayLength(bytes);
      std::string value(size, '\0');
      env->GetByteArrayRegion(bytes, 0, size, reinterpret_cast<jbyte*>(value.data()));
      if (env->ExceptionCheck()) throw std::runtime_error("Account binding input unavailable");
      return value;
    };
    const auto proof = trust.SignAccountBind(utf8(username), utf8(device_id), timestamp);
    auto result = env->NewByteArray(static_cast<jsize>(proof.size()));
    if (result) env->SetByteArrayRegion(result, 0, static_cast<jsize>(proof.size()),
                                      reinterpret_cast<const jbyte*>(proof.data()));
    return result;
  } catch (const std::exception&) { return nullptr; }
}
extern "C" JNIEXPORT jlong JNICALL JNI_METHOD(nCreate)(
    JNIEnv* env, jclass, jobject owner, jstring host, jint port, jstring identity,
    jstring log_path, jstring certificates, jstring trust_key, jboolean controller_only, jbyteArray label) {
  try {
    auto s = std::make_unique<Session>();
    s->controller_label = ControllerLabel(env, label);
    s->owner = env->NewGlobalRef(owner);
    if (!s->owner || env->ExceptionCheck()) {
      if (env->ExceptionCheck()) env->ExceptionClear();
      return 0;
    }
    auto cls = env->GetObjectClass(owner);
    if (!cls || env->ExceptionCheck()) {
      if (env->ExceptionCheck()) env->ExceptionClear();
      if (cls) env->DeleteLocalRef(cls);
      return 0;
    }
    s->event_method = env->GetMethodID(cls, "onNativeEvent", "(I[B)V");
    if (!s->event_method || env->ExceptionCheck()) {
      if (env->ExceptionCheck()) env->ExceptionClear();
      env->DeleteLocalRef(cls);
      return 0;
    }
    s->audio_method = env->GetMethodID(cls, "onNativeAudio", "([B)V");
    if (!s->audio_method || env->ExceptionCheck()) {
      if (env->ExceptionCheck()) env->ExceptionClear();
      env->DeleteLocalRef(cls);
      return 0;
    }
    s->frame_method = env->GetMethodID(cls, "onNativeVideoFrame", "(JDII)V");
    if (!s->frame_method || env->ExceptionCheck()) {
      if (env->ExceptionCheck()) env->ExceptionClear();
      env->DeleteLocalRef(cls);
      return 0;
    }
    auto version_field = env->GetFieldID(cls, "appVersion", "Ljava/lang/String;");
    if (!version_field || env->ExceptionCheck()) {
      if (env->ExceptionCheck()) env->ExceptionClear();
      env->DeleteLocalRef(cls);
      return 0;
    }
    auto ca_field = env->GetFieldID(cls, "customCaPath", "Ljava/lang/String;");
    env->DeleteLocalRef(cls);
    if (!ca_field || env->ExceptionCheck()) {
      if (env->ExceptionCheck()) env->ExceptionClear();
      return 0;
    }
    if (!controller_only) {
      auto version = static_cast<jstring>(env->GetObjectField(owner, version_field));
      s->client_info = json{{"type", "client_info"}, {"platform", "android"},
                            {"version", String(env, version)}}.dump();
      if (version) env->DeleteLocalRef(version);
      if (env->ExceptionCheck()) return 0;
    }
    auto ca_path = static_cast<jstring>(env->GetObjectField(owner, ca_field));
    s->custom_ca_path = String(env, ca_path);
    if (ca_path) env->DeleteLocalRef(ca_path);
    s->host = String(env, host); s->port = port;
    s->identity_login = String(env, identity); s->log_path = String(env, log_path);
    crossdesk::InitLogger(s->log_path);
    auto seed = String(env, trust_key);
    struct Clean { std::string& value; ~Clean() { mobile_controller::DeviceTrustIdentity::ClearSecret(value); } } clean{seed};
    s->trust = std::make_unique<mobile_controller::DeviceTrustIdentity>(seed);
    // The bundle is exported from Android's default TrustManager, never the
    // build machine's certificate store. MiniRTC on Android explicitly
    // loads this path: OpenSSL's default loader ignores SSL_CERT_FILE in an
    // Android app process (AT_SECURE=1). Chain and hostname checks stay enabled.
    const auto bundle = String(env, certificates);
    // An ID-based controller starts after the identity peer has configured TLS.
    if (!controller_only && (bundle.empty() || setenv("SSL_CERT_FILE", bundle.c_str(), 1) != 0))
      throw std::runtime_error("Unable to configure Android trust bundle");
    // MiniRTC's diagnostic log includes login identities. Keep credentials
    // solely in Keystore-backed storage; do not persist its session logging.
    if (MiniRtcConfigureLogging(MiniRtcLogOff, nullptr, nullptr) != 0)
      throw std::runtime_error("Unable to configure MiniRTC logging");
    if (controller_only) return reinterpret_cast<jlong>(s.release());
    auto params = Parameters(s.get(), false);
    s->identity = MiniRtcCreatePeer(&params);
    if (!s->identity || MiniRtcRequirePeerAdmission(s->identity, true) != 0 ||
        MiniRtcAddVideoStream(s->identity, MakeDisplayStreamId(0).c_str()) != 0 ||
        MiniRtcAddAudioStream(s->identity, kAudioStream) != 0 ||
        MiniRtcAddDataStream(s->identity, kDataStream, false) != 0) return 0;
    for (const char* name : {kMouseStream, kKeyboardStream, kControlStream,
                             kClipboardStream, kFileStream, kFileFeedbackStream,
                             kClipboardFilesStream, kPortForwardStream, kSettingsSyncStream})
      if (MiniRtcAddDataStream(s->identity, name, true) != 0) return 0;
    if (MiniRtcInit(s->identity) != 0) return 0;
    // MiniRTC copies user_id during Init; do not retain the ID@password login
    // in the bridge after the peer has taken ownership of its credentials.
    mobile_controller::DeviceTrustIdentity::ClearSecret(s->identity_login);
    return reinterpret_cast<jlong>(s.release());
  } catch (const std::exception&) { return 0; }
}
extern "C" JNIEXPORT jstring JNICALL JNI_METHOD(directEndpoint)(JNIEnv* env, jclass, jstring input) {
  auto endpoint = mobile_controller::DirectConnection::Endpoint(String(env, input));
  return env->NewStringUTF(endpoint.c_str());
}
extern "C" JNIEXPORT jint JNICALL JNI_METHOD(nResumeSignal)(JNIEnv*, jclass, jlong handle) {
  auto* s = From(handle);
  if (!s || s->stopping) return -1;
  auto* peer = s->identity ? s->identity : s->controller;
  return peer ? MiniRtcResumeSignal(peer) : -1;
}

extern "C" JNIEXPORT jboolean JNICALL JNI_METHOD(nConnect)(
    JNIEnv* env, jclass, jlong handle, jstring identity, jstring remote, jstring password,
    jstring connection_mode, jboolean account_trust_only, jint ip_family) {
  auto* s = From(handle);
  if (!s || s->stopping || s->controller) return false;
  s->controller_login = "C-" + String(env, identity);
  s->remote = String(env, remote);
  auto params = Parameters(s, true);
  const auto mode = String(env, connection_mode);
  s->account_trust_only = account_trust_only;
  // Wait for an explicit selection of the newly created screen. A connection
  // may already be delivering the host's primary display at this point.
  if (s->account_trust_only) s->display = -1;
  if (s->account_trust_only &&
      (s->remote.empty() || s->remote.find_first_of(":@") != std::string::npos ||
       mode == "direct" || (password && env->GetStringLength(password) != 0))) return false;
  if (mode == "p2p" || mode == "direct") params.turn_mode = MiniRtcTurnDisabled;
  else if (mode == "relay") params.turn_mode = MiniRtcTurnForceUdp;
  else if (mode != "auto") return false;
  // The default factory only considers the legacy AV1 flag. Explicitly
  // prefer HEVC; SDP still falls back when either end lacks a decoder/encoder.
  s->files.SetPacer(s->file_pacer);
  s->controller = MiniRtcCreatePeerWithVideoCodec(&params, nullptr, MiniRtcVideoCodec::H265);
  if (!s->controller || MiniRtcSetIceIpFamily(s->controller, ip_family) != 0) return false;
  MiniRtcAddAudioStream(s->controller, kAudioStream);
  MiniRtcAddDataStream(s->controller, kDataStream, false);
  for (const char* name : {kMouseStream, kKeyboardStream, kControlStream,
                          kClipboardStream, kFileStream, kFileFeedbackStream}) MiniRtcAddDataStream(s->controller, name, true);
  if (s->remote.find(':') != std::string::npos) {
    return s->direct.Start(s->controller, s->remote, String(env, password),
        [s](MiniRtcConnectionStatus status, const std::string& reason) {
          json event = {{"status", status}};
          if (!reason.empty()) event["reason"] = reason;
          s->Event(2, event);
        },
        [s](const std::string& nonce) {
          const auto device_id = s->controller_login.size() > 2 ? s->controller_login : "android";
          return s->trust->ProveTrust(nonce, device_id, s->controller_label);
        });
  }
  if (MiniRtcInit(s->controller) != 0) return false;
  const auto join = s->remote + "@" + String(env, password);
  return MiniRtcJoinConnection(s->controller, join.c_str()) == 0;
}
extern "C" JNIEXPORT void JNICALL JNI_METHOD(nReady)(JNIEnv* env, jclass, jlong handle, jstring app_version, jbyteArray preferences) {
  auto* s = From(handle); if (!s || s->stopping || !s->controller) return;
  auto action = MakeHostInformation(s->controller_label, {}, true, String(env, app_version), HostPlatform::Android);
  action.i.data_only = preferences == nullptr;
  action.i.supports_cursor_image = !action.i.data_only;
  action.i.supports_cursor_motion = !action.i.data_only;
  action.i.supports_video_codec_status = true;
  action.i.supports_high_fps = true;
  if (preferences && env->GetArrayLength(preferences) <= 65536) {
    std::string bytes(env->GetArrayLength(preferences), '\0');
    env->GetByteArrayRegion(preferences, 0, bytes.size(), reinterpret_cast<jbyte*>(bytes.data()));
    if (!env->ExceptionCheck())
      ParseDisplayResolutionPreferences(bytes, action.preferred_display_resolutions);
  }
  s->Send(kControlStream, mobile_controller::DeviceTrustIdentity::Advertise(action.to_json()));
  FreeRemoteAction(action);
}
extern "C" JNIEXPORT void JNICALL JNI_METHOD(nPointer)(
    JNIEnv*, jclass, jlong handle, jfloat x, jfloat y, jint flag, jint wheel) {
  auto* s = From(handle);
  if (!s || s->stopping || !s->controller) return;
  if (!CanSendMouseFlag(flag, false, s->supports_mouse_side_buttons.load())) return;
  RemoteAction action{}; action.type = mouse;
  const bool is_wheel = flag == wheel_vertical || flag == wheel_horizontal;
  action.m = {std::clamp(x, 0.f, 1.f), std::clamp(y, 0.f, 1.f), wheel, static_cast<MouseFlag>(flag)};
  if (is_wheel) {
    // Keep the remote host cursor stationary during two-finger scroll wheel.
    action.m.position = MousePosition::current;
  } else {
    s->pointer_x = action.m.x; s->pointer_y = action.m.y;
  }
  s->pressed_buttons = UpdateMouseButtons(s->pressed_buttons, flag);
  s->Send(kMouseStream, action.to_json());
}
extern "C" JNIEXPORT void JNICALL JNI_METHOD(nGamepad)(
    JNIEnv*, jclass, jlong handle, jlong ticket, jint slot, jboolean attached, jint buttons,
    jint lt, jint rt, jint lx, jint ly, jint rx, jint ry) {
  auto* s = From(handle);
  if (!s || s->stopping || !s->controller || ticket <= 0 ||
      static_cast<uint64_t>(ticket) != s->gamepad_ticket || slot < 0 ||
      static_cast<unsigned>(slot) >= pad::kSlots || (buttons & ~pad::kButtons)) return;
  pad::State state{static_cast<uint16_t>(buttons), static_cast<uint8_t>(lt), static_cast<uint8_t>(rt),
      static_cast<int16_t>(lx), static_cast<int16_t>(ly), static_cast<int16_t>(rx), static_cast<int16_t>(ry)};
  const auto packet = pad::Encode({static_cast<uint64_t>(ticket), ++s->gamepad_sequence,
      static_cast<uint8_t>(slot), attached != 0, state});
  MiniRtcSendReliableDataFrame(s->controller, packet.data(), packet.size(), kControlStream);
}
extern "C" JNIEXPORT void JNICALL JNI_METHOD(nKey)(JNIEnv*, jclass, jlong handle, jint key, jboolean down) {
  auto* s = From(handle); if (!s || s->stopping || !s->controller) return;
  RemoteAction action{}; action.type = keyboard;
  action.k = {static_cast<size_t>(key), 0, false, down ? key_down : key_up};
  if (down) s->pressed_keys.insert(key); else s->pressed_keys.erase(key);
  s->Send(kKeyboardStream, action.to_json());
}
extern "C" JNIEXPORT void JNICALL JNI_METHOD(nText)(JNIEnv* env, jclass, jlong handle, jbyteArray bytes) {
  auto* s = From(handle); if (!s || s->stopping || !s->controller || !bytes) return;
  const auto size = env->GetArrayLength(bytes);
  if (size <= 0 || static_cast<size_t>(size) > kMaxTextInputBytes) return;
  RemoteAction action{}; action.type = text_input;
  action.text.resize(size);
  env->GetByteArrayRegion(bytes, 0, size, reinterpret_cast<jbyte*>(action.text.data()));
  if (env->ExceptionCheck() || action.text.find('\0') != std::string::npos) return;
  // Java supplies standard UTF-8, including supplementary Unicode characters.
  s->Send(kKeyboardStream, action.to_json());
}
extern "C" JNIEXPORT void JNICALL JNI_METHOD(nWatchOnly)(
    JNIEnv*, jclass, jlong handle, jboolean enabled) {
  auto* s = From(handle);
  if (s) s->Send(kControlStream, json{{"type", "session_watch_only"},
                                    {"enabled", enabled == JNI_TRUE}}.dump());
}
extern "C" JNIEXPORT void JNICALL JNI_METHOD(nControl)(
    JNIEnv*, jclass, jlong handle, jint type, jint value) {
  auto* s = From(handle); if (!s || s->stopping || !s->controller) return;
  RemoteAction action{};
  if (type == display_id && value >= 0 && value < 8) {
    { std::lock_guard<std::mutex> lock(s->render_mutex); s->display = value; ++s->video_generation; s->renderer.Clear(); s->DetachDecoderSurface(); s->width = s->height = 0; }
    action.type = display_id; action.d = value;
  } else if (type == audio_capture) {
    action.type = audio_capture; action.a = value != 0;
  } else return;
  s->Send(kControlStream, action.to_json());
}
extern "C" JNIEXPORT jboolean JNICALL JNI_METHOD(nVideoSettings)(
    JNIEnv*, jclass, jlong handle, jint quality, jint rate, jint preference, jlong request_id) {
  auto* s = From(handle);
  if (!s || !s->controller || s->stopping || request_id < 0 || request_id > UINT32_MAX) return false;
  const auto data = android_controller::VideoSettingsMessage(quality, rate, preference, static_cast<uint32_t>(request_id));
  if (data.empty()) return false;
  return MiniRtcSendReliableDataFrame(s->controller, data.data(), data.size(), kControlStream) == 0;
}
extern "C" JNIEXPORT jboolean JNICALL JNI_METHOD(nDisplayResolution)(
    JNIEnv* env, jclass, jlong handle, jint display_id, jstring display_key,
    jint width, jint height, jlong request_id) {
  auto* s = From(handle);
  if (!s || !s->controller || s->stopping || request_id <= 0 || request_id > UINT32_MAX) return false;
  const auto data = mobile_controller::DisplayResolutionMessage(
      display_id, String(env, display_key), width, height, static_cast<uint32_t>(request_id));
  return !data.empty() && MiniRtcSendReliableDataFrame(
      s->controller, data.data(), data.size(), kControlStream) == 0;
}
extern "C" JNIEXPORT jboolean JNICALL JNI_METHOD(nSecureAttention)(JNIEnv*, jclass, jlong handle) {
  auto* s = From(handle);
  if (!s || !s->controller || s->stopping) return false;
  const auto data = android_controller::SecureAttentionMessage();
  return MiniRtcSendReliableDataFrame(s->controller, data.data(), data.size(), kControlStream) == 0;
}
extern "C" JNIEXPORT jboolean JNICALL JNI_METHOD(nPrivacy)(
    JNIEnv*, jclass, jlong handle, jint flag, jboolean block_input) {
  auto* s = From(handle);
  if (!s || !s->controller || s->stopping) return false;
  const auto data = android_controller::PrivacyMessage(flag, block_input);
  return !data.empty() &&
      MiniRtcSendReliableDataFrame(s->controller, data.data(), data.size(), kControlStream) == 0;
}
extern "C" JNIEXPORT jboolean JNICALL JNI_METHOD(nSendControlJson)(
    JNIEnv* env, jclass, jlong handle, jbyteArray payload) {
  auto* s = From(handle);
  if (!s || !s->controller || s->stopping || !payload) return false;
  const auto size = env->GetArrayLength(payload);
  if (!size) return false;
  std::string data(size, '\0');
  env->GetByteArrayRegion(payload, 0, size, reinterpret_cast<jbyte*>(data.data()));
  if (env->ExceptionCheck()) return false;
  return MiniRtcSendReliableDataFrame(s->controller, data.data(), data.size(), kControlStream) == 0;
}
extern "C" JNIEXPORT void JNICALL JNI_METHOD(nFileDirectory)(JNIEnv* env, jclass, jlong handle, jstring directory) {
  auto* s = From(handle); if (s && !s->stopping) s->files.SetDirectory(String(env, directory));
}
extern "C" JNIEXPORT void JNICALL JNI_METHOD(nExpectFile)(JNIEnv*, jclass, jlong handle, jlong id) {
  auto* s = From(handle);
  if (s && !s->stopping) s->expected_file = static_cast<uint32_t>(id);
}
extern "C" JNIEXPORT void JNICALL JNI_METHOD(nCancelFiles)(JNIEnv*, jclass, jlong handle) {
  auto* s = From(handle);
  if (!s || s->stopping) return;
  const auto receiving = s->expected_file.exchange(0);
  if (receiving) s->files.CancelReceive(receiving);
  s->sending_file = 0;
  s->files.CancelSend();
}
extern "C" JNIEXPORT jboolean JNICALL JNI_METHOD(nSendFile)(JNIEnv* env, jclass, jlong handle, jstring path, jbyteArray name, jlong id) {
  auto* s = From(handle);
  if (!s || !s->controller || s->stopping || !name) return false;
  const auto size = env->GetArrayLength(name);
  if (!size || size > UINT16_MAX) return false;
  std::string label(size, '\0');
  env->GetByteArrayRegion(name, 0, size, reinterpret_cast<jbyte*>(label.data()));
  s->sending_file = static_cast<uint32_t>(id);
  return !env->ExceptionCheck() && s->files.Start(String(env, path), label,
      android_controller::FileTransferSession::Clock::now(), static_cast<uint32_t>(id));
}
extern "C" JNIEXPORT jboolean JNICALL JNI_METHOD(nPumpFiles)(JNIEnv*, jclass, jlong handle) {
  auto* s = From(handle);
  if (!s || s->stopping) return false;
  // Share the RTC executor with interactive control. Bound the batch even
  // on a fast LAN and return as soon as the file budget has been spent.
  const auto until = file_transfer::FilePacer::Clock::now() + std::chrono::milliseconds(2);
  for (int n = 0; n < 8; ++n) {
    if (!s->files.PumpWithBuffer(s->file_packet) || file_transfer::FilePacer::Clock::now() >= until) break;
  }
  return s->files.Sending();
}
extern "C" JNIEXPORT jboolean JNICALL JNI_METHOD(nControlDisconnect)(
    JNIEnv* env, jclass, jlong handle, jstring local, jbyteArray request) {
  auto* s = From(handle);
  if (!s || !s->identity || s->stopping || !s->trust || !local || !request ||
      s->signal_status != MiniRtcSignalConnected) return false;
  const auto size = env->GetArrayLength(request);
  if (size <= 0 || size > 4096) return false;
  std::string bytes(size, '\0');
  env->GetByteArrayRegion(request, 0, size, reinterpret_cast<jbyte*>(bytes.data()));
  if (env->ExceptionCheck()) return false;
  const auto message = s->trust->SignControlDisconnect(bytes, String(env, local));
  return !message.empty() && MiniRtcSendSignalMessage(s->identity, message.data(), message.size()) == 0;
}
extern "C" JNIEXPORT jboolean JNICALL JNI_METHOD(nPresenceRequest)(
    JNIEnv* env, jclass, jlong handle, jbyteArray data) {
  auto* s = From(handle);
  if (!s || !s->identity || s->stopping || !data) return false;
  const auto size = env->GetArrayLength(data);
  if (size <= 0 || size > 4096) return false;
  std::string bytes(size, '\0');
  env->GetByteArrayRegion(data, 0, size, reinterpret_cast<jbyte*>(bytes.data()));
  if (env->ExceptionCheck()) return false;
  auto message = json::parse(bytes, nullptr, false);
  if (!message.is_object() || !message.contains("type") || !message["type"].is_string() ||
      message["type"] != "recent_connections_presence" ||
      !message.contains("user_id") || !message["user_id"].is_string() ||
      !message.contains("devices") || !message["devices"].is_array() ||
      !message.contains("subscribe") || message["subscribe"] != true) return false;
  return MiniRtcSendSignalMessage(s->identity, bytes.data(), bytes.size()) == 0;
}
extern "C" JNIEXPORT jboolean JNICALL JNI_METHOD(nClipboard)(
    JNIEnv* env, jclass, jlong handle, jbyteArray data) {
  auto* s = From(handle);
  if (!s || !s->controller || s->stopping || !data) return false;
  const auto size = env->GetArrayLength(data);
  if (!size || size > static_cast<int>(kMaxClipboardBytes)) return false;
  std::string bytes(size, '\0');
  env->GetByteArrayRegion(data, 0, size, reinterpret_cast<jbyte*>(bytes.data()));
  if (env->ExceptionCheck() || bytes.find('\0') != std::string::npos) return false;
  const auto id = s->remote.find(':') == std::string::npos ? s->remote : s->direct.RemotePeerId();
  return !id.empty() && MiniRtcSendReliableDataFrameToPeer(
      s->controller, bytes.data(), bytes.size(), kClipboardStream, id.data(), id.size()) == 0;
}
extern "C" JNIEXPORT void JNICALL JNI_METHOD(nSurface)(JNIEnv* env, jclass, jlong handle, jobject surface) {
  auto* s = From(handle);
  if (!s || s->stopping) return;
  s->Surface(env, surface);
  const auto slot = s->display.load();
  if (surface && s->surface_ready && s->controller && slot >= 0)
    MiniRtcRequestVideoKeyFrame(s->controller, MakeDisplayStreamId(slot).c_str());
}
extern "C" JNIEXPORT void JNICALL JNI_METHOD(nDetachSurface)(JNIEnv* env, jclass, jlong handle) {
  auto* s = From(handle);
  if (!s || s->stopping) return;
  s->Surface(env, nullptr);
}
extern "C" JNIEXPORT void JNICALL JNI_METHOD(nSetDefaultIceNetwork)(
    JNIEnv* env, jclass, jlong handle, jobjectArray addresses) {
  minirtc::AndroidIceNetwork network;
  network.handle = static_cast<uint64_t>(handle);
  if (addresses && handle) {
    const auto count = std::min<jsize>(env->GetArrayLength(addresses), 128);
    for (jsize i = 0; i < count; ++i) {
      auto addr = static_cast<jstring>(env->GetObjectArrayElement(addresses, i));
      if (env->ExceptionCheck()) return;
      if (!addr) continue;
      const auto text = String(env, addr);
      env->DeleteLocalRef(addr);
      const int af = text.find(':') == std::string::npos ? AF_INET : AF_INET6;
      uint8_t bin[16]{};
      char ip[INET6_ADDRSTRLEN]{};
      if (inet_pton(af, text.c_str(), bin) == 1 && inet_ntop(af, bin, ip, sizeof(ip)))
        network.addresses.emplace_back(ip);
    }
  }
  minirtc::AndroidIceNetworks::Publish(std::move(network));
}

extern "C" JNIEXPORT void JNICALL JNI_METHOD(nSetLocalInterfaces)(
    JNIEnv* env, jclass, jobjectArray addresses) {
  std::vector<std::string> list;
  if (addresses) {
    const jsize count = env->GetArrayLength(addresses);
    for (jsize i = 0; i < count; ++i) {
      auto* element =
          static_cast<jstring>(env->GetObjectArrayElement(addresses, i));
      if (env->ExceptionCheck()) {
        env->ExceptionClear();
        break;
      }
      if (element) {
        auto value = String(env, element);
        env->DeleteLocalRef(element);
        if (!value.empty()) list.push_back(std::move(value));
      }
    }
  }
  crossdesk::lan::SetAndroidLocalInterfaces(std::move(list));
}
extern "C" JNIEXPORT void JNICALL JNI_METHOD(nDestroy)(JNIEnv*, jclass, jlong handle) {
  if (handle) delete From(handle);
}

extern "C" JNIEXPORT void JNICALL JNI_METHOD(nRejectHost)(
    JNIEnv* env, jclass, jlong handle, jstring id, jlong instance) {
  auto* s = From(handle);
  if (s && s->identity && instance)
    MiniRtcDisconnectPeerInstance(s->identity, String(env, id).c_str(), instance);
}

#define HOST_METHOD(name) Java_cn_crossdesk_mobile_HostTransport_##name
using AndroidHost = crossdesk::android_host::Host;
extern "C" JNIEXPORT jlong JNICALL HOST_METHOD(nStart)(
    JNIEnv* env, jclass, jlong handle, jstring directory, jstring name, jstring version, jboolean hevc, jboolean text) {
  try {
    auto host = std::make_unique<AndroidHost>(String(env, directory), String(env, name),
                                              String(env, version), hevc, text);
    if (auto* s = From(handle)) {
      if (MiniRtcUpdateConnectionSettingsWithCodec(s->identity, true,
              hevc ? MiniRtcVideoCodec::H265 : MiniRtcVideoCodec::H264,
              MiniRtcTurnAutoUdpTcp) != 0) return 0;
      std::atomic_store(&s->incoming, host->gate);
    }
    return reinterpret_cast<jlong>(host.release());
  } catch (...) { return 0; }
}
extern "C" JNIEXPORT jstring JNICALL HOST_METHOD(nTick)(
    JNIEnv* env, jclass, jlong host, jlong handle, jboolean control, jboolean video_only, jint editor) {
  try {
    auto* s = From(handle);
    auto update = reinterpret_cast<AndroidHost*>(host)->Tick(s ? s->identity : nullptr, control, video_only, editor);
    if (update.is_null()) return nullptr;
    return env->NewStringUTF(update.dump(-1, ' ', true, nlohmann::json::error_handler_t::replace).c_str());
  } catch (...) { return env->NewStringUTF("{\"end\":\"failed\"}"); }
}
extern "C" JNIEXPORT jint JNICALL HOST_METHOD(nNextTickUs)(JNIEnv*, jclass, jlong host) {
  return reinterpret_cast<AndroidHost*>(host)->NextTickUs();
}
extern "C" JNIEXPORT void JNICALL HOST_METHOD(nConfigured)(
    JNIEnv*, jclass, jlong host, jlong request_id, jint fps) {
  if (host && request_id >= 0 && request_id <= UINT32_MAX)
    reinterpret_cast<AndroidHost*>(host)->Configured(static_cast<uint32_t>(request_id), fps);
}
extern "C" JNIEXPORT void JNICALL HOST_METHOD(nAudio)(
    JNIEnv* env, jclass, jlong host, jlong handle, jbyteArray data) {
  if (!host || !data) return;
  const jsize size = env->GetArrayLength(data);
  if (size != 960 && size != 1920) return;
  std::array<jbyte, 1920> pcm;
  env->GetByteArrayRegion(data, 0, size, pcm.data());
  if (env->ExceptionCheck()) return;
  try {
    auto* s = From(handle);
    reinterpret_cast<AndroidHost*>(host)->Audio(s ? s->identity : nullptr,
        reinterpret_cast<const char*>(pcm.data()), size);
  } catch (...) { /* Missing audio must not end a video session. */ }
}
extern "C" JNIEXPORT jint JNICALL HOST_METHOD(nEncoded)(
    JNIEnv* env, jclass, jlong host, jobject buffer, jint w, jint h, jint fps,
    jboolean enhanced, jlong captured_us, jint kind, jlong generation) {
  if (!host || !buffer || generation <= 0) return -1;
  try {
    return reinterpret_cast<AndroidHost*>(host)->surface.Push(
        static_cast<const uint8_t*>(env->GetDirectBufferAddress(buffer)),
        env->GetDirectBufferCapacity(buffer), w, h, fps, enhanced, captured_us, kind, generation);
  } catch (...) { return -1; }
}
extern "C" JNIEXPORT jboolean JNICALL HOST_METHOD(nFrame)(
    JNIEnv* env, jclass, jlong host, jobject buffer, jint w, jint h, jint stride) {
  try {
    return reinterpret_cast<AndroidHost*>(host)->Queue(
        static_cast<const uint8_t*>(env->GetDirectBufferAddress(buffer)),
        env->GetDirectBufferCapacity(buffer), w, h, stride);
  } catch (...) { return false; }
}
extern "C" JNIEXPORT jstring JNICALL HOST_METHOD(nPassword)(
    JNIEnv* env, jclass, jlong host) {
  const auto password = reinterpret_cast<AndroidHost*>(host)->Password();
  return env->NewStringUTF(password.c_str());
}
extern "C" JNIEXPORT void JNICALL HOST_METHOD(nAnnounceUpdate)(
    JNIEnv*, jclass, jlong host, jlong handle) {
  try {
    auto* s = From(handle);
    if (host) reinterpret_cast<AndroidHost*>(host)->AnnounceUpdate(s ? s->identity : nullptr);
  } catch (...) {}
}
extern "C" JNIEXPORT jboolean JNICALL HOST_METHOD(nAnnounceStop)(
    JNIEnv*, jclass, jlong host, jlong handle) {
  try {
    auto* s = From(handle);
    return reinterpret_cast<AndroidHost*>(host)->AnnounceStop(s ? s->identity : nullptr);
  } catch (...) { return false; }
}
extern "C" JNIEXPORT void JNICALL HOST_METHOD(nStop)(
    JNIEnv*, jclass, jlong host, jlong handle) {
  std::unique_ptr<AndroidHost> receiver(reinterpret_cast<AndroidHost*>(host));
  auto* s = From(handle);
  if (s && std::atomic_load(&s->incoming) == receiver->gate)
    std::atomic_store(&s->incoming, std::shared_ptr<crossdesk::android_host::Gate>{});
  receiver->Stop(s ? s->identity : nullptr);
}
