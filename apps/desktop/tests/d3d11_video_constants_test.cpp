#include "platform/windows/gui/d3d11_video_constants.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <wrl/client.h>

#include "platform/windows/gui/d3d11_video_constants_upload.h"
#endif

namespace {

using crossdesk::BuildD3D11VideoConstants;
using crossdesk::D3D11VideoConstants;
using crossdesk::D3D11VideoConstantsCache;
using crossdesk::D3D11VideoConstantsKey;

constexpr D3D11VideoConstantsKey kBase{
    1920, 1080, 0, 3840, 2160, 1.0f, 0, 0, false, true, false};

void Check(bool condition, const char* label) {
  if (!condition) {
    std::fprintf(stderr, "FAIL: %s\n", label);
    std::exit(1);
  }
}

bool Near(float actual, float expected) {
  return std::abs(actual - expected) < 1e-6f;
}

void CheckGeometry() {
  const auto full = BuildD3D11VideoConstants(kBase);
  Check(Near(full.rect_ndc[0], -1.0f) && Near(full.rect_ndc[1], 1.0f) &&
            Near(full.rect_ndc[2], 1.0f) && Near(full.rect_ndc[3], -1.0f),
        "16:9 downscale covers the target");
  Check(Near(full.uv_step[0], 0.25f / 1920.0f) &&
            Near(full.uv_step[1], 0.25f / 1080.0f) &&
            full.uv_step[2] == 1.0f && full.uv_step[3] == 0.0f,
        "NV12 2x2 downscale taps");
  Check(full.color_flags[0] == 1.0f && full.color_flags[1] == 0.0f &&
            full.color_flags[2] == 0.0f && full.color_flags[3] == 0.0f,
        "BT.709 limited range and initialized reserved lanes");

  auto inset_key = kBase;
  inset_key.target_h = 1200;
  inset_key.content_y = 120;
  const auto inset = BuildD3D11VideoConstants(inset_key);
  Check(Near(inset.rect_ndc[1], 0.8f) && Near(inset.rect_ndc[3], -1.0f),
        "tab strip remains excluded");

  D3D11VideoConstantsKey crop_key{
      200, 100, 0, 100, 100, 1.0f, 0, 0, true, false, true};
  const auto bars = BuildD3D11VideoConstants(crop_key);
  Check(Near(bars.rect_ndc[0], -0.5f) && Near(bars.rect_ndc[2], 0.5f),
        "pillarbox placement");
  Check(bars.uv_step[0] == 0.0f && bars.uv_step[1] == 0.0f &&
            bars.uv_step[2] == 0.0f && bars.uv_step[3] == 1.0f &&
            bars.color_flags[1] == 1.0f,
        "1:1 BGRA without downscale taps");
  crop_key.zoom = 2.0f;
  crop_key.pan_x = 10;
  crop_key.pan_y = -5;
  const auto zoom = BuildD3D11VideoConstants(crop_key);
  Check(Near(zoom.rect_ndc[0], -0.9f) && Near(zoom.rect_ndc[2], 1.1f) &&
            std::abs(zoom.rect_ndc[1] - 2.1f) < 1e-6f &&
            std::abs(zoom.rect_ndc[3] + 1.9f) < 1e-6f,
        "zoom and pan can extend the quad beyond the clip space");
}

void CheckCache() {
  D3D11VideoConstantsCache cache;
  int uploads = 0;
  const auto upload = [&](const D3D11VideoConstants&) {
    ++uploads;
    return true;
  };

  for (int frame = 0; frame < 7200; ++frame) {
    Check(cache.Ensure(kBase, upload), "stable video constants");
  }
  Check(uploads == 1, "unchanged constants upload once, not once per draw");
  std::printf("7200 steady draws: baseline uploads=7200, cached uploads=%d\n",
              uploads);

  // Every shader input participates in equality, independent of field padding.
  D3D11VideoConstantsKey cases[11];
  for (auto& item : cases) item = kBase;
  ++cases[0].target_w;
  ++cases[1].target_h;
  ++cases[2].content_y;
  ++cases[3].source_w;
  ++cases[4].source_h;
  cases[5].zoom = 1.1f;
  ++cases[6].pan_x;
  ++cases[7].pan_y;
  cases[8].is_bgra = true;
  cases[9].bt709 = false;
  cases[10].full_range = true;
  for (const auto& changed : cases) {
    const auto previous = uploads;
    Check(cache.Ensure(changed, upload) && cache.Ensure(changed, upload) &&
              cache.Ensure(kBase, upload) && uploads == previous + 2,
          "each changed input writes once; reuse and reversion are correct");
  }

  auto empty = kBase;
  empty.content_y = empty.target_h;
  const auto before_empty = uploads;
  Check(!cache.Ensure(empty, upload), "an empty draw does not upload");
  empty = kBase;
  empty.source_h = 0;
  Check(!cache.Ensure(empty, upload), "an empty source does not upload");
  empty = kBase;
  empty.zoom = std::numeric_limits<float>::quiet_NaN();
  Check(!cache.Ensure(empty, upload), "nonfinite zoom cannot become a cache key");
  Check(cache.Ensure(kBase, upload) && uploads == before_empty,
        "invalid geometry leaves the valid buffer contents untouched");

  const auto fail = [&](const D3D11VideoConstants&) {
    ++uploads;
    return false;
  };
  Check(!cache.Ensure(cases[10], fail) && uploads == before_empty + 1,
        "a failed Map does not produce a successful draw");
  Check(cache.Ensure(kBase, upload) && uploads == before_empty + 2,
        "a failed update does not leave the old key active");
  Check(!cache.Ensure(cases[10], fail) && cache.Ensure(cases[10], upload) &&
            uploads == before_empty + 4,
        "a failed update does not enable a hit for the new key");

  cache.Reset();
  Check(cache.Ensure(cases[10], upload) && uploads == before_empty + 5,
        "same values still upload after constant-buffer recreation");
}

#ifdef _WIN32
void CheckWarpBuffer() {
  using crossdesk::CreateD3D11VideoConstantsBuffer;
  using crossdesk::UploadD3D11VideoConstants;
  using Microsoft::WRL::ComPtr;

  ComPtr<ID3D11Device> device;
  ComPtr<ID3D11DeviceContext> context;
  Check(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr,
                                    0, nullptr, 0, D3D11_SDK_VERSION,
                                    &device, nullptr, &context)),
        "WARP D3D11 device available");
  ComPtr<ID3D11Buffer> buffer;
  Check(SUCCEEDED(CreateD3D11VideoConstantsBuffer(device.Get(), &buffer)),
        "production dynamic constant-buffer creation");

  D3D11_BUFFER_DESC readback_desc{};
  readback_desc.ByteWidth = sizeof(D3D11VideoConstants);
  readback_desc.Usage = D3D11_USAGE_STAGING;
  readback_desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  ComPtr<ID3D11Buffer> readback;
  Check(SUCCEEDED(device->CreateBuffer(&readback_desc, nullptr, &readback)),
        "readback buffer creation");

  auto check_bytes = [&](const D3D11VideoConstantsKey& key) {
    const auto expected = BuildD3D11VideoConstants(key);
    context->CopyResource(readback.Get(), buffer.Get());
    D3D11_MAPPED_SUBRESOURCE mapped{};
    Check(SUCCEEDED(context->Map(readback.Get(), 0, D3D11_MAP_READ, 0, &mapped)),
          "WARP readback Map");
    Check(std::memcmp(mapped.pData, &expected, sizeof(expected)) == 0,
          "WARP constant buffer contains the exact expected shader bytes");
    context->Unmap(readback.Get(), 0);
  };
  D3D11VideoConstantsCache cache;
  int uploads = 0;
  auto upload = [&](const D3D11VideoConstants& constants) {
    ++uploads;
    return SUCCEEDED(
        UploadD3D11VideoConstants(context.Get(), buffer.Get(), constants));
  };
  Check(cache.Ensure(kBase, upload) && cache.Ensure(kBase, upload) && uploads == 1,
        "production Map runs once for two draws with the same key");
  check_bytes(kBase);
  auto changed = kBase;
  changed.full_range = true;
  changed.content_y = 30;
  Check(cache.Ensure(changed, upload) && uploads == 2,
        "production Map runs again for changed color and geometry");
  check_bytes(changed);

  buffer.Reset();
  Check(SUCCEEDED(CreateD3D11VideoConstantsBuffer(device.Get(), &buffer)),
        "replacement constant buffer creation");
  cache.Reset();
  Check(cache.Ensure(changed, upload) && uploads == 3,
        "production Map initializes the replacement even with the same key");
  check_bytes(changed);
  std::puts("PASS: D3D11 WARP buffer creation, Map/Unmap and readback");
}
#endif

}  // namespace

int main() {
  CheckGeometry();
  CheckCache();
#ifdef _WIN32
  CheckWarpBuffer();
#endif
  std::puts("PASS: D3D11 video constant geometry and upload cache");
}
