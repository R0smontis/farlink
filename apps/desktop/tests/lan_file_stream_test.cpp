// SPDX-License-Identifier: GPL-3.0-only
#include "features/file_transfer/lan_file_link.h"

#include <atomic>
#include <chrono>
#include <future>
#include <iostream>
#include <iterator>
#include <thread>

namespace {
using namespace crossdesk;
using namespace crossdesk::file_transfer;
using namespace std::chrono_literals;
using Json = nlohmann::json;
namespace fs = std::filesystem;

// Only the test fixture constructs a loopback route. Real callers must derive
// the endpoints from the active, encrypted LAN pair.
const LanRoute loopback{"127.0.0.1", "127.0.0.1"};
constexpr uint32_t kId = 73;
constexpr size_t kBytes = 2 * LanFileStream::kMinBytes + 123;

bool CheckNegotiation() {
  LanNegotiation state;
  if (!state.Pending() || state.Ready()) return false;
  // Host info first, temporary unencrypted pair, then the first SRTP tick.
  state.supported = true;
  if (!state.Pending() || state.Ready()) return false;
  state.UpdateRoute(loopback, false);
  if (!state.Pending() || state.Ready()) return false;
  state.UpdateRoute(loopback, true);
  if (state.Pending() || !state.Ready()) return false;
  // A switch to relay or loss of encryption disables the path immediately.
  state.UpdateRoute({}, true);
  if (state.Pending() || state.Ready()) return false;
  state.UpdateRoute(loopback, true);
  if (!state.Ready()) return false;
  state.UpdateRoute(loopback, false);
  if (state.Ready()) return false;
  // A fresh session must re-advertise even if it uses the same endpoints.
  state = {};
  state.UpdateRoute(loopback, true);
  if (!state.Pending() || state.Ready()) return false;
  state.supported = true;
  if (state.Pending() || !state.Ready()) return false;
  state.supported = false;
  state.UpdateRoute(loopback, false);
  if (state.Pending() || state.Ready()) return false;
  state.UpdateRoute(loopback, true);
  return !state.Pending() && !state.Ready();
}

bool CheckPolicy() {
  const auto v4 = LanRoute::FromEndpoints("192.168.2.3:1234", "192.168.2.4:2345");
  if (!v4 || v4.local != "192.168.2.3" || v4.remote != "192.168.2.4" ||
      !LanRoute::FromEndpoints("[fd00::10]:1234", "[fd00::11]:4321") ||
      !LanRoute::FromEndpoints("::ffff:10.0.0.1", "10.0.0.2")) return false;
  for (const auto* peer : {"", "0.0.0.0", "192.168.2.3", "8.8.8.8:80", "fd00::10", "127.0.0.1",
                           "host.test", "239.0.0.1", "172.32.0.1", "10.0.0.1:bad", "10.0.0.1:65536"})
    if (LanRoute::FromEndpoints(v4.local, peer)) return false;
  const Json offer{{"type", kLanFileType}, {"op", "offer"}, {"id", kId}, {"total", kBytes},
                   {"pin", std::string(64, 'a')}};
  auto old = LanOffer::Parse(offer);
  auto capable = offer;
  capable["adaptive_chunks"] = true;
  const auto paced = LanOffer::Parse(capable);
  if (!old || old->adaptive_chunks || !paced || !paced->adaptive_chunks) return false;
  capable["adaptive_chunks"] = "true";
  if (LanOffer::Parse(capable)->adaptive_chunks) return false;
  for (const Json& bad : Json::array({{{"id", 0u}}, {{"id", -1}}, {{"id", 1.5}},
                                     {{"id", uint64_t{1} << 32}}, {{"total", 1u}},
                                     {{"total", UINT64_MAX}}, {{"pin", std::string(64, 'z')}},
                                     {{"pin", 0}}, {{"op", "answer"}}})) {
    auto copy = offer;
    copy.update(bad);
    if (LanOffer::Parse(copy)) return false;
  }
  LanSend link;
  bool signalled = false;
  auto send = [&](const Json&) { signalled = true; return false; };
  link.Start({}, {kId, kBytes, 0, Status::Sending}, send);
  link.Start(loopback, {kId, 1023, 0, Status::Sending}, send);
  return !link.Active() && !signalled;
}

bool RejectWrongPin(bool wrong_client) {
  auto client = LanFileStream::Create(loopback);
  auto server = LanFileStream::Create(loopback);
  if (!client || !server || client->Fingerprint() == server->Fingerprint()) return false;
  const auto port = server->Listen();
  if (!port) return false;
  const auto client_pin = client->Fingerprint(), server_pin = server->Fingerprint();
  auto accepted = std::async(std::launch::async, [&] {
    return server->Accept(wrong_client ? server_pin : client_pin);
  });
  const bool connected = client->Connect(port, wrong_client ? server_pin : client_pin);
  return !accepted.get() && !connected;
}

enum class Scenario { Normal, Interrupted, SenderStopped, Cancel, Declined, Adaptive, Legacy };

bool RoundTrip(const fs::path& dir, Scenario scenario) {
  const std::string name = "payload.bin";
  const auto source = dir / name;
  const auto destination = dir / "nested";
  std::string content(kBytes, 'x');
  for (size_t i = 0; i < kBytes; ++i) content[i] = static_cast<char>(i + i / kFileChunkSize);
  {
    std::ofstream output(source, std::ios::binary);
    if (!output.write(content.data(), static_cast<std::streamsize>(content.size()))) return false;
  }
  LanSend link;
  auto stream = LanFileStream::Create(loopback);
  if (!stream) return false;
  std::atomic<unsigned> accepted{0}, holds{0}, completed{0};
  unsigned fallback = 0;
  uint64_t boundary = UINT64_MAX;
  Session* sender = nullptr;
  Session receiver([&](const char*, const char* data, size_t len) {
    sender->Ack(data, len);
    return 0;
  }, {}, {}, [&](const ReceiveState& progress) {
    if (progress.status == ReceiveStatus::Completed) ++completed;
  });
  receiver.SetDirectory(dir);
  if (!receiver.ReserveDirectory(kId, destination)) return false;
  Session tx([&](const char*, const char* bytes, size_t size) {
    if (link.Write(bytes, size)) return 0;
    FileChunkView chunk;
    if (!DecodeFileChunk(bytes, size, &chunk)) return -1;
    // Resuming while paused can send a keepalive before the next byte.
    if (chunk.header.flags != kFileHoldFlag && !fallback++) boundary = chunk.header.offset;
    return receiver.Receive(bytes, size) ? 0 : -1;
  }, {});
  sender = &tx;
  const bool adaptive = scenario == Scenario::Adaptive;
  const bool legacy = scenario == Scenario::Legacy;
  std::atomic<uint64_t> received_boundary{0};
  if (adaptive || legacy) {
    auto pacer = std::make_shared<FilePacer>();
    pacer->Observe({1, true, 4, 10000000, 0, 0, 0, 0});
    tx.SetPacer(pacer);
  }
  if (!tx.Start(source, name, Session::Clock::now(), kId)) return false;
  std::future<void> reader;
  link.Start(loopback, tx.Snapshot(), [&](const Json& request) {
    auto offer = LanOffer::Parse(Json::parse(request.dump()));
    if (!offer || !offer->adaptive_chunks) return false;
    if (legacy) offer->adaptive_chunks = false;
    if (scenario == Scenario::Declined) {
      auto reply = request;
      reply["op"] = "answer";
      reply["port"] = 0u;
      link.Reply(reply);
      return true;
    }
    reader = std::async(std::launch::async, [&, offer] {
      offer->Receive(*stream, [&](const Json& reply) {
        auto wire = Json::parse(reply.dump());
        if (legacy) wire.erase("adaptive_chunks");
        link.Reply(wire);
        return true;
      }, [&](const char* data, size_t size) {
        FileChunkView chunk;
        if (!DecodeFileChunk(data, size, &chunk) || !receiver.Receive(data, size)) return false;
        if (chunk.header.flags == kFileHoldFlag) ++holds;
        else {
          received_boundary = chunk.header.offset + chunk.header.chunk_size;
          if (++accepted == 5 && (adaptive || scenario == Scenario::Interrupted)) stream->Stop();
        }
        return true;
      });
    });
    return true;
  });
  const bool direct = scenario != Scenario::Declined;
  bool ok = link.Active() == direct;
  std::vector<char> packet;
  const auto deadline = Session::Clock::now() + 6s;
  if (direct && ok) {
    ok = link.Pump(tx, packet, false) && link.Pump(tx, packet, true);
    while (ok && !holds && Session::Clock::now() < deadline) std::this_thread::sleep_for(1ms);
    ok = ok && holds == 1 && accepted == 1;
    if (adaptive) {
      ok = ok && received_boundary > 0 && received_boundary < kFileChunkSize &&
           !tx.ResumeAt(kId, received_boundary - 1);
    }
    if (legacy) ok = ok && received_boundary == kFileChunkSize;
  }
  if (scenario == Scenario::Cancel) {
    link.Stop();
    ok = ok && tx.CancelSend();
  }
  if (scenario == Scenario::SenderStopped) {
    // A route change can interrupt a paused file without any write in flight.
    link.Stop();
    while (ok && link.Active() && Session::Clock::now() < deadline) {
      link.Pump(tx, packet, true);
      std::this_thread::sleep_for(1ms);
    }
    ok = ok && !link.Active() && tx.Sending() && accepted == 1;
  }
  while (ok && tx.Sending() && Session::Clock::now() < deadline)
    if (!link.Pump(tx, packet, false)) std::this_thread::sleep_for(1ms);
  stream->Stop();
  if (reader.valid()) reader.get();
  if (scenario == Scenario::Cancel)
    return ok && !completed && tx.Snapshot().status == Status::Cancelled &&
           fallback == 1 && fs::is_empty(destination);
  if (!ok || tx.Snapshot().status != Status::Completed || completed != 1) return false;
  if ((scenario == Scenario::Normal || legacy) && (fallback || !link.Active())) return false;
  if (adaptive && (link.Active() || !fallback || boundary != received_boundary ||
                   boundary % kFileChunkSize == 0)) return false;
  if (scenario == Scenario::Declined && (boundary != 0 || accepted)) return false;
  // The last ACK covers one chunk, but the peer has actually written five.
  if (scenario == Scenario::Interrupted && (boundary != 5 * kFileChunkSize || link.Active())) return false;
  if (scenario == Scenario::SenderStopped && boundary != kFileChunkSize) return false;
  std::ifstream input(destination / name, std::ios::binary);
  return input && std::string(std::istreambuf_iterator<char>(input), {}) == content;
}
}  // namespace

int main() {
  if (!CheckNegotiation() || !CheckPolicy() || !RejectWrongPin(true) || !RejectWrongPin(false)) {
    std::cerr << "LAN route, offer or mutual pin checks failed" << std::endl;
    return 1;
  }
  for (auto mode : {Scenario::Normal, Scenario::Interrupted, Scenario::SenderStopped,
                    Scenario::Cancel, Scenario::Declined, Scenario::Adaptive, Scenario::Legacy}) {
    const auto dir = fs::temp_directory_path() /
        ("farlink-file-test-" + std::to_string(Session::Clock::now().time_since_epoch().count()));
    if (!fs::create_directory(dir)) return 2;
    const bool ok = RoundTrip(dir, mode);
    fs::remove_all(dir);
    if (!ok) {
      std::cerr << "LAN transfer scenario failed: " << static_cast<int>(mode) << std::endl;
      return 3;
    }
  }
  std::cout << "LAN file authentication, pause, adaptive and legacy chunks, exact resume, cancellation and fallback passed" << std::endl;
}
