#include "speaker_capturer_wasapi.h"

#include <mmdeviceapi.h>
#include <functiondiscoverykeys_devpkey.h>
#include <propsys.h>
#include "gui/features/devices/virtual_microphone.h"
#include <objbase.h>

#include <algorithm>
#include <atomic>
#include <string>
#include <utility>

#include "rd_log.h"

#define MINIAUDIO_IMPLEMENTATION
#include "miniaudio.h"

namespace crossdesk {
namespace {

std::wstring QueryDefaultRenderEndpointId() {
  const HRESULT hr_init = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  const bool should_uninit = SUCCEEDED(hr_init);
  if (FAILED(hr_init) && hr_init != RPC_E_CHANGED_MODE) return {};
  std::wstring result;
  IMMDeviceEnumerator* enumerator = nullptr;
  if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr,
                                 CLSCTX_ALL, __uuidof(IMMDeviceEnumerator),
                                 reinterpret_cast<void**>(&enumerator))) &&
      enumerator) {
    IMMDevice* device = nullptr;
    if (SUCCEEDED(enumerator->GetDefaultAudioEndpoint(eRender, eConsole,
                                                      &device)) &&
        device) {
      LPWSTR id = nullptr;
      if (SUCCEEDED(device->GetId(&id)) && id) {
        result = id;
        CoTaskMemFree(id);
      }
      // Never distribute remote voice to viewers if Windows switches the
      // system default to the cable during installation or hot-plug.
      IPropertyStore* properties = nullptr;
      if (SUCCEEDED(device->OpenPropertyStore(STGM_READ, &properties))) {
        PROPVARIANT name{};
        if (SUCCEEDED(properties->GetValue(PKEY_Device_FriendlyName, &name)) &&
            name.vt == VT_LPWSTR && name.pwszVal &&
            voice::CableEndpoint(std::wstring_view(name.pwszVal), false))
          result.clear();
        PropVariantClear(&name);
        properties->Release();
      }
      device->Release();
    }
    enumerator->Release();
  }
  if (should_uninit) CoUninitialize();
  return result;
}

}  // namespace

// Each attempt owns its device. A failed/old session must never uninitialize
// a device belonging to another capturer or reuse already released storage.
class SpeakerCapturerWasapi::Impl {
 public:
  // WASAPI loopback can stop producing samples when the last render
  // client exits. Keep just this endpoint ticking while sharing audio.
  ma_device clock_device{};
  bool clock_initialized = false;
  ma_device_id endpoint{};
  void StopClock() {
    if (clock_initialized) ma_device_uninit(&clock_device);
    clock_initialized = false;
  }
  void StartClock() {
    if (clock_initialized) return;
    auto config = ma_device_config_init(ma_device_type_playback);
    config.playback.pDeviceID = &endpoint;
    config.periodSizeInMilliseconds = 10;
    config.dataCallback = [](ma_device* d, void* out, const void*, ma_uint32 frames) {
      ma_silence_pcm_frames(out, frames, d->playback.format, d->playback.channels);
    };
    if (ma_device_init(device.pContext, &config, &clock_device) == MA_SUCCESS) {
      clock_initialized = true;
      if (ma_device_start(&clock_device) == MA_SUCCESS) return;
      StopClock();
    }
    LOG_WARN("WASAPI silence clock unavailable; using ordinary loopback");
  }

  ma_device device{};
  bool initialized = false;
  std::atomic<bool> invalidated{false};
  std::wstring bound_endpoint_id;
  speaker_data_cb callback;
};

SpeakerCapturerWasapi::SpeakerCapturerWasapi() : impl_(new Impl) {}
SpeakerCapturerWasapi::~SpeakerCapturerWasapi() {
  Destroy();
  delete impl_;
}

