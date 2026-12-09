#pragma once

#include <cstdint>
#include <memory>
#include <vector>

namespace crossdesk {

// A decoder callback owns the source bytes only until it returns. Copy once at
// admission, then share this immutable snapshot with redraw and snapshot readers.
using D3D11CpuFrame = std::shared_ptr<const std::vector<std::uint8_t>>;

// Used only on the video thread. Resizing the swap chain preserves the dynamic
// Y/UV textures; replacing the D3D device does not. Do not pin an old frame.
class D3D11CpuUploadCache {
 public:
  template <class Upload>
  bool Ensure(const D3D11CpuFrame& frame, Upload&& upload) {
    if (!frame) return false;
    if (uploaded_.lock() == frame) return true;

    // The Y plane may have changed even if the UV upload failed. Neither the
    // old nor new snapshot can then be assumed resident.
    Reset();
    if (!upload(frame->data())) return false;
    uploaded_ = frame;
    return true;
  }

  void Reset() { uploaded_.reset(); }

 private:
  std::weak_ptr<const std::vector<std::uint8_t>> uploaded_;
};

}  // namespace crossdesk
