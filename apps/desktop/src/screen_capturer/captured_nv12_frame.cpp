/*
 * @Author: DI JUNKUN
 * @Date: 2026-09-04
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#include "captured_nv12_frame.h"

#include <algorithm>
#include <cstring>
#include <limits>
#include <new>
#include <utility>

#include "libyuv.h"

namespace crossdesk {
namespace {

bool GetNv12Size(uint32_t width, uint32_t height, size_t* size) {
  if (!size || width == 0 || height == 0 || (width & 1U) || (height & 1U)) {
    return false;
  }
  // cb_desktop_data's byte count is an int even on 64-bit hosts.
  const uint64_t pixels = static_cast<uint64_t>(width) * height;
  if (pixels > static_cast<uint64_t>((std::numeric_limits<int>::max)()) * 2 / 3)
    return false;
  *size = static_cast<size_t>(pixels + pixels / 2);
  return true;
}

}  // namespace

std::shared_ptr<CapturedNv12FramePool> CapturedNv12FramePool::Create(
    size_t max_cached_buffers) {
  return std::shared_ptr<CapturedNv12FramePool>(
      new CapturedNv12FramePool(max_cached_buffers));
}

CapturedNv12FramePool::CapturedNv12FramePool(size_t max_cached_buffers)
    : max_cached_buffers_(max_cached_buffers) {
  // Returning an encoder-owned buffer from its destructor must not allocate.
  free_buffers_.reserve(max_cached_buffers_);
}

CapturedNv12Frame* CapturedNv12FramePool::CopyFrom(const uint8_t* data,
                                                   size_t size,
                                                   uint32_t width,
                                                   uint32_t height) {
  size_t required_size = 0;
  if (!data || !GetNv12Size(width, height, &required_size) ||
      size < required_size) {
    return nullptr;
  }

  auto frame = Allocate(required_size, width, height);
  if (frame) std::memcpy(frame->storage_.data(), data, required_size);
  return frame.release();
}

OwnedCapturedNv12Frame CapturedNv12FramePool::ConvertFromArgb(
    const uint8_t* data, int stride, int width, int height) {
  size_t required_size = 0;
  if (!data || width <= 0 || height <= 0 ||
      width > (std::numeric_limits<int>::max)() / 4 || stride < width * 4 ||
      !GetNv12Size(width, height, &required_size)) {
    return {};
  }
  auto frame = Allocate(required_size, width, height);
  if (!frame) return {};
  auto* y = frame->storage_.data();
  auto* uv = y + static_cast<size_t>(width) * height;
  if (libyuv::ARGBToNV12(data, stride, y, width, uv, width, width, height) != 0)
    return {};
  return frame;
}

OwnedCapturedNv12Frame CapturedNv12FramePool::Allocate(
    size_t required_size, uint32_t width, uint32_t height) {
  std::vector<uint8_t> storage;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    auto best = free_buffers_.end();
    for (auto it = free_buffers_.begin(); it != free_buffers_.end(); ++it) {
      if (it->capacity() < required_size) {
        continue;
      }
      if (best == free_buffers_.end() || it->capacity() < best->capacity()) {
        best = it;
      }
    }
    if (best == free_buffers_.end() && !free_buffers_.empty()) {
      best = std::max_element(
          free_buffers_.begin(), free_buffers_.end(),
          [](const auto& lhs, const auto& rhs) {
            return lhs.capacity() < rhs.capacity();
          });
    }
    if (best != free_buffers_.end()) {
      storage = std::move(*best);
      free_buffers_.erase(best);
    }
  }

  try {
    storage.resize(required_size);
    return OwnedCapturedNv12Frame(new CapturedNv12Frame(
        shared_from_this(), std::move(storage), width, height));
  } catch (...) {
    return nullptr;
  }
}

void CapturedNv12FramePool::Recycle(std::vector<uint8_t> storage) {
  if (max_cached_buffers_ == 0 || storage.empty()) {
    return;
  }

  std::lock_guard<std::mutex> lock(mutex_);
  if (free_buffers_.size() < max_cached_buffers_) {
    free_buffers_.push_back(std::move(storage));
    return;
  }

  auto smallest = std::min_element(
      free_buffers_.begin(), free_buffers_.end(),
      [](const auto& lhs, const auto& rhs) {
        return lhs.capacity() < rhs.capacity();
      });
  if (smallest != free_buffers_.end() &&
      smallest->capacity() < storage.capacity()) {
    *smallest = std::move(storage);
  }
}

CapturedNv12Frame::CapturedNv12Frame(
    std::shared_ptr<CapturedNv12FramePool> pool,
    std::vector<uint8_t> storage, uint32_t width, uint32_t height)
    : pool_(std::move(pool)),
      storage_(std::move(storage)),
      width_(width),
      height_(height) {
  descriptor_.struct_size = sizeof(descriptor_);
  descriptor_.type = MiniRtcNativeVideoFrameCpuNv12;
  descriptor_.width = width_;
  descriptor_.height = height_;
  descriptor_.payload.cpu_nv12 = {
      storage_.data(), storage_.data() + static_cast<size_t>(width_) * height_,
      width_, width_};
  descriptor_.owner = this;
  descriptor_.retain = &RetainOwner;
  descriptor_.release = &ReleaseOwner;
  descriptor_.copy_to_nv12 = &CopyToNv12;
}

CapturedNv12Frame::~CapturedNv12Frame() {
  if (pool_) {
    pool_->Recycle(std::move(storage_));
  }
}

void CapturedNv12FrameReleaser::operator()(CapturedNv12Frame* frame) const {
  frame->Release();
}

void CapturedNv12Frame::AddRef() {
  references_.fetch_add(1, std::memory_order_relaxed);
}

void CapturedNv12Frame::Release() {
  if (references_.fetch_sub(1, std::memory_order_acq_rel) == 1) {
    delete this;
  }
}

void CapturedNv12Frame::RetainOwner(void* owner) {
  static_cast<CapturedNv12Frame*>(owner)->AddRef();
}

void CapturedNv12Frame::ReleaseOwner(void* owner) {
  static_cast<CapturedNv12Frame*>(owner)->Release();
}

int CapturedNv12Frame::CopyToNv12(void* owner, uint8_t* destination,
                                  size_t destination_size) {
  auto* frame = static_cast<CapturedNv12Frame*>(owner);
  if (!frame || !destination || destination_size < frame->Size()) {
    return -1;
  }
  std::memcpy(destination, frame->storage_.data(), frame->Size());
  return 0;
}

}  // namespace crossdesk
