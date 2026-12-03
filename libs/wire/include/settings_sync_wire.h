/*
 * Copyright (c) 2026 Farlink contributors
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef CROSSLINK_SETTINGS_SYNC_WIRE_H_
#define CROSSLINK_SETTINGS_SYNC_WIRE_H_

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace crossdesk::settings_sync {

// V1 carries the same opaque snapshot as file export, through reliable native
// frames kept below the transport's KCP message limit.
inline constexpr std::size_t kHeaderBytes = 12;
inline constexpr std::size_t kChunkBytes = 32 * 1024;
inline constexpr std::size_t kMaxSnapshotBytes = 256 * 1024;
inline constexpr std::size_t kMaxFrameBytes = kHeaderBytes + kChunkBytes;
inline constexpr auto kOfferTimeout = std::chrono::seconds(30);
inline constexpr auto kRequestTimeout = std::chrono::seconds(40);

using Clock = std::chrono::steady_clock;

enum class Kind : uint8_t { push = 1, pull, chunk, last_chunk, result, cancel };
enum class Code : uint8_t {
  ok, denied, busy, invalid, unavailable, failed, expired,
};

struct Frame {
  Kind kind;
  uint32_t id;
  Code code = Code::ok;
  std::string_view payload;
};

std::string Encode(const Frame& frame);
std::optional<Frame> Decode(std::string_view bytes);

// Sinks receive exactly one ordered reliable message per invocation.
template <typename Send>
bool SendSnapshot(uint32_t id, std::string_view snapshot, Send&& send) {
  if (snapshot.empty() || snapshot.size() > kMaxSnapshotBytes) return false;
  while (snapshot.size() > kChunkBytes) {
    if (!send(Frame{Kind::chunk, id, Code::ok, snapshot.substr(0, kChunkBytes)}))
      return false;
    snapshot.remove_prefix(kChunkBytes);
  }
  return send(Frame{Kind::last_chunk, id, Code::ok, snapshot});
}

class Snapshot {
 public:
  bool Append(const Frame& frame);
  bool Complete() const { return complete_; }
  std::string Take() { return std::exchange(bytes_, {}); }

 private:
  std::string bytes_;
  bool complete_ = false;
};

class Offer {
 public:
  static std::optional<Offer> Begin(const Frame& frame);
  bool Append(const Frame& frame);
  bool Ready() const { return direction == Kind::pull || snapshot_.Complete(); }
  std::string TakeSnapshot() { return snapshot_.Take(); }

  const Kind direction;
  const uint32_t id;

 private:
  explicit Offer(const Frame& frame) : direction(frame.kind), id(frame.id) {}
  Snapshot snapshot_;
};

struct Completion {
  Kind direction;
  Code code;
  std::string snapshot;
};

// One explicit local UI action authorizes one transaction on its session. No
// response can grant itself permission to overwrite the requesting device.
class Request {
 public:
  std::optional<Frame> Begin(Kind direction, Clock::time_point now);
  void Receive(const Frame& frame, Clock::time_point now);
  std::optional<Completion> Take(Clock::time_point now);
  std::optional<Frame> Cancel();

 private:
  struct State {
    Kind direction;
    Clock::time_point deadline;
    Snapshot snapshot;
    std::optional<Code> result;
  };
  uint32_t next_id_ = 0;
  std::optional<State> state_;
};

}  // namespace crossdesk::settings_sync
#endif
