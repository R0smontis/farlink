// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <clipboard_image_wire.h>
#include "file_transfer_pacer.h"

namespace crossdesk::clipboard_image {

// A single approved peer's window on the current image. No pixel data lives
// here. Receipts can arrive on the RTC thread, even inside the send callback.
class ImageFlow {
 public:
  using Pacer = file_transfer::FilePacer;
  using Time = Pacer::Time;
  enum class Step { Wait, Ready, Finished };

  ImageFlow(std::shared_ptr<Pacer> pacer, uint32_t id, uint32_t total,
            uint64_t generation, bool feedback)
      : pacer_(std::move(pacer)), id_(id), total_(total), generation_(generation),
        feedback_(feedback), stride_(feedback ? 4096 : 16384),
        count_(total && total <= kMaxImageBytes ? (total + stride_ - 1) / stride_ : 0) {
    if (feedback_) stamps_.reserve(count_);
  }

  ~ImageFlow() { if (pacer_) pacer_->Finished(FlowId()); }

  Step Next(std::string_view png, std::string& packet, Time now) {
    std::lock_guard lock(mutex_);
    if (!pacer_ || !id_ || sent_ >= count_ || png.size() != total_) return Step::Finished;
    if (feedback_ && sent_ > acked_ && now - stamps_[acked_] > std::chrono::seconds(8))
      return Step::Finished;
    const auto part = png.substr(size_t(sent_) * stride_, stride_);
    const auto flight = feedback_ ? uint64_t(sent_ - acked_) * stride_ : 0;
    if (!pacer_->Acquire(FlowId(), static_cast<uint32_t>(part.size()), flight, true,
                         now, feedback_, last_packet_, true)) return Step::Wait;
    packet = Frame(kChunk, id_, total_, sent_, count_, part, stride_);
    if (feedback_) stamps_.push_back(now);
    last_packet_ = now;
    ++sent_;
    return Step::Ready;
  }

  bool Acknowledge(std::string_view frame, uint64_t generation, Time now) {
    if (!feedback_ || generation_ != generation || frame.size() != kHeaderBytes ||
        !IsImageFrame(frame) || Read32(frame.data() + 8) != kProgress ||
        Read32(frame.data() + 12) != id_ || Read32(frame.data() + 16) != total_ ||
        Read32(frame.data() + 24) != count_ || Read32(frame.data() + 28) != stride_) return false;
    const auto end = Read32(frame.data() + 20);
    std::lock_guard lock(mutex_);
    if (end <= acked_ || end > sent_ || now < stamps_[end - 1]) return false;
    const auto bytes = (std::min)(end * stride_, total_) - acked_ * stride_;
    pacer_->Delivered(bytes, stamps_[end - 1], now);
    acked_ = end;
    return true;
  }

 private:
  uint64_t FlowId() const { return (uint64_t{1} << 32) | id_; }
  const std::shared_ptr<Pacer> pacer_;
  const uint32_t id_, total_;
  const uint64_t generation_;
  const bool feedback_;
  const uint32_t stride_, count_;
  std::mutex mutex_;
  uint32_t sent_ = 0, acked_ = 0;
  std::vector<Time> stamps_;
  std::optional<Time> last_packet_;
};

}  // namespace crossdesk::clipboard_image
