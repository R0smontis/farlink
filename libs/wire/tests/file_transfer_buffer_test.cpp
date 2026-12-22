// SPDX-License-Identifier: GPL-3.0-only
#include <file_transfer_core.h>
#include <file_browser.h>

#include <future>
#include <thread>

#include <iostream>
#include <iterator>

using namespace crossdesk;
namespace fs = std::filesystem;

static bool RoundTrip(const fs::path& dir, size_t bytes) {
  using file_transfer::Session;
  const auto name = std::to_string(bytes) + ".dat";
  const auto source = dir / name;
  std::string content(bytes, 'x');
  for (size_t i = 0; i < bytes; ++i) content[i] = static_cast<char>(i * 7 + i / kFileChunkSize);
  {
    std::ofstream out(source, std::ios::binary);
    if (!out.write(content.data(), content.size())) return false;
  }
  Session* tx = nullptr;
  Session receiver([&](const char*, const char* data, size_t size) {
    tx->Ack(data, size);  // Completion may destroy the outgoing file inside Send.
    return 0;
  }, {});
  receiver.SetDirectory(dir / "received");
  size_t packets = 0;
  Session sender([&](const char*, const char* data, size_t size) {
    ++packets;
    return receiver.Receive(data, size) ? 0 : -1;
  }, {});
  tx = &sender;
  if (!sender.Start(source, name)) return false;
  std::vector<char> scratch;
  while (sender.Sending()) {
    if (!sender.PumpWithBuffer(scratch)) return false;
  }
  if (sender.PumpWithBuffer(scratch) ||
      sender.Snapshot().status != file_transfer::Status::Completed ||
      packets != (bytes ? (bytes + kFileChunkSize - 1) / kFileChunkSize : 1)) return false;
  std::ifstream input(dir / "received" / name, std::ios::binary);
  return input && std::string(std::istreambuf_iterator<char>(input), {}) == content;
}

