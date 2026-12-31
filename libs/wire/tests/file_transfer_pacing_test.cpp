// SPDX-License-Identifier: GPL-3.0-only
#include <file_transfer_core.h>
#include <clipboard_image_flow.h>

#include <array>
#include <cmath>
#include <deque>
#include <vector>
#include <iostream>

namespace {
using namespace crossdesk;
using namespace std::chrono_literals;
using Pacer = file_transfer::FilePacer;
using Session = file_transfer::Session;

bool Controls() {
  Pacer p;
  const auto t = Pacer::Time{};
  Pacer::Network sample{1, false, 20, 0, 0, 0, 0, -1};
  p.Observe(sample, t);
  for (int i = 0; i < 16; ++i) {
    if (p.Acquire(1, kFileChunkSize, 0, false, t) != kFileChunkSize) return false;
  }
  sample.video_down_bps = 4000000;
  p.Observe(sample, t + 1s);
  const auto bytes = p.Acquire(1, kFileChunkSize, 0, false, t + 1s);
  if (!bytes || bytes >= kFileChunkSize || p.Acquire(2, kFileChunkSize, 0, false, t + 1s)) return false;
  const auto initial = p.Rate();
  sample.media_drops++;
  p.Observe(sample, t + 2s);
  if (p.Rate() >= initial) return false;
  // Cancelling a pending task releases its place. An idle connection does
  // not accumulate unlimited burst credit.
  p.Finished(2);
  if (!p.Acquire(1, kFileChunkSize, 0, false, t + 2100ms)) return false;
  sample.route = 2;
  sample.lan = true;
  sample.rtt_ms = 1;
  p.Observe(sample, t + 4s);
  if (p.Acquire(1, kFileChunkSize, 0, true, t + 4s) != kFileChunkSize ||
      p.Rate() <= initial || p.Acquire(3, kFileChunkSize, 16 * 1024 * 1024, false, t + 4s)) return false;
  p.Reset();
  return p.Rate() == 0;
}

// A legacy PNG uses the same budget but only has transport ACKs. Recovery must
// work before the first application ACK, without exploding at 100 Hz stats.
bool BitmapRecovery() {
  Pacer p;
  const auto t = Pacer::Time{};
  Pacer::Network report{1, false, 22, 5000000, 0, 0, 0, 0};
  p.Observe(report, t);
  if (!p.Acquire(1, 16384, 0, true, t) || p.Acquire(1, 16384, 0, true, t)) return false;
  const double initial = p.Rate();
  ++report.media_drops;
  p.Observe(report, t + 10ms);
  const double reduced = p.Rate();
  if (reduced >= initial) return false;
  for (int i = 2; i <= 311; ++i) {
    const auto now = t + i * 10ms;
    p.Acquire(1, 16384, 0, true, now);
    p.Observe(report, now);
    if (i <= 100 && p.Rate() != reduced) return false;
  }
  return p.Rate() > initial && p.Rate() < 2 * reduced;
}

bool ImageReceipts() {
  using namespace clipboard_image;
  auto p = std::make_shared<Pacer>();
  const auto t = Pacer::Time{};
  p->Observe({1, false, 35, 5000000, 0, 0, 0, 0}, t);
  ImageFlow flow(p, 3, 8193, 41, true);
  std::string frame, png(8193, 'x');
  if (flow.Next(png, frame, t) != ImageFlow::Step::Ready) return false;
  auto receipt = Frame(kProgress, 3, 8193, 1, 3, {}, 4096);
  if (flow.Acknowledge(receipt, 42, t + 1ms) ||
      flow.Acknowledge(Frame(kProgress, 3, 8193, 2, 3, {}, 4096), 41, t + 1ms) ||
      flow.Acknowledge(Frame(kProgress, 4, 8193, 1, 3, {}, 4096), 41, t + 1ms) ||
      flow.Acknowledge(receipt + "x", 41, t + 1ms) ||
      !flow.Acknowledge(receipt, 41, t + 25ms) ||
      flow.Acknowledge(receipt, 41, t + 26ms)) return false;
  if (flow.Next(png, frame, t + 100ms) != ImageFlow::Step::Ready) return false;
  return flow.Next(png, frame, t + 9s) == ImageFlow::Step::Finished;
}

// A deterministic FIFO link. File headroom drops from 12 to 2 Mbps, then
// grows to 21 Mbps while the video itself grows from 6 to 9 Mbps. Repeat
// with competing workers at different polling intervals and fixed TLS frames.
bool VariableCapacity(unsigned count, bool tls, bool adaptive = false, bool weak_wifi = false, bool with_image = false) {
  struct Receipt { int due, stamp; unsigned task; uint32_t bytes; };
  struct Flow {
    uint32_t pending = 0, in_flight = 0;
    uint64_t delivered = 0;
    int last_feedback = 0;
    bool responsive = false;
    std::optional<Pacer::Time> sent;
  };
  auto shared = std::make_shared<Pacer>();
  Pacer& p = *shared;
  std::array<Flow, 3> flows{};
  using namespace clipboard_image;
  std::unique_ptr<ImageFlow> image;
  std::string png;
  Assembler receiver;
  std::deque<std::pair<int, std::string>> feedback;
  int image_done = -1, last_due = 0;
  constexpr int start = 9800;
  if (with_image) {
    png.assign(2 * 1024 * 1024, 'x');
    png.replace(0, 8, "\x89PNG\r\n\x1a\n", 8);
    image = std::make_unique<ImageFlow>(shared, 7, static_cast<uint32_t>(png.size()), 8, true);
  }
  std::deque<Receipt> receipts;
  const int rtt = tls ? 2 : 24, scale = tls && !weak_wifi ? 10 : 1;
  double queued = 0, max_delay = 0;
  uint64_t busy = 0, recovered = 0;
  for (int tick = 0; tick < 30000; ++tick) {
    const auto now = Pacer::Time{} + tick * 1ms;
    const int capacity = scale * (tick < 10000 ? 18 : tick < 19000 ? 8 : 30);
    const int video = scale * (tick < 19000 ? 6 : 9);
    queued = (std::max)(0., queued - (capacity - video) * 125);
    const double delay = queued / (capacity * 125.);
    max_delay = (std::max)(max_delay, delay);
    if (tick % 1000 == 0)
      p.Observe({1, tls, rtt + delay, uint32_t(video * 1000000), 0, 0, 0, 0}, now);
    while (!receipts.empty() && receipts.front().due <= tick) {
      const Receipt receipt = receipts.front();
      receipts.pop_front();
      auto& flow = flows[receipt.task];
      if (flow.delivered && receipt.bytes < 512 * 1024) flow.responsive = true;
      flow.in_flight -= receipt.bytes;
      flow.delivered += receipt.bytes;
      p.Delivered(receipt.bytes, Pacer::Time{} + receipt.stamp * 1ms, now);
      if (tick >= 14000 && tick < 19000) busy += receipt.bytes;
      if (tick >= 23000) recovered += receipt.bytes;
    }
    // Start a screenshot just before capacity collapses. It shares the
    // running files' uplink. The receiver batches only contiguous coverage.
    while (!feedback.empty() && feedback.front().first <= tick) {
      if (image && !image->Acknowledge(feedback.front().second, 8, now)) return false;
      feedback.pop_front();
    }
    if (image && tick >= start) {
      for (int n = 0; n < 24; ++n) {
        std::string packet;
        if (image->Next(png, packet, now) != ImageFlow::Step::Ready) break;
        queued += packet.size() - kHeaderBytes;
        last_due = (std::max)(last_due, tick + rtt + int(std::ceil(queued / (capacity * 125.))));
        std::string receipt;
        auto result = receiver.Receive(packet, Pacer::Time{} + 1ms * last_due, &receipt);
        if (!receipt.empty()) feedback.emplace_back(last_due, std::move(receipt));
        if (result.transfer_id) {
          if (result.png != png || result.transfer_id != 7) return false;
          image_done = last_due - start;
          image.reset();
          break;
        }
      }
    }
    for (unsigned i = 0; i < count; ++i) {
      if (i == 1 && tick % 5) continue;
      auto& flow = flows[i];
      for (int batch = 0; batch < 16; ++batch) {
        const auto n = p.Acquire(i + 1, kFileChunkSize, flow.in_flight, tls && !adaptive, now,
                                 flow.responsive, flow.sent);
        if (!n) break;
        if (tls && !adaptive && n != kFileChunkSize) return false;
        const bool first = !flow.sent;
        flow.sent = now;
        flow.pending += n;
        flow.in_flight += n;
        queued += n;
        if (first || flow.pending >= 512 * 1024 || tick - flow.last_feedback >= 20) {
          const int transit = int(std::ceil(queued / (capacity * 125.)));
          receipts.push_back({tick + rtt + transit, tick, i, flow.pending});
          flow.pending = 0;
          flow.last_feedback = tick;
        }
      }
    }
  }
  for (unsigned i = 1; i < count; ++i)
    if (flows[i].delivered < flows[0].delivered / 2) return false;
  const double low = busy / (5. * 125000 * scale), high = recovered / (7. * 125000 * scale);
  std::cout << "file pacing tasks=" << count << " TLS=" << tls << " adaptive=" << adaptive
            << " weak_wifi=" << weak_wifi << " screenshot_ms=" << image_done
            << " low=" << low * scale
            << " Mbps recovered=" << high * scale << " Mbps peak_queue_ms=" << max_delay << '\n';
  if (with_image) {
    return !image && image_done > 0 && image_done < (scale == 10 ? 500 : 16000) &&
           low > .25 && high > 16 && high < 22 && max_delay < 175;
  }
  return low > 1.2 && low < 2.2 && high > 16 && high < 22 && max_delay < (adaptive ? 130 : 190);
}

// TLS payload and RTC receipts take different paths through the OS. Bursty
// receipt delivery is common even when a wired LAN has ample capacity.
// A delayed batch must not set off a cascade of exponential rate cuts.
bool GigabitWithBatchedFeedback(bool random_stalls) {
  struct Receipt { int due, stamp; uint32_t bytes; };
  std::deque<Receipt> receipts;
  Pacer p;
  constexpr int capacity = 1000, video = 18;
  constexpr std::array<int, 9> samples{4, 10, 51, 93, 4, 3, 3, 4, 5};
  double backlog = 0, peak_ms = 0;
  std::optional<Pacer::Time> last;
  uint64_t received = 0, flight = 0, steady = 0, in_second = 0, slowest = UINT64_MAX;
  uint32_t pending = 0, seed = 1773;
  int last_ack = -100, last_due = 0;
  bool responsive = false;
  for (int ms = 0; ms < 20000; ++ms) {
    const auto now = Pacer::Time{} + ms * 1ms;
    backlog = (std::max)(0., backlog - (capacity - video) * 125.);
    const double queued_ms = backlog / (capacity * 125.);
    peak_ms = (std::max)(peak_ms, queued_ms);
    if (ms % 1000 == 0)
      p.Observe({1, true, samples[(ms / 1000) % samples.size()] + queued_ms,
                 video * 1000000, 0, 0, 0, 0}, now);
    while (!receipts.empty() && receipts.front().due <= ms) {
      const auto ack = receipts.front();
      receipts.pop_front();
      if (received && ack.bytes < 512 * 1024) responsive = true;
      received += ack.bytes;
      flight -= ack.bytes;
      if (ms >= 4000) {
        steady += ack.bytes;
        in_second += ack.bytes;
      }
      p.Delivered(ack.bytes, Pacer::Time{} + ack.stamp * 1ms, now);
    }
    if (ms > 4000 && ms % 1000 == 999) {
      slowest = (std::min)(slowest, in_second);
      in_second = 0;
    }
    for (int i = 0; i < 32; ++i) {
      const uint32_t bytes = p.Acquire(1, kFileChunkSize, flight, false, now, responsive, last);
      if (!bytes) break;
      last = now;
      flight += bytes;
      pending += bytes;
      backlog += bytes;
      if (pending < 512 * 1024 && ms - last_ack < 20) continue;
      seed = seed * 1664525u + 1013904223u;
      const int jitter = int((seed >> 8) % 8);
      const int stall = random_stalls ? ((seed >> 16) % 8 ? 0 : int(seed % 95)) :
                                       (ms % 1100 < 100 ? 55 : 0);
      const int due = ms + 3 + jitter + stall + int(std::ceil(backlog / (capacity * 125.)));
      last_due = (std::max)(last_due, due);
      receipts.push_back({last_due, ms, pending});
      last_ack = ms;
      pending = 0;
    }
  }
  const double speed = steady / 16e6;
  std::cout << "Gigabit delayed receipts random=" << random_stalls << " MB/s=" << speed
            << " slowest=" << slowest / 1e6 << " peak_queue_ms=" << peak_ms << '\n';
  return speed > 35 && slowest > 8 * 1000000 && peak_ms < 50;
}

// Share an actual FIFO between 125 Hz video bursts and three file producers.
// A frame keeps its enqueue time even across a link-rate change. Timestamp
// feedback when the last byte leaves the FIFO, not when a chunk is enqueued.
bool TightLink(bool lan, unsigned jitter_ms, int rtt_ms, double spare_mbps) {
  struct Packet { int sent, id, left, total; };
  struct Receipt { int due, sent, id; uint32_t bytes; };
  struct Flow {
    int last_send = -1, last_ack = -1;
    uint32_t flight = 0, pending = 0;
    bool responsive = false;
  };
  Pacer pacer;
  std::array<Flow, 3> flows{};
  std::deque<Packet> fifo;
  std::deque<Receipt> receipts;
  std::vector<int> video_wait;
  uint32_t seed = 1773;
  const auto noise = [&]() -> int {
    seed = 1664525u * seed + 1013904223u;
    return int((seed >> 8) % (jitter_ms + 1));
  };
  int video_bytes = 0, backlog = 0, last_due = 0;
  uint64_t busy = 0, recovered = 0;
  for (int ms = 0; ms < 48000; ++ms) {
    const bool slow = ms >= 10000 && ms < 28000;
    const int video = ms < 28000 ? 6 : 9;
    const double link = ms < 10000 ? 18. : slow ? video + spare_mbps : 30.;
    const auto now = Pacer::Time{} + ms * 1ms;
    int drain = static_cast<int>(std::lround(link * 125));
    while (!fifo.empty() && drain) {
      auto& packet = fifo.front();
      const int consumed = (std::min)(packet.left, drain);
      packet.left -= consumed;
      drain -= consumed;
      backlog -= consumed;
      if (packet.left) break;
      if (packet.id < 0) {
        if (slow) video_wait.push_back(ms - packet.sent - int(packet.total / (125. * link)));
      } else {
        auto& flow = flows[packet.id];
        flow.pending += packet.total;
        if (flow.last_ack < 0 || flow.pending >= 512 * 1024 || ms - flow.last_ack >= 20) {
          last_due = (std::max)(last_due, ms + rtt_ms + noise());
          receipts.push_back({last_due, packet.sent, packet.id, flow.pending});
          flow.last_ack = ms;
          flow.pending = 0;
        }
        if (slow && ms >= 16000) busy += packet.total;
        if (ms >= 36000) recovered += packet.total;
      }
      fifo.pop_front();
    }
    if (ms % 1000 == 0) {
      const double rtt = rtt_ms + backlog / (125. * link) + noise();
      pacer.Observe({1, lan, rtt, uint32_t(video * 1000000), 0, 0, 0, 0}, now);
    }
    while (!receipts.empty() && receipts.front().due <= ms) {
      const auto ack = receipts.front();
      receipts.pop_front();
      pacer.Delivered(ack.bytes, Pacer::Time{} + ack.sent * 1ms, now);
      flows[ack.id].flight -= ack.bytes;
      flows[ack.id].responsive = true;
    }
    video_bytes += video * 125;
    if (ms && ms % 8 == 0) {
      fifo.push_back({ms, -1, video_bytes, video_bytes});
      backlog += video_bytes;
      video_bytes = 0;
    }
    for (int i = 0; i < 3; ++i) {
      if (i == 1 && ms % 5) continue;
      auto& flow = flows[i];
      for (int batch = 0; batch < 16; ++batch) {
        const auto n = pacer.Acquire(i + 1, kFileChunkSize, flow.flight, false, now,
                                     flow.responsive, Pacer::Time{} + flow.last_send * 1ms);
        if (!n) break;
        flow.last_send = ms;
        flow.flight += n;
        backlog += static_cast<int>(n);
        fifo.push_back({ms, i, int(n), int(n)});
      }
    }
  }
  if (video_wait.size() < 2100) return false;
  std::sort(video_wait.begin(), video_wait.end());
  const int p95 = video_wait[95 * video_wait.size() / 100];
  const double low = busy / 1500000., high = recovered / 1500000.;
  std::cout << "shared FIFO lan=" << lan << " rtt=" << rtt_ms << " jitter=" << jitter_ms
            << " spare=" << spare_mbps << " low=" << low << " Mbps recovered=" << high
            << " Mbps video_p95_ms=" << p95 << " peak_ms=" << video_wait.back() << '\n';
  return low > spare_mbps * .65 && low < spare_mbps * 1.20 && high > 16 && high < 22 &&
         p95 < (spare_mbps < 1 ? (rtt_ms >= 70 ? 380 : 210) : 100);
}

bool BatchedReceiver(const std::filesystem::path& root, bool legacy) {
  const auto path = root / "source.bin";
  const std::string bytes(2 * 1024 * 1024 + 37, 'X');
  std::ofstream(path, std::ios::binary).write(bytes.data(), bytes.size());
  auto p = std::make_shared<Pacer>();
  auto now = Pacer::Time{};
  uint64_t offset = 0, acked = 0;
  Session* tx = nullptr;
  Session sender([&](const char*, const char* data, size_t len) {
    FileChunkView chunk;
    if (!DecodeFileChunk(data, len, &chunk) || chunk.header.offset != offset ||
        !chunk.payload_size || chunk.payload_size > kFileChunkSize ||
        bytes.compare(offset, chunk.payload_size, chunk.payload, chunk.payload_size)) return -1;
    offset += chunk.payload_size;
    const bool final = offset == bytes.size();
    if (!acked || final || offset >= acked + (legacy ? 512 * 1024 : 16384)) {
      acked = offset;
      const auto packet = EncodeFileTransferAck(
          {kFileAckMagic, chunk.header.file_id, offset, bytes.size(), final ? 1u : 0u});
      tx->Ack(packet.data(), packet.size(), now);
    }
    return 0;
  }, {});
  tx = &sender;
  sender.SetPacer(p);
  if (!sender.Start(path, "payload.bin", now)) return false;
  for (unsigned i = 0; i < 30000 && sender.Sending(); ++i, now += 1ms) {
    if (i % 1000 == 0) p->Observe({1, false, 25, 5000000, 0, 0, 0, 0}, now);
    sender.Pump(now);
  }
  return sender.Snapshot().status == file_transfer::Status::Completed && acked == bytes.size();
}
}  // namespace

bool TestFileTransferPacing(const std::filesystem::path& dir) {
  return Controls() && BitmapRecovery() && GigabitWithBatchedFeedback(false) &&
         GigabitWithBatchedFeedback(true) && TightLink(false, 0, 24, .25) &&
         TightLink(false, 0, 70, .25) && TightLink(true, 14, 2, 2) &&
         TightLink(false, 25, 24, 2) && VariableCapacity(1, false) && VariableCapacity(3, false) &&
         VariableCapacity(1, true) && VariableCapacity(1, true, true) &&
         VariableCapacity(3, true, true, true) && ImageReceipts() &&
         VariableCapacity(3, true, true, false, true) && VariableCapacity(3, false, false, false, true) &&
         VariableCapacity(3, true, true, true, true) && BatchedReceiver(dir, true) && BatchedReceiver(dir, false);
}
