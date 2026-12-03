/*
 * Copyright (c) 2026 Farlink contributors
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include <settings_sync_wire.h>

namespace crossdesk::settings_sync {
namespace {
constexpr std::string_view kMagic = "FSY1";

bool Valid(const Frame& frame) {
  if (!frame.id) return false;
  if (frame.kind == Kind::result)
    return frame.payload.empty() && frame.code <= Code::expired;
  if (frame.code != Code::ok) return false;
  switch (frame.kind) {
    case Kind::chunk:
      return frame.payload.size() == kChunkBytes;
    case Kind::last_chunk:
      return !frame.payload.empty() && frame.payload.size() <= kChunkBytes;
    case Kind::push:
    case Kind::pull:
    case Kind::cancel:
      return frame.payload.empty();
    default:
      return false;
  }
}
}  // namespace

std::string Encode(const Frame& frame) {
  if (!Valid(frame)) return {};
  std::string bytes(kHeaderBytes + frame.payload.size(), '\0');
  bytes.replace(0, kMagic.size(), kMagic);
  bytes[4] = static_cast<char>(frame.kind);
  bytes[5] = static_cast<char>(frame.code);
  for (unsigned i = 0; i < 4; ++i)
    bytes[8 + i] = static_cast<char>((frame.id >> (8 * i)) & 0xff);
  if (!frame.payload.empty())
    bytes.replace(kHeaderBytes, frame.payload.size(), frame.payload);
  return bytes;
}

std::optional<Frame> Decode(std::string_view bytes) {
  if (bytes.size() < kHeaderBytes || bytes.size() > kMaxFrameBytes ||
      bytes.substr(0, kMagic.size()) != kMagic || bytes[6] || bytes[7])
    return std::nullopt;
  uint32_t id = 0;
  for (unsigned i = 0; i < 4; ++i)
    id |= static_cast<uint32_t>(static_cast<uint8_t>(bytes[8 + i])) << (8 * i);
  Frame frame{static_cast<Kind>(bytes[4]), id, static_cast<Code>(bytes[5]),
              bytes.substr(kHeaderBytes)};
  return Valid(frame) ? std::optional{frame} : std::nullopt;
}

bool Snapshot::Append(const Frame& frame) {
  if (complete_ || (frame.kind != Kind::chunk && frame.kind != Kind::last_chunk) ||
      !Valid(frame) || frame.payload.size() > kMaxSnapshotBytes - bytes_.size())
    return false;
  if (frame.kind == Kind::chunk &&
      frame.payload.size() == kMaxSnapshotBytes - bytes_.size())
    return false;  // A last chunk must fit inside the total limit.
  bytes_.append(frame.payload);
  complete_ = frame.kind == Kind::last_chunk;
  return true;
}

std::optional<Offer> Offer::Begin(const Frame& frame) {
  if ((frame.kind != Kind::push && frame.kind != Kind::pull) || !Valid(frame))
    return std::nullopt;
  return Offer(frame);
}

bool Offer::Append(const Frame& frame) {
  return direction == Kind::push && frame.id == id && snapshot_.Append(frame);
}

std::optional<Frame> Request::Begin(Kind direction, Clock::time_point now) {
  if (state_ || (direction != Kind::push && direction != Kind::pull)) return {};
  if (++next_id_ == 0) ++next_id_;
  state_.emplace(State{direction, now + kRequestTimeout, {}, {}});
  return Frame{direction, next_id_, Code::ok, {}};
}

void Request::Receive(const Frame& frame, Clock::time_point now) {
  if (!state_ || state_->result || now >= state_->deadline ||
      frame.id != next_id_ || !Valid(frame))
    return;
  if (frame.kind == Kind::result) {
    // Pull success requires actual snapshot data and a successful local import.
    if (frame.code != Code::ok || state_->direction == Kind::push)
      state_->result = frame.code;
  } else if (state_->direction == Kind::pull &&
             (frame.kind == Kind::chunk || frame.kind == Kind::last_chunk)) {
    if (!state_->snapshot.Append(frame))
      state_->result = Code::invalid;
    else if (state_->snapshot.Complete())
      state_->result = Code::ok;
  }
}

std::optional<Completion> Request::Take(Clock::time_point now) {
  if (!state_ || (!state_->result && now < state_->deadline)) return {};
  const auto code = state_->result.value_or(Code::expired);
  Completion result{state_->direction, code,
                    code == Code::ok ? state_->snapshot.Take() : std::string{}};
  state_.reset();
  return result;
}

std::optional<Frame> Request::Cancel() {
  if (!state_) return {};
  state_.reset();
  return Frame{Kind::cancel, next_id_, Code::ok, {}};
}

}  // namespace crossdesk::settings_sync