static bool BrowserPauseRoundTrip() {
  // Cross the actual browser JSON request/reply path in both directions.
  FileBrowser* controller = nullptr;
  std::atomic<bool> held = false, cancelled = false;
  FileBrowser host([&](const std::string& peer, const FileBrowser::Json& message) {
    controller->Handle(peer, FileBrowser::Json::parse(message.dump()));
    return true;
  }, {}, {}, [&](const std::string& peer, uint32_t id) {
    if (peer != "authorized" || id != 52) return false;
    cancelled = true;
    return true;
  }, {}, [&](const std::string& peer, uint32_t id, bool paused) {
    if (peer != "authorized" || id != 52) return false;
    held = paused;
    return true;
  });
  FileBrowser viewer([&](const std::string& peer, const FileBrowser::Json& message) {
    host.Handle(peer, FileBrowser::Json::parse(message.dump()));
    return true;
  }, {}, {});
  controller = &viewer;
  bool ok = true;
  for (bool pause : {true, false}) {
    auto result = std::make_shared<std::promise<void>>();
    viewer.PauseTransfer("authorized", 52, pause, [result] { result->set_value(); });
    if (result->get_future().wait_for(std::chrono::seconds(3)) != std::future_status::ready ||
        held != pause) { ok = false; break; }
  }
  // Wire IDs are private to the sender. Correlate both success and a
  // rejection with the receiver's notification ID, even during a pause.
  for (const auto wire_id : {52u, 53u}) {
    viewer.CancelTransfer("authorized", wire_id, 100 + wire_id);
    bool replied = false;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (!replied && std::chrono::steady_clock::now() < deadline) {
      for (const auto& event : viewer.TakeEvents("authorized")) {
        if (event.result.value("cancel_id", 0u) != wire_id + 100) continue;
        replied = true;
        ok = ok && event.result.value("ok", false) == (wire_id == 52) && cancelled;
      }
      if (!replied) std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    ok = ok && replied;
  }
  viewer.Stop();
  host.Stop();
  return ok;
}

static bool PauseTransfer(const fs::path& dir, bool cancel) {
  using file_transfer::Session;
  auto now = Session::Clock::now();
  const std::string name = cancel ? "cancel.bin" : "pause.bin";
  const std::string content(3 * kFileChunkSize, 'z');
  { std::ofstream(dir / name, std::ios::binary) << content; }
  Session* tx = nullptr;
  Session receiver([&](const char*, const char* data, size_t size) {
    tx->Ack(data, size, now);
    return 0;
  }, {});
  receiver.SetDirectory(dir / "received");
  size_t bytes = 0;
  Session sender([&](const char*, const char* data, size_t size) {
    FileChunkView chunk;
    if (!DecodeFileChunk(data, size, &chunk)) return -1;
    bytes += chunk.payload_size;
    receiver.Receive(data, size, now);
    return 0;
  }, {});
  tx = &sender;
  std::vector<char> buffer;
  if (!sender.Start(dir / name, name, now) || !sender.PumpWithBuffer(buffer, now)) return false;
  for (int seconds = 1; seconds <= 75; ++seconds) {
    now += std::chrono::seconds(1);
    sender.PumpWithBuffer(buffer, now, true);
    receiver.Pump(now);
    if (!sender.Sending() || bytes != kFileChunkSize) return false;
  }
  if (cancel)
    return sender.CancelSend() && sender.Snapshot().status == file_transfer::Status::Cancelled &&
           !fs::exists(dir / "received" / name);
  while (sender.Sending()) if (!sender.PumpWithBuffer(buffer, now)) return false;
  std::ifstream input(dir / "received" / name, std::ios::binary);
  return sender.Snapshot().status == file_transfer::Status::Completed && bytes == content.size() &&
         input && std::string(std::istreambuf_iterator<char>(input), {}) == content;
}

static bool AwaitFinalAck(const fs::path& dir) {
  using file_transfer::Session;
  const auto path = dir / "deferred.dat";
  { std::ofstream(path, std::ios::binary) << "abc"; }
  size_t sent = 0;
  Session sender([&](const char*, const char*, size_t) {
    ++sent;
    return 0;
  }, {});
  std::vector<char> scratch;
  if (!sender.Start(path, "deferred.dat") || !sender.PumpWithBuffer(scratch)) return false;
  // Stale bytes in the worker's packet must never trigger a re-send while
  // the last packet is awaiting its asynchronous completion receipt.
  if (sender.PumpWithBuffer(scratch) || sent != 1 || !sender.Sending()) return false;
  const auto ack = EncodeFileTransferAck({kFileAckMagic, sender.Snapshot().id, 3, 3, 1});
  sender.Ack(ack.data(), ack.size());
  return sender.Snapshot().status == file_transfer::Status::Completed;
}

int main() {
  const auto dir = fs::temp_directory_path() /
      ("farlink-file-test-" + std::to_string(file_transfer::Session::Clock::now().time_since_epoch().count()));
  if (!fs::create_directory(dir)) return 1;
  const auto duplex = [&](const char* endpoint, size_t size) {
    const auto path = dir / endpoint;
    return fs::create_directory(path) && RoundTrip(path, size);
  };
  auto upload = std::async(std::launch::async, duplex, "upload", 32 * 1024 * 1024 + 1);
  auto download = std::async(std::launch::async, duplex, "download", 8 * 1024 * 1024 - 1);
  const bool sent = upload.get();
  const bool received = download.get();
  const bool ok = sent && received && RoundTrip(dir, 0) && RoundTrip(dir, kFileChunkSize) &&
      RoundTrip(dir, 17 * kFileChunkSize + 33) && AwaitFinalAck(dir) &&
      PauseTransfer(dir, false) && PauseTransfer(dir, true) && BrowserPauseRoundTrip();
  fs::remove_all(dir);
  if (!ok) std::cerr << "File packet reuse or inline ACK regression\n";
  return ok ? 0 : 1;
}
