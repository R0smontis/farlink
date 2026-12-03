/*
 * Copyright (c) 2026 Farlink contributors
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include <array>
#include <iostream>
#include <string>

#include <remote_action.h>
#include <settings_sync_wire.h>

namespace {
using namespace crossdesk::settings_sync;
using namespace std::chrono_literals;
constexpr auto kNow = Clock::time_point{} + 1s;
int failures = 0;

bool Check(bool condition, const char* message) {
  if (!condition) {
    std::cerr << "FAIL: " << message << '\n';
    ++failures;
  }
  return condition;
}

// Send each encoded message to the other peer through the production decoder.
template <typename Receive>
bool Deliver(const Frame& frame, Receive receive) {
  const auto bytes = Encode(frame);
  if (const auto decoded = Decode(bytes)) {
    receive(*decoded);
    return true;
  }
  return false;
}

void TransferInBothDirections(std::string_view snapshot) {
  Request requester;
  const auto push = requester.Begin(Kind::push, kNow);
  std::optional<Offer> receiver;
  if (!Check(push && Deliver(*push, [&](const Frame& frame) {
        if (auto offer = Offer::Begin(frame)) receiver.emplace(std::move(*offer));
      }) && receiver, "a push creates an offer on the receiving peer")) return;
  Check(!receiver->Ready(), "a push cannot be approved until all bytes arrive");
  Check(SendSnapshot(push->id, snapshot, [&](const Frame& frame) {
    return Deliver(frame, [&](const Frame& decoded) {
      Check(receiver->Append(decoded), "the receiving peer stages only matching chunks");
    });
  }), "the sending peer can frame every legal snapshot size");
  Check(receiver->Ready() && !requester.Take(kNow),
        "the push has no result until the receiving peer decides");
  Check(receiver->TakeSnapshot() == snapshot, "approved push bytes are preserved exactly");
  Deliver({Kind::result, receiver->id, Code::ok, {}}, [&](const Frame& frame) {
    requester.Receive(frame, kNow);
  });
  const auto pushed = requester.Take(kNow);
  Check(pushed && pushed->direction == Kind::push && pushed->code == Code::ok,
        "the sender receives the push acknowledgement");

  const auto pull = requester.Begin(Kind::pull, kNow);
  receiver.reset();
  if (!Check(pull && Deliver(*pull, [&](const Frame& frame) {
        if (auto offer = Offer::Begin(frame)) receiver.emplace(std::move(*offer));
      }) && receiver && receiver->Ready(), "a pull stages a request with no data")) return;
  Deliver({Kind::result, receiver->id, Code::ok, {}}, [&](const Frame& frame) {
    requester.Receive(frame, kNow);
  });
  Check(!requester.Take(kNow), "pull does not accept a success status in place of data");
  Check(SendSnapshot(receiver->id, snapshot, [&](const Frame& frame) {
    return Deliver(frame, [&](const Frame& decoded) { requester.Receive(decoded, kNow); });
  }), "a granting peer can send a full pull snapshot");
  const auto pulled = requester.Take(kNow);
  Check(pulled && pulled->direction == Kind::pull && pulled->code == Code::ok &&
            pulled->snapshot == snapshot && !requester.Take(kNow),
        "the pull is complete exactly once and returns the source snapshot");
}

void RejectStaleReplies() {
  Request requester;
  const auto receive = [&](const Frame& frame) { requester.Receive(frame, kNow + 1s); };
  Deliver({Kind::last_chunk, 1, Code::ok, "unsolicited"}, receive);
  Check(!requester.Take(kNow), "unsolicited settings cannot initiate a pull");
  const auto first = requester.Begin(Kind::pull, kNow);
  Check(first && !requester.Begin(Kind::push, kNow), "a second action cannot replace an active request");
  requester.Cancel();
  const auto second = requester.Begin(Kind::push, kNow);
  if (!first || !second) return;
  Deliver({Kind::result, first->id, Code::ok, {}}, receive);
  Deliver({Kind::last_chunk, second->id, Code::ok, "wrong direction"}, receive);
  Check(!requester.Take(kNow + 2s), "stale replies and wrong-direction data cannot commit");
  Deliver({Kind::result, second->id, Code::denied, {}}, receive);
  const auto denied = requester.Take(kNow + 2s);
  Check(denied && denied->code == Code::denied && denied->snapshot.empty(),
        "decline is reported without a snapshot");

  const auto expired = requester.Begin(Kind::pull, kNow);
  if (!expired) return;
  const auto deadline = kNow + kRequestTimeout;
  Deliver({Kind::last_chunk, expired->id, Code::ok, "late"}, [&](const Frame& frame) {
    requester.Receive(frame, deadline);
  });
  const auto result = requester.Take(deadline);
  Check(result && result->code == Code::expired && result->snapshot.empty(),
        "a response at the deadline cannot import settings");
}

void RejectMalformedAndOversized() {
  const auto wire = Encode({Kind::pull, 0x12345678, Code::ok, {}});
  for (std::size_t i = 0; i < wire.size(); ++i)
    Check(!Decode(std::string_view(wire).substr(0, i)), "truncated control frame rejected");
  Check(!Decode(wire + "x"), "control frame cannot smuggle payload bytes");
  for (const auto i : {0, 4, 5, 6, 7}) {
    auto corrupt = wire;
    corrupt[i] = static_cast<char>(255);
    Check(!Decode(corrupt), "invalid magic, kind, status or reserved bits rejected");
  }
  Check(!Decode(std::string(kMaxFrameBytes + 1, 'x')), "oversized frames are rejected");
  Check(Encode({Kind::push, 0, Code::ok, {}}).empty(), "zero request id rejected");
  Check(Encode({Kind::chunk, 1, Code::ok, "short"}).empty(), "short nonfinal chunks rejected");
  Check(Encode({Kind::last_chunk, 1, Code::ok, {}}).empty(), "empty final chunk rejected");
  const auto chunks = std::string(kChunkBytes, 'x');
  Request requester;
  const auto pull = requester.Begin(Kind::pull, kNow);
  if (!pull) return;
  for (std::size_t i = 0; i < kMaxSnapshotBytes / kChunkBytes; ++i) {
    Deliver({Kind::chunk, pull->id, Code::ok, chunks}, [&](const Frame& frame) {
      requester.Receive(frame, kNow);
    });
  }
  const auto result = requester.Take(kNow);
  Check(result && result->code == Code::invalid && result->snapshot.empty(),
        "nonfinal chunks cannot grow a snapshot past the total limit");
  Check(!SendSnapshot(1, std::string(kMaxSnapshotBytes + 1, 'x'), [](const Frame&) {
    Check(false, "oversized snapshot must send no bytes");
    return true;
  }), "sender rejects oversized snapshots before framing");
}

void CapabilityNegotiation() {
  using namespace crossdesk;
  auto info = MakeHostInformation("host", {}, false);
  info.i.supports_settings_sync = true;
  const auto current = info.to_json();
  FreeRemoteAction(info);
  for (const auto& [wire, expected] : std::array<std::pair<std::string, bool>, 3>{{
           {current, true},
           {R"({"type":3,"host_info":{"host_name":"legacy","display_num":0,"displays":[]}})", false},
           {R"({"type":3,"host_info":{"host_name":"host","display_num":0,"displays":[],"supports_settings_sync":1}})", false},
       }}) {
    RemoteAction decoded{};
    Check(decoded.from_json(wire) && decoded.i.supports_settings_sync == expected,
          "capability is enabled only by an explicit true advertisement");
    FreeRemoteAction(decoded);
  }
}
}  // namespace

int main() {
  // Deterministic boundary corpus across both peers, including UTF-8 and NUL.
  for (const auto size : {std::size_t{1}, kChunkBytes - 1, kChunkBytes,
                          kChunkBytes + 1, 2 * kChunkBytes, kMaxSnapshotBytes}) {
    std::string bytes(size, '\0');
    constexpr std::string_view pattern = "\xe8\xae\xbe\xe7\xbd\xae-x";
    for (std::size_t i = 1; i < bytes.size(); ++i) bytes[i] = pattern[i % pattern.size()];
    TransferInBothDirections(bytes);
  }
  RejectStaleReplies();
  RejectMalformedAndOversized();
  CapabilityNegotiation();
  if (!failures) std::cout << "settings_sync_wire_test: PASS\n";
  return failures ? 1 : 0;
}
