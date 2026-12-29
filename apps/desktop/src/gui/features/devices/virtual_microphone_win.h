// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <windows.h>
#include <audiopolicy.h>
#include <endpointvolume.h>
#include <mmdeviceapi.h>
#include <functiondiscoverykeys_devpkey.h>
#include <wrl/client.h>
#include "virtual_microphone.h"

namespace crossdesk::voice {

// Buffer consumption alone doesn't prove the virtual cable is audible.
// Read only the two cable endpoints and our own render session. Never
// change a master level, a user's mute setting or the default device.
namespace detail {
using Microsoft::WRL::ComPtr;
inline bool SessionSilent(IMMDevice* device) {
  ComPtr<IAudioSessionManager2> manager;
  ComPtr<IAudioSessionEnumerator> sessions;
  if (FAILED(device->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr,
          reinterpret_cast<void**>(manager.GetAddressOf()))) ||
      FAILED(manager->GetSessionEnumerator(&sessions))) return false;
  int count = 0;
  if (FAILED(sessions->GetCount(&count))) return false;
  bool silent = false;
  for (int i = 0; i < count; ++i) {
    ComPtr<IAudioSessionControl> session;
    ComPtr<IAudioSessionControl2> info;
    ComPtr<ISimpleAudioVolume> volume;
    AudioSessionState state{};
    DWORD pid = 0;
    if (FAILED(sessions->GetSession(i, &session)) ||
        FAILED(session->GetState(&state)) || state != AudioSessionStateActive ||
        FAILED(session.As(&info)) || info->GetProcessId(&pid) != S_OK ||
        pid != GetCurrentProcessId() || FAILED(session.As(&volume))) continue;
    BOOL mute = FALSE;
    float level = 1;
    if ((SUCCEEDED(volume->GetMute(&mute)) && mute) ||
        (SUCCEEDED(volume->GetMasterVolume(&level)) && level <= 0)) {
      silent = true;
    } else {
      return false;
    }
  }
  return silent;
}

inline ComPtr<IMMDevice> UniqueCable(IMMDeviceEnumerator* enumerator, bool recording) {
  ComPtr<IMMDeviceCollection> devices;
  ComPtr<IMMDevice> result;
  UINT count = 0;
  if (FAILED(enumerator->EnumAudioEndpoints(recording ? eCapture : eRender,
                                           DEVICE_STATE_ACTIVE, &devices)) ||
      FAILED(devices->GetCount(&count))) return {};
  for (UINT i = 0; i < count; ++i) {
    ComPtr<IMMDevice> device;
    ComPtr<IPropertyStore> props;
    PROPVARIANT name{};
    if (FAILED(devices->Item(i, &device)) ||
        FAILED(device->OpenPropertyStore(STGM_READ, &props))) continue;
    const bool match = SUCCEEDED(props->GetValue(PKEY_Device_FriendlyName, &name)) &&
        name.vt == VT_LPWSTR && name.pwszVal &&
        CableEndpoint(std::wstring_view(name.pwszVal), recording);
    PropVariantClear(&name);
    if (!match) continue;
    if (result) return {};  // No supported operation can pick between two cables.
    result = device;
  }
  return result;
}

inline ComPtr<IAudioEndpointVolume> Volume(IMMDevice* device) {
  ComPtr<IAudioEndpointVolume> volume;
  if (device) device->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr,
                             reinterpret_cast<void**>(volume.GetAddressOf()));
  return volume;
}

inline CableBlock EndpointBlock(IMMDeviceEnumerator* enumerator, bool recording) {
  auto device = UniqueCable(enumerator, recording);
  if (!device) return CableBlock::none;
  if (auto volume = Volume(device.Get())) {
    BOOL mute = FALSE;
    float level = 1;
    if (SUCCEEDED(volume->GetMasterVolumeLevelScalar(&level)) && level <= 0)
      return recording ? CableBlock::output : CableBlock::input;
    if (SUCCEEDED(volume->GetMute(&mute)) && mute)
      return recording ? CableBlock::output : CableBlock::input_muted;
  }
  if (!recording && SessionSilent(device.Get())) return CableBlock::application;
  return CableBlock::none;
}
}  // namespace detail

inline CableBlock CheckCableLevels() {
  const HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  if (FAILED(hr) && hr != RPC_E_CHANGED_MODE) return CableBlock::none;
  CableBlock block = CableBlock::none;
  {
    Microsoft::WRL::ComPtr<IMMDeviceEnumerator> enumerator;
    if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr,
                                   CLSCTX_ALL, IID_PPV_ARGS(&enumerator)))) {
      block = detail::EndpointBlock(enumerator.Get(), false);
      if (block == CableBlock::none) block = detail::EndpointBlock(enumerator.Get(), true);
    }
  }
  if (SUCCEEDED(hr)) CoUninitialize();
  return block;
}
// Only called from the local Windows settings confirmation. Never
// invoked by a remote microphone request, a background poll or a login.
inline bool UnmuteCableInput() {
  const HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  if (FAILED(hr) && hr != RPC_E_CHANGED_MODE) return false;
  bool ok = false;
  {
    Microsoft::WRL::ComPtr<IMMDeviceEnumerator> enumerator;
    if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr,
                                   CLSCTX_ALL, IID_PPV_ARGS(&enumerator)))) {
      auto render = detail::UniqueCable(enumerator.Get(), false);
      auto capture = detail::UniqueCable(enumerator.Get(), true);
      auto volume = detail::Volume(render.Get());
      BOOL mute = FALSE;
      float level = 0;
      if (capture && volume && SUCCEEDED(volume->GetMasterVolumeLevelScalar(&level)) && level > 0 &&
          SUCCEEDED(volume->GetMute(&mute))) {
        if (!mute || SUCCEEDED(volume->SetMute(FALSE, nullptr)))
          ok = SUCCEEDED(volume->GetMute(&mute)) && !mute;
      }
    }
  }
  if (SUCCEEDED(hr)) CoUninitialize();
  return ok;
}
}  // namespace crossdesk::voice
