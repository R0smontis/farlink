// SPDX-License-Identifier: GPL-3.0-only
#include "captured_nv12_frame.h"

#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <vector>

#include "libyuv.h"
#include "native_video_frame.h"

namespace {
using crossdesk::CapturedNv12FramePool;
using crossdesk::OwnedCapturedNv12Frame;

void Check(bool value, const char* message) {
  if (!value) {
    std::cerr << message << '\n';
    std::exit(1);
  }
}

void CheckDirectConversion() {
  // Deliberately not a power-of-two width, with padding between BGRA rows.
  constexpr int w = 34, h = 18, stride = w * 4 + 12;
  std::vector<uint8_t> bgra(stride * h);
  for (size_t i = 0; i < bgra.size(); ++i)
    bgra[i] = static_cast<uint8_t>(i * 43 + i / 7);
  std::vector<uint8_t> expected(w * h * 3 / 2);
  Check(libyuv::ARGBToNV12(bgra.data(), stride, expected.data(), w,
                           expected.data() + w * h, w, w, h) == 0, "reference");

  // A free-list cap of one is not an in-flight cap. Slow encoders retain
  // multiple independent frames without waiting on or corrupting each other.
  auto pool = CapturedNv12FramePool::Create(1);
  auto first = pool->ConvertFromArgb(bgra.data(), stride, w, h);
  Check(first && first->Size() == expected.size(), "create direct frame");
  MiniRtcVideoFrame input{};
  input.width = w;
  input.height = h;
  input.size = first->Size();
  input.native_frame = first->Descriptor();  // No legacy data pointer.
  Check(minirtc::IsValidVideoFrameInput(&input), "native-only MiniRTC input");
  minirtc::NativeVideoFrameRef queued(input.native_frame);
  minirtc::NativeVideoFrameRef static_replay(input.native_frame);
  Check(queued && static_replay && queued.Get()->owner == static_replay.Get()->owner,
        "static replay can retain the same immutable frame");
  const auto& planes = queued.Get()->payload.cpu_nv12;
  Check(planes.y_stride == w && planes.uv_stride == w &&
            planes.uv_plane == planes.y_plane + w * h &&
            std::equal(expected.begin(), expected.end(), planes.y_plane),
        "packed planes match old conversion byte for byte");
  first.reset();  // Capture callback has returned, encoder not yet finished.

  std::fill(bgra.begin(), bgra.end(), 0);
  auto second = pool->ConvertFromArgb(bgra.data(), stride, w, h);
  Check(second && second->Descriptor()->payload.cpu_nv12.y_plane != planes.y_plane,
        "in-flight storage not overwritten");
  auto resized = pool->ConvertFromArgb(bgra.data(), stride, w - 2, h - 2);
  Check(resized && resized->Size() == (w - 2) * (h - 2) * 3 / 2,
        "resize with both previous frames still live");

  // Only released storage may be recycled. The original queued frame is
  // still usable after source mutation, pool reuse, and capture shutdown.
  const auto* freeable = second->Descriptor()->payload.cpu_nv12.y_plane;
  second.reset();
  second = pool->ConvertFromArgb(bgra.data(), stride, w, h);
  Check(second && second->Descriptor()->payload.cpu_nv12.y_plane == freeable,
        "warm pool reuse");
  second.reset();
  resized.reset();
  static_replay.Reset();
  pool.reset();
  std::vector<uint8_t> copied(expected.size());
  auto* d = queued.Get();
  Check(d->copy_to_nv12(d->owner, copied.data(), copied.size() - 1) != 0,
        "reject short software encoder destination");
  Check(d->copy_to_nv12(d->owner, copied.data(), copied.size()) == 0 &&
            copied == expected, "software fallback after capture shutdown");
}

void CheckRawInputAndValidation() {
  auto pool = CapturedNv12FramePool::Create(0);
  std::vector<uint8_t> packed{10, 20, 30, 40, 80, 120};
  OwnedCapturedNv12Frame legacy(pool->CopyFrom(packed.data(), packed.size(), 2, 2));
  Check(legacy && legacy->Descriptor()->payload.cpu_nv12.y_plane != packed.data(),
        "borrowed raw NV12 still copied for legacy backends");
  packed[0] = 90;
  Check(legacy->Descriptor()->payload.cpu_nv12.y_plane[0] == 10, "raw ownership");
  Check(!pool->CopyFrom(packed.data(), 5, 2, 2), "short raw NV12");
  Check(!pool->CopyFrom(packed.data(), packed.size(), 0xfffffffeu, 0xfffffffeu),
        "impossible callback byte count");
  Check(!pool->ConvertFromArgb(nullptr, 8, 2, 2) &&
            !pool->ConvertFromArgb(packed.data(), 7, 2, 2) &&
            !pool->ConvertFromArgb(packed.data(), 16, 3, 2) &&
            !pool->ConvertFromArgb(packed.data(), 16, 2, 1) &&
            !pool->ConvertFromArgb(packed.data(), 8, 0, 2) &&
            !pool->ConvertFromArgb(packed.data(), 8, 2, -2) &&
            !pool->ConvertFromArgb(packed.data(), std::numeric_limits<int>::max(),
                                   65536, 65536),
        "reject invalid BGRA geometry before allocation or reading source");
}
}  // namespace

int main() {
  CheckDirectConversion();
  CheckRawInputAndValidation();
  std::cout << "captured_nv12_frame_test passed\n";
}
