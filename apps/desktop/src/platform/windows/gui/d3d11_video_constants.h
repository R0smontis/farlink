#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <optional>

namespace crossdesk {

// Exactly matches the three float4s in the HLSL RenderParams constant buffer.
struct D3D11VideoConstants {
  float rect_ndc[4];
  float uv_step[4];
  float color_flags[4];
};

static_assert(sizeof(D3D11VideoConstants) == 48);
static_assert(offsetof(D3D11VideoConstants, uv_step) == 16);
static_assert(offsetof(D3D11VideoConstants, color_flags) == 32);

struct D3D11VideoConstantsKey {
  int target_w;
  int target_h;
  int content_y;  // Already clamped to the swap-chain bounds.
  int source_w;
  int source_h;
  float zoom;
  int pan_x;
  int pan_y;
  bool is_bgra;
  bool bt709;
  bool full_range;

  bool operator==(const D3D11VideoConstantsKey& other) const {
    return target_w == other.target_w && target_h == other.target_h &&
           content_y == other.content_y && source_w == other.source_w &&
           source_h == other.source_h && zoom == other.zoom &&
           pan_x == other.pan_x && pan_y == other.pan_y &&
           is_bgra == other.is_bgra && bt709 == other.bt709 &&
           full_range == other.full_range;
  }
};

// Expects a positive source and target area and valid viewing transform.
inline D3D11VideoConstants BuildD3D11VideoConstants(
    const D3D11VideoConstantsKey& key) {
  const int content_h = key.target_h - key.content_y;
  int video_x = 0;
  int video_y = key.content_y;
  int video_w = key.target_w;
  int video_h = content_h;
  const double src_aspect = static_cast<double>(key.source_w) / key.source_h;
  const double dst_aspect = static_cast<double>(key.target_w) / content_h;
  if (src_aspect > dst_aspect) {
    video_h = std::max(1, static_cast<int>(key.target_w / src_aspect + 0.5));
    video_y = key.content_y + (content_h - video_h) / 2;
  } else {
    video_w = std::max(1, static_cast<int>(content_h * src_aspect + 0.5));
    video_x = (key.target_w - video_w) / 2;
  }
  if (key.zoom != 1.0f) {
    video_w = std::max(1, static_cast<int>(std::lround(video_w * key.zoom)));
    video_h = std::max(1, static_cast<int>(std::lround(video_h * key.zoom)));
    video_x = (key.target_w - video_w) / 2 + key.pan_x;
    video_y = key.content_y + (content_h - video_h) / 2 + key.pan_y;
  }

  const bool downscale = key.source_w > video_w + 1 || key.source_h > video_h + 1;
  D3D11VideoConstants params{};
  params.rect_ndc[0] = 2.0f * static_cast<float>(video_x) / key.target_w - 1.0f;
  params.rect_ndc[1] = 1.0f - 2.0f * static_cast<float>(video_y) / key.target_h;
  params.rect_ndc[2] =
      2.0f * static_cast<float>(video_x + video_w) / key.target_w - 1.0f;
  params.rect_ndc[3] =
      1.0f - 2.0f * static_cast<float>(video_y + video_h) / key.target_h;
  params.uv_step[0] = downscale ? (0.25f / static_cast<float>(video_w)) : 0.0f;
  params.uv_step[1] = downscale ? (0.25f / static_cast<float>(video_h)) : 0.0f;
  params.uv_step[2] = downscale ? 1.0f : 0.0f;
  params.uv_step[3] = key.is_bgra ? 1.0f : 0.0f;
  params.color_flags[0] = key.bt709 ? 1.0f : 0.0f;
  params.color_flags[1] = key.full_range ? 1.0f : 0.0f;
  return params;
}

// On the render thread, for the lifetime of the renderer-owned constant
// buffer. Frame pixels and decoder texture ownership are entirely separate.
class D3D11VideoConstantsCache {
 public:
  template <typename Upload>
  bool Ensure(const D3D11VideoConstantsKey& key, Upload&& upload) {
    if (resident_ && *resident_ == key) return true;
    if (key.target_w <= 0 || key.content_y < 0 || key.content_y >= key.target_h ||
        key.source_w <= 0 || key.source_h <= 0 ||
        !std::isfinite(key.zoom) || key.zoom <= 0.0f) {
      return false;
    }

    Reset();
    if (!upload(BuildD3D11VideoConstants(key))) return false;
    resident_ = key;
    return true;
  }

  void Reset() { resident_.reset(); }

 private:
  std::optional<D3D11VideoConstantsKey> resident_;
};

}  // namespace crossdesk
