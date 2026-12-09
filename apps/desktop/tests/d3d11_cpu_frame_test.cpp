#include "platform/windows/gui/d3d11_cpu_frame.h"

#include <cstdio>
#include <type_traits>

namespace {
using crossdesk::D3D11CpuFrame;
using crossdesk::D3D11CpuUploadCache;

int failures = 0;
void Check(bool ok, const char* message) {
  if (!ok) {
    std::fprintf(stderr, "%s\n", message);
    ++failures;
  }
}
}  // namespace

int main() {
  static_assert(std::is_const_v<D3D11CpuFrame::element_type>);
  // Two packed 2x2 NV12 snapshots of equal dimensions, different Y/UV values.
  auto a = std::make_shared<const std::vector<std::uint8_t>>(
      std::initializer_list<std::uint8_t>{1, 1, 1, 1, 2, 2});
  auto b = std::make_shared<const std::vector<std::uint8_t>>(
      std::initializer_list<std::uint8_t>{3, 3, 3, 3, 4, 4});
  auto redraw = a;
  D3D11CpuUploadCache cache;
  unsigned uploads = 0;
  bool fail_uv = false;
  std::uint8_t resident_y = 0, resident_uv = 0;
  auto upload = [&](const std::uint8_t* p) {
    ++uploads;
    resident_y = p[0];
    if (fail_uv) return false;
    resident_uv = p[4];
    return true;
  };
  Check(!cache.Ensure({}, upload) && uploads == 0, "empty frame uploaded");
  Check(cache.Ensure(a, upload) && uploads == 1, "first frame was not uploaded");
  a.reset();  // Queue replaced while the video thread holds a redraw snapshot.
  Check(redraw && (*redraw)[4] == 2, "redraw lost its backing");
  for (int i = 0; i < 32; ++i) {
    Check(cache.Ensure(redraw, upload), "redraw lost its resident texture");
  }
  Check(uploads == 1, "viewport-only redraw uploaded unchanged NV12 planes");

  // Failing after Y has moved must invalidate *both* potential cache hits.
  fail_uv = true;
  Check(!cache.Ensure(b, upload) && uploads == 2 && resident_y == 3 &&
            resident_uv == 2, "partial upload did not fail as expected");
  fail_uv = false;
  Check(cache.Ensure(redraw, upload) && uploads == 3 && resident_y == 1 &&
            resident_uv == 2, "reused a damaged texture after partial upload");
  Check(cache.Ensure(b, upload) && uploads == 4 && resident_uv == 4,
        "different equal-sized frame skipped upload");
  Check(cache.Ensure(b, upload) && uploads == 4, "new frame was not cached");

  cache.Reset();  // Device loss/rebind: fresh textures, same decoded snapshot.
  Check(cache.Ensure(b, upload) && uploads == 5, "device reset reused stale planes");
  std::weak_ptr<const std::vector<std::uint8_t>> observer = b;
  b.reset();
  Check(observer.expired(), "upload cache pins retired CPU pixels");
  return failures ? 1 : 0;
}
