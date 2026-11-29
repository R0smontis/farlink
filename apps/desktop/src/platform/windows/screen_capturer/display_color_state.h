/*
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef CROSSDESK_DISPLAY_COLOR_STATE_H_
#define CROSSDESK_DISPLAY_COLOR_STATE_H_

#include <Windows.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstdint>
#include <vector>

namespace crossdesk {

// Active Advanced Color state for one top-level output. DXGI reports HDR10
// scan-out (BT.2020 primaries with the ST.2084 transfer function) directly;
// Advanced Color SDR outputs are indistinguishable from plain SDR at this
// layer, which is why FP16 content from them is treated as display-referred.
struct DisplayColorState {
  bool queried = false;
  bool hdr10 = false;
  DXGI_COLOR_SPACE_TYPE color_space = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
  uint32_t sdr_white_level = 0;
};

inline bool IsHdr10ColorSpace(DXGI_COLOR_SPACE_TYPE color_space) {
  return color_space == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020 ||
         color_space == DXGI_COLOR_SPACE_RGB_STUDIO_G2084_NONE_P2020;
}

// DISPLAYCONFIG_DEVICE_INFO_GET_SDR_WHITE_LEVEL (type 11) is newer than some
// SDK headers even though QueryDisplayConfig has shipped since Windows 7.
constexpr DISPLAYCONFIG_DEVICE_INFO_TYPE kGetSdrWhiteLevel =
    static_cast<DISPLAYCONFIG_DEVICE_INFO_TYPE>(11);

struct SdrWhiteLevelQuery {
  DISPLAYCONFIG_DEVICE_INFO_HEADER header;
  ULONG sdr_white_level;
};

// SDR white level in DISPLAYCONFIG units (1000 == 80 nits) for the active
// path whose GDI source name is `gdi_device_name` (for example
// L"\\\\.\\DISPLAY1"). Returns 0 when the query is unavailable.
inline uint32_t QuerySdrWhiteLevel(const wchar_t* gdi_device_name) {
  if (!gdi_device_name || !*gdi_device_name) return 0;
  // The buffer sizes can change between the two calls during a topology
  // change; retry that window a few times.
  for (int attempt = 0; attempt < 4; ++attempt) {
    UINT32 path_count = 0;
    UINT32 mode_count = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &path_count,
                                    &mode_count) != ERROR_SUCCESS) {
      return 0;
    }
    std::vector<DISPLAYCONFIG_PATH_INFO> paths((std::max)(path_count, 1u));
    std::vector<DISPLAYCONFIG_MODE_INFO> modes((std::max)(mode_count, 1u));
    const LONG status = QueryDisplayConfig(
        QDC_ONLY_ACTIVE_PATHS, &path_count, paths.data(), &mode_count,
        modes.data(), nullptr);
    if (status == ERROR_INSUFFICIENT_BUFFER) continue;
    if (status != ERROR_SUCCESS) return 0;
    for (UINT32 index = 0; index < path_count; ++index) {
      const auto& path = paths[index];
      if (!(path.flags & DISPLAYCONFIG_PATH_ACTIVE)) continue;
      DISPLAYCONFIG_SOURCE_DEVICE_NAME source{};
      source.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
      source.header.size = static_cast<UINT32>(sizeof(source));
      source.header.adapterId = path.sourceInfo.adapterId;
      source.header.id = path.sourceInfo.id;
      if (DisplayConfigGetDeviceInfo(&source.header) != ERROR_SUCCESS) continue;
      if (_wcsicmp(source.viewGdiDeviceName, gdi_device_name) != 0) continue;
      SdrWhiteLevelQuery white{};
      white.header.type = kGetSdrWhiteLevel;
      white.header.size = static_cast<UINT32>(sizeof(white));
      white.header.adapterId = path.targetInfo.adapterId;
      white.header.id = path.targetInfo.id;
      if (DisplayConfigGetDeviceInfo(&white.header) == ERROR_SUCCESS &&
          white.sdr_white_level != 0) {
        return white.sdr_white_level;
      }
    }
    return 0;
  }
  return 0;
}

// Uses a fresh factory so a stale DXGI_OUTPUT_DESC1 from before an HDR mode
// switch is not trusted. Only the GDI device name participates in the match.
inline DisplayColorState QueryDisplayColorState(const wchar_t* gdi_device_name) {
  DisplayColorState state;
  if (!gdi_device_name || !*gdi_device_name) return state;
  Microsoft::WRL::ComPtr<IDXGIFactory1> factory;
  if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(factory.GetAddressOf())))) {
    return state;
  }
  Microsoft::WRL::ComPtr<IDXGIAdapter> adapter;
  for (UINT adapter_index = 0;
       factory->EnumAdapters(adapter_index,
                             adapter.ReleaseAndGetAddressOf()) !=
       DXGI_ERROR_NOT_FOUND;
       ++adapter_index) {
    if (!adapter) break;
    Microsoft::WRL::ComPtr<IDXGIOutput> output;
    for (UINT output_index = 0;
         adapter->EnumOutputs(output_index, output.ReleaseAndGetAddressOf()) !=
         DXGI_ERROR_NOT_FOUND;
         ++output_index) {
      if (!output) break;
      DXGI_OUTPUT_DESC desc{};
      if (FAILED(output->GetDesc(&desc)) || !desc.AttachedToDesktop) continue;
      if (_wcsicmp(desc.DeviceName, gdi_device_name) != 0) continue;
      Microsoft::WRL::ComPtr<IDXGIOutput6> output6;
      if (FAILED(output.As(&output6))) return state;
      DXGI_OUTPUT_DESC1 desc1{};
      if (FAILED(output6->GetDesc1(&desc1))) return state;
      state.queried = true;
      state.color_space = desc1.ColorSpace;
      state.hdr10 = IsHdr10ColorSpace(desc1.ColorSpace);
      if (state.hdr10) {
        state.sdr_white_level = QuerySdrWhiteLevel(desc1.DeviceName);
      }
      return state;
    }
  }
  return state;
}

inline DisplayColorState QueryDisplayColorState(IDXGIOutput* output) {
  if (!output) return {};
  DXGI_OUTPUT_DESC desc{};
  if (FAILED(output->GetDesc(&desc))) return {};
  return QueryDisplayColorState(desc.DeviceName);
}

inline DisplayColorState QueryDisplayColorState(HMONITOR monitor) {
  if (!monitor) return {};
  MONITORINFOEXW info{};
  info.cbSize = sizeof(info);
  if (!GetMonitorInfoW(monitor, &info)) return {};
  return QueryDisplayColorState(info.szDevice);
}

}  // namespace crossdesk

#endif  // CROSSDESK_DISPLAY_COLOR_STATE_H_