int SpeakerCapturerWasapi::Init(speaker_data_cb cb) {
  if (impl_->initialized) return 0;
  impl_->callback = std::move(cb);
  ma_device_config config = ma_device_config_init(ma_device_type_loopback);
  config.capture.format = ma_format_s16;
  // Stereo capture: desktop audio is overwhelmingly stereo content, and the
  // encoder negotiates per-peer mono downmix internally, so one capture
  // feeds mixed mono/stereo sessions without reconfiguration.
  config.capture.channels = 2;
  config.sampleRate = 48000;
  // Open the endpoint at its actual mix rate. Miniaudio converts native
  // float/multichannel PCM and resamples to the client format before its
  // fixed-size callback, including for 44.1 and 96 kHz endpoints.
  config.wasapi.noAutoConvertSRC = MA_TRUE;
  config.periods = 3;
  config.periodSizeInFrames = config.sampleRate / 100;
  config.pUserData = impl_;
  config.notificationCallback = [](const ma_device_notification* notification) {
    if (!notification || !notification->pDevice) return;
    auto* state = static_cast<Impl*>(notification->pDevice->pUserData);
    if (!state) return;
    if (notification->type == ma_device_notification_type_stopped ||
        notification->type == ma_device_notification_type_rerouted ||
        notification->type == ma_device_notification_type_interruption_began) {
      state->invalidated.store(true, std::memory_order_release);
    }
  };
  config.dataCallback = [](ma_device* device, void*, const void* input,
                           ma_uint32 frames) {
    auto* state = static_cast<Impl*>(device->pUserData);
    if (!state->callback || !input || !frames) return;
    // The legacy callback takes mutable bytes but borrows them read-only
    // until the synchronous MiniRTC send returns.
    state->callback(static_cast<unsigned char*>(const_cast<void*>(input)),
                    frames * 2 * sizeof(int16_t), "audio");
  };
  impl_->invalidated.store(false, std::memory_order_release);
  impl_->bound_endpoint_id = QueryDefaultRenderEndpointId();
  // When Super Screen disables the only physical HDMI/DP monitor on a host
  // without other speakers, Windows has no active default render endpoint.
  // Skip initializing WASAPI loopback until an endpoint returns so miniaudio
  // cannot dereference a null pCaptureClient during endpoint invalidation.
  if (impl_->bound_endpoint_id.empty()) {
    impl_->callback = nullptr;
    LOG_INFO("WASAPI default render endpoint unavailable; deferring loopback capture");
    return -1;
  }
  // Pin both clients to the same endpoint, even while Windows is
  // reassigning the default. IsRunning handles a subsequent rebind.
  if (impl_->bound_endpoint_id.size() >= std::size(impl_->endpoint.wasapi)) return -1;
  std::copy_n(impl_->bound_endpoint_id.c_str(), impl_->bound_endpoint_id.size() + 1,
              impl_->endpoint.wasapi);
  config.capture.pDeviceID = &impl_->endpoint;
  ma_backend backends[] = {ma_backend_wasapi};
  const ma_result result =
      ma_device_init_ex(backends, 1, nullptr, &config, &impl_->device);
  if (result != MA_SUCCESS) {
    impl_->callback = nullptr;
    LOG_ERROR("Failed to initialize WASAPI loopback device: {}",
              static_cast<int>(result));
    return -1;
  }
  impl_->initialized = true;
  return 0;
}

int SpeakerCapturerWasapi::Start() {
  if (!impl_->initialized) return -1;
  if (IsRunning()) return 0;
  impl_->StartClock();
  const ma_result result = ma_device_start(&impl_->device);
  if (result != MA_SUCCESS) {
    LOG_ERROR("Failed to start WASAPI loopback device: {}",
              static_cast<int>(result));
    Destroy();
    return -1;
  }
  return 0;
}

int SpeakerCapturerWasapi::Stop() {
  impl_->StopClock();
  if (!impl_->initialized || !ma_device_is_started(&impl_->device)) return 0;
  const ma_result result = ma_device_stop(&impl_->device);
  if (result != MA_SUCCESS) {
    LOG_WARN("Failed to stop WASAPI loopback device: {}",
             static_cast<int>(result));
    return -1;
  }
  return 0;
}

int SpeakerCapturerWasapi::Destroy() {
  impl_->StopClock();
  if (impl_->initialized) {
    // ma_device_uninit also stops and drains the device callback thread.
    ma_device_uninit(&impl_->device);
    impl_->initialized = false;
  }
  impl_->callback = nullptr;
  return 0;
}

bool SpeakerCapturerWasapi::IsRunning() const {
  if (!impl_->initialized || impl_->invalidated.load(std::memory_order_acquire) ||
      !ma_device_is_started(&impl_->device)) {
    return false;
  }
  // Detect Windows default render endpoint changes (e.g. virtual display HDMI
  // audio arriving/departing) so the controller rebinds loopback immediately.
  if (!impl_->bound_endpoint_id.empty()) {
    const auto current = QueryDefaultRenderEndpointId();
    if (current != impl_->bound_endpoint_id) {
      LOG_INFO("WASAPI default render endpoint changed or removed; rebinding audio loopback");
      impl_->invalidated.store(true, std::memory_order_release);
      return false;
    }
  }
  return true;
}

int SpeakerCapturerWasapi::Pause() { return Stop(); }
int SpeakerCapturerWasapi::Resume() { return Start(); }
}  // namespace crossdesk
