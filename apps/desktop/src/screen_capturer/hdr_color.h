/*
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef CROSSDESK_HDR_COLOR_H_
#define CROSSDESK_HDR_COLOR_H_

#include <cstdint>
#include <utility>

namespace crossdesk {

// Windows composes an HDR desktop in scRGB (BT.709 primaries, linear gamma)
// with SDR white at the user's "SDR content brightness" setting. That setting
// is reported by DISPLAYCONFIG_SDR_WHITE_LEVEL in units of 80 nits / 1000, so
// 1000 is scRGB 1.0 and 2500 is scRGB 2.5.
constexpr uint32_t kSdrWhiteLevelUnity = 1000;

// Match the orientation-independent quality ceiling. Never enlarge a
// desktop or round the native size when no scaling was requested.
inline std::pair<uint32_t, uint32_t> CaptureExtentForShortEdge(
    uint32_t width, uint32_t height, int limit) {
  const uint32_t edge = width < height ? width : height;
  if (limit < 2 || edge <= static_cast<uint32_t>(limit)) return {width, height};
  const auto even = [edge, limit](uint32_t n) {
    return ((n * static_cast<uint32_t>(limit) + edge) / (2 * edge)) * 2;
  };
  return {even(width), even(height)};
}

struct SdrNormalization {
  // FP16 surfaces carry linear scRGB and need the sRGB transfer function.
  // BGRA8 surfaces were already converted by the OS and must not be processed
  // a second time.
  bool normalize = false;
  // scRGB value of SDR white. Unity for display-referred Advanced Color SDR
  // outputs and for HDR outputs whose white level could not be read (the
  // 80-nit nominal white is used then).
  float sdr_white_scale = 1.0f;
  // Confirmed HDR outputs only. HDR games place diffuse white and highlights
  // above SDR white; hard clipping there collapses distinct bright detail
  // into 255. The shader rolls off normalized peaks above 0.75 with a
  // continuous shoulder that scales RGB together, preserving hue. Tradeoff:
  // SDR white in HDR mode lands near 240/255 instead of 255, and the mapping
  // is a display-agnostic normalization rather than mastering-metadata-aware
  // tone mapping. FP16 Advanced Color SDR and BGRA8 output skip the shoulder.
  bool highlight_rolloff = false;
};

inline float SdrWhiteScale(uint32_t sdr_white_level) {
  return sdr_white_level ? static_cast<float>(sdr_white_level) /
                               static_cast<float>(kSdrWhiteLevelUnity)
                         : 1.0f;
}

inline SdrNormalization PlanSdrNormalization(bool fp16_source,
                                             bool hdr10_output,
                                             uint32_t sdr_white_level) {
  SdrNormalization plan;
  plan.normalize = fp16_source;
  // Advanced Color SDR (WCG) interprets 1.0 as the display reference white,
  // so no white-level scaling applies. HDR without a readable white level
  // falls back to the 80-nit nominal white, which is also unity.
  plan.sdr_white_scale =
      hdr10_output ? SdrWhiteScale(sdr_white_level) : 1.0f;
  plan.highlight_rolloff = fp16_source && hdr10_output;
  return plan;
}

}  // namespace crossdesk

#endif  // CROSSDESK_HDR_COLOR_H_
