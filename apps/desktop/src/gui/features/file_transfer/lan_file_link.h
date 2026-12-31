#pragma once

#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>

#include <file_transfer_core.h>
#include <nlohmann/json.hpp>

#include "lan_file_stream.h"

namespace crossdesk::file_transfer {
using Control = std::function<bool(const nlohmann::json&)>;
using Deliver = std::function<bool(const char*, size_t)>;
inline constexpr char kLanFileType[] = "lan_file_v1";
inline constexpr auto kLanReportWait = std::chrono::milliseconds(1100);

// Drag and paste retain their existing authorization and staging destinations.
// Neither may fall through to the default download directory.
struct LanTarget {
  enum Kind { File, Drag, Paste } kind = File;
  uint32_t token = 0;
};

// Capability belongs to the admitted peer, not to an ICE pair. The first
// SRTP report can arrive on either side of the host information message.
// A disengaged optional means the corresponding report is still pending.
struct LanNegotiation {
  std::optional<bool> supported;
  std::optional<LanRoute> route;

  bool Pending() const {
    if (supported == false || (route && !*route)) return false;
    return !route || !supported.has_value();
  }
  bool Ready() const { return supported.value_or(false) && route && *route; }
  void UpdateRoute(const LanRoute& pair, bool encrypted) {
    if (pair && !encrypted) route.reset();
    else route = pair;
  }
};

// The existing reliable control stream carries only the offer, the matching
// reply and an optional resume offset. File ACKs retain their original route.
struct LanOffer {
  uint32_t id;
  uint64_t total;
  std::string pin;
  LanTarget target{};
  bool adaptive_chunks = false;
  static std::optional<LanOffer> Parse(const nlohmann::json& message);
  void Receive(LanFileStream& stream, const Control& send, const Deliver& deliver) const;
};

class LanSend {
 public:
  // The pump thread calls Start, Pump and Write. Other threads may only use
  // Reply and Stop. A late reply cannot change an already selected path.
  void Start(const LanRoute& route, const SendState& file, const Control& send,
             LanTarget target = {});
  void Reply(const nlohmann::json& message);
  void Stop();
  bool Stopped() { std::lock_guard lock(mutex_); return stopped_; }
  bool Write(const char* bytes, size_t size);
  bool Pump(Session& session, std::vector<char>& packet, bool paused);
  bool Active() const { return active_; }

 private:
  std::mutex mutex_;
  std::condition_variable changed_;
  bool stopped_ = false, answered_ = false, switched_ = false;
  unsigned port_ = 0;
  std::string pin_, peer_pin_;
  std::optional<uint64_t> resume_;
  std::unique_ptr<LanFileStream> stream_;
  uint32_t id_ = 0;
  bool active_ = false;
  bool adaptive_chunks_ = false;
  Session::Clock::time_point failed_{};
};
}  // namespace crossdesk::file_transfer
