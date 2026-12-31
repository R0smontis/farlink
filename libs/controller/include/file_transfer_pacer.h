// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <deque>
#include <mutex>
#include <optional>
#include <utility>
#include <stream_names.h>

namespace crossdesk::file_transfer {

// One budget for all bulk senders on one peer connection. The media and input
// paths never wait for tokens. Rates are payload bytes/s, times are monotonic.
class FilePacer {
 public:
  using Clock = std::chrono::steady_clock;
  using Time = Clock::time_point;
  struct Network {
    uint64_t route;
    bool lan;
    double rtt_ms;
    uint32_t video_up_bps, video_down_bps;
    double loss;
    uint64_t media_drops;
    int playout_ms;
    bool video_session = false;
  };

  void Observe(const Network& sample, Time now = Clock::now()) {
    std::lock_guard lock(mutex_);
    if (!route_ || *route_ != sample.route || lan_ != sample.lan) {
      ResetLocked();
      path_start_ = now;
      route_ = sample.route;
      lan_ = sample.lan;
      rate_ = StartRate();
      drops_ = sample.media_drops;
    }
    if (sample.video_session || sample.video_up_bps || sample.video_down_bps) {
      media_ = now;
    }
    const bool valid = sample.rtt_ms >= 0 && std::isfinite(sample.rtt_ms);
    if (valid) {
      // Slowly age the low water mark so a real RTT change isn't permanent congestion.
      base_ms_ = (std::min)(sample.rtt_ms, base_ms_ + (lan_ ? .15 : 1.0));
    }
    const bool dropped = sample.media_drops > drops_;
    const int jitter = sample.playout_ms >= 0 && playout_ms_ >= 0
        ? sample.playout_ms - playout_ms_ : 0;
    playout_ms_ = sample.playout_ms;
    drops_ = sample.media_drops;
    const double video = sample.video_up_bps / 8.;
    const double growth = video - video_up_;
    video_up_ = video;
    if (!Active(now) || !last_send_ || now - *last_send_ > std::chrono::seconds(2)) return;
    const double delta = valid ? sample.rtt_ms - base_ms_ : 0.;
    network_queue_ = delta;
    // Loss on the opposite direction alone is a weak signal. Use growth of
    // the jitter buffer, rising RTT or sustained video pressure to confirm it.
    const double budget = BudgetMs();
    const bool loss = sample.loss > .015 && (delta > budget || jitter >= 6);
    // On a LAN the periodic RTC sample can include a scheduler pause on
    // either end. Confirm it with media damage or persistent file queuing.
    if (lan_) {
      if (dropped || loss || jitter > 18) Reduce(now, dropped ? .72 : .85, 0);
    } else if (delta > (std::max)(5 * budget, 32.)) {
      Reduce(now, .30, 0);
    } else if (dropped || delta > (std::max)(2 * budget, 25.) || loss || jitter > 18) {
      Reduce(now, dropped || delta > 4 * budget ? .64 : .83, 0);
    }
    // Legacy file receivers take seconds to acknowledge a batch and
    // legacy images have no application ACK. Use healthy media to
    // recover in both cases. Bound the probe frequency independently
    // of the stats callback cadence. Do not double-count frequent ACKs.
    if (valid && delta <= budget && !loss && !dropped && jitter <= 4 &&
        growth <= 64000 && (!cooldown_ || now >= *cooldown_) && last_probe_ &&
        now - *last_probe_ >= std::chrono::seconds(1)) {
      const double probe = !interval_ ? 1.25 : (rate_ < StartRate() / 8 ? 1.80 : 1.35);
      rate_ = (std::min)(kMax, rate_ * probe);
      last_probe_ = now;
    }
    // Reserve a new uplink video burst, without subtracting downstream
    // video again or driving an old capacity estimate all the way to zero.
    if (growth > 64000 && ceiling_ > 0 && (!lan_ || congested_intervals_)) {
      rate_ = (std::max)(rate_ * .80, (std::max)(kFloor, (std::min)(rate_, ceiling_ - video * 1.06)));
    }
  }

  // Only called for file payload, never for hold, cancel or ACK. TLS framing
  // on legacy peers requires whole 64 KiB chunks. New peers also pace TLS.
  uint32_t Acquire(uint64_t id, uint32_t wanted, uint64_t flight, bool fixed, Time now,
                   bool short_acks = false, std::optional<Time> last_packet = {}, bool interactive = false) {
    std::lock_guard lock(mutex_);
    if (flight >= 16 * 1024 * 1024) return 0;
    if (!first_) first_ = now;
    if (!Active(now)) {
      limited_ = false;
      return wanted;
    }
    const bool idle = !last_request_ || now - *last_request_ > std::chrono::seconds(3);
    last_request_ = now;
    if (!limited_ || idle) {
      limited_ = true;
      rate_ = StartRate();
      tokens_ = fixed ? wanted : (std::max)(2048., rate_ * .006);
      last_fill_ = last_probe_ = now;
      priority_ = 0;
      active_.clear();
      waiters_.clear();
      interval_.reset();
      ack_floor_.reset();
      last_delay_.reset();
      noise_ = 0;
      ceiling_ = 0;
      congested_intervals_ = rising_ = 0;
      last_send_.reset();
    }
    const double rtt = base_ms_ < 10000 ? base_ms_ : (lan_ ? 2. : 50.);
    // Only shrink below the legacy 512 KiB ACK interval after this file
    // demonstrates early feedback. Always admit the crossing chunk.
    // The receiver sends a receipt at 512 KiB even before its 20 ms
    // timer. At Gigabit rates, 24 ms of credit alone would queue 3 MB.
    double batch = short_acks ? rate_ * .024 : 512 * 1024;
    if (lan_) batch = (std::min)(batch, 512. * 1024);
    // Cap total data in flight across simultaneously active files as well
    // as their combined rate. An idle or paused worker cannot retain a share.
    double window = batch + rate_ * (rtt + BudgetMs()) / 1000.;
    if (short_acks) {
      active_.erase(std::remove_if(active_.begin(), active_.end(), [now](const auto& row) {
        return now - row.time > std::chrono::milliseconds(250);
      }), active_.end());
      const auto it = std::find_if(active_.begin(), active_.end(), [id](const auto& a) { return a.id == id; });
      if (it == active_.end()) active_.push_back({id, now, interactive});
      else it->time = now;
      const auto quick = std::count_if(active_.begin(), active_.end(),
          [](const auto& a) { return a.interactive; });
      window *= (interactive ? 5. : 1.) / (active_.size() + 4. * quick);
    }
    const bool solicit = flight >= window;
    if (solicit) {
      // A cut can leave the final partial batch below the receiver's timer
      // threshold. One fresh packet solicits feedback without refilling a
      // stalled queue. Stop entirely at the legacy batch boundary.
      if (!short_acks || flight >= 512 * 1024 || !last_packet ||
          now - *last_packet < std::chrono::duration<double, std::milli>(rtt + 30)) return 0;
    }
    const auto slice = static_cast<uint32_t>(std::clamp(
        rate_ * .006, double(kFileMinPacedChunkSize), double(kFileChunkSize)));
    const auto limit = solicit ? uint32_t(kFileMinPacedChunkSize) : slice;
    const uint32_t bytes = fixed ? wanted : (std::min)(wanted, limit);
    const double burst = std::clamp(rate_ * .012, double(kFileChunkSize), 1024. * 1024);
    if (last_fill_ && now > *last_fill_) {
      const double earned = rate_ * std::chrono::duration<double>(now - *last_fill_).count();
      tokens_ += earned;
      priority_ = (std::min)(burst, priority_ + earned * .65);
    }
    tokens_ = (std::min)(tokens_, burst);
    last_fill_ = now;
    // Workers run at different cadences. Queue the next turn rather than
    // allowing the busiest sender to starve a clipboard or drag worker.
    // Reserve one chunk for earlier callers. A worker polling at 5ms
    // should not limit a fast connection to one chunk per 5ms per file.
    uint64_t reserved = 0;
    auto it = waiters_.begin();
    while (it != waiters_.end() && it->id != id) {
      if (now - it->time > std::chrono::milliseconds(60)) {
        it = waiters_.erase(it);
      } else {
        reserved += it->bytes;
        ++it;
      }
    }
    // A fresh clipboard may move ahead of the queue for up to 65% of
    // replenished bytes, never above the shared token or flight budget.
    if (interactive && priority_ >= bytes) reserved = 0;
    if (tokens_ < reserved + bytes) {
      if (it == waiters_.end()) waiters_.push_back({id, now, bytes});
      else *it = {id, now, bytes};
      return 0;
    }
    if (it != waiters_.end()) waiters_.erase(it);
    last_send_ = now;
    tokens_ -= bytes;
    if (interactive) priority_ = (std::max)(0., priority_ - bytes);
    return bytes;
  }

  // The receive side acknowledges contiguous coverage, often in batches.
  // Sample from the last covered chunk, never the start of a batch.
  void Delivered(uint64_t bytes, Time sent, Time now) {
    std::lock_guard lock(mutex_);
    if (!limited_ || !bytes || now < sent || !last_send_ || sent < path_start_ || !Active(now)) return;
    last_probe_ = now;
    const auto delay = std::chrono::duration<double, std::milli>(now - sent).count();
    if (!interval_ || now - *interval_ > std::chrono::seconds(12)) {
      interval_ = now;
      delivered_ = 0;
      min_ms_ = delay;
      max_ms_ = delay;
    }
    // Do not learn a full queue as the new baseline while media RTT is high.
    if (!ack_floor_ || delay <= *ack_floor_ || !floor_at_ ||
        (now - *floor_at_ >= std::chrono::seconds(3) &&
         network_queue_ < 2 * BudgetMs() && delay <= previous_ms_ + BudgetMs())) {
      ack_floor_ = delay;
      floor_at_ = now;
    }
    min_ms_ = (std::min)(min_ms_, delay);
    max_ms_ = (std::max)(max_ms_, delay);
    delivered_ += bytes;
    const double seconds = std::chrono::duration<double>(now - *interval_).count();
    const double target = BudgetMs();
    const double excess = delay - *ack_floor_;
    // Wi-Fi and mobile ACKs can arrive in bunches. Only learn variation
    // near the baseline. A single delayed burst is weak congestion evidence.
    const bool growing = last_delay_ && *last_delay_ > *ack_floor_ + 2 * target &&
                         delay > *last_delay_ && delay - *last_delay_ < 40.;
    if (last_delay_ && excess < 32.) {
      noise_ += ((std::min)(std::abs(*last_delay_ - delay), 28.) - noise_) * .075;
    }
    last_delay_ = delay;
    const bool fresh = !last_cut_ || sent > *last_cut_;
    if (lan_) {
      // ACKs share a reliable return channel with application feedback.
      // A burst can deliver many stale ACKs at once. React to a rising
      // queue or a raised low water mark, never to the size of an ACK.
      rising_ = growing && fresh ? (std::min)(rising_ + 1, 2) : 0;
      if (rising_ >= 2 && excess > (std::max)(3. * target, 18.)) {
        Reduce(now, excess > 50. ? .38 : .70, 0);
        rising_ = 0;
      }
      if (seconds < (rate_ >= 32e6 ? .06 : .10)) return;
      const double goodput = delivered_ / seconds;
      const double queue = min_ms_ - *ack_floor_;
      if (queue > target) {
        congested_intervals_ = (std::min)(congested_intervals_ + 1, 2);
        if (fresh && (congested_intervals_ >= 2 || (queue > 2 * target && growing))) {
          Reduce(now, queue > 3 * target ? .63 : .91, goodput);
        }
      } else {
        congested_intervals_ = 0;
        if ((!cooldown_ || now >= *cooldown_) && goodput > rate_ * .48) {
          const bool near_capacity = ceiling_ && rate_ > (ceiling_ - video_up_) * .87;
          const double step = near_capacity ? .035 : (rate_ < StartRate() ? .33 : rate_ >= 40e6 ? .085 : .20);
          rate_ = (std::min)(kMax, rate_ + (std::max)(8192., rate_ * step));
          if (ceiling_ && rate_ > (ceiling_ - video_up_) * 1.12) ceiling_ = 0;
        }
      }
    } else {
      const bool confirmed = growing || network_queue_ > (std::max)(4 * target, 32.) ||
                             bytes >= 512 * 1024;
      // Allow another cut on stale feedback only if the backlog is still
      // growing fast. Otherwise wait for a packet sent at the reduced rate.
      if (confirmed && excess > (std::max)(5 * target, 32.) &&
          delay >= previous_ms_ - target && (fresh || (growing && excess > 80.))) {
        Reduce(now, .20, 0);
      } else if (excess > 3 * target && fresh && seconds >= .025 &&
                 (growing || excess < 5 * target || network_queue_ > 2 * target) &&
                 delay > min_ms_ + target) {
        Reduce(now, .65, 0);
      }
      if (seconds < .12) return;
      const double goodput = delivered_ / seconds;
      const double queue = min_ms_ - *ack_floor_;
      if (queue > target) {
        if (fresh && (delay >= previous_ms_ - target || queue > 3 * target))
          Reduce(now, queue > 3 * target ? .67 : .90, goodput);
      } else if ((!cooldown_ || now >= *cooldown_) && max_ms_ - *ack_floor_ < 2 * target &&
                 goodput >= rate_ * .66) {
        // Fast startup and recovery, gentle probes near the last measured
        // ceiling. Probe beyond that ceiling too, so capacity can recover.
        const bool exploring = ceiling_ > 0 && rate_ > (ceiling_ - video_up_) * .85;
        const double step = exploring ? .028 : (rate_ < StartRate() / 4 ? .32 : .16);
        rate_ = (std::min)(kMax, rate_ + (std::max)(4096., rate_ * step));
        if (ceiling_ && rate_ > (ceiling_ - video_up_) * 1.12) ceiling_ = 0;
      }
    }
    previous_ms_ = delay;
    *ack_floor_ += (std::min)(seconds, 1.) * (lan_ ? .2 : 1.);
    delivered_ = 0;
    min_ms_ = 1e9;
    max_ms_ = 0;
    interval_ = now;
  }

  void Finished(uint64_t id) {
    std::lock_guard lock(mutex_);
    const auto done = [id](const auto& item) { return item.id == id; };
    waiters_.erase(std::remove_if(waiters_.begin(), waiters_.end(), done), waiters_.end());
    active_.erase(std::remove_if(active_.begin(), active_.end(), done), active_.end());
  }

  void Reset() {
    std::lock_guard lock(mutex_);
    ResetLocked();
  }
  double Rate() const {
    std::lock_guard lock(mutex_);
    return limited_ ? rate_ : 0;
  }

 private:
  static constexpr double kFloor = 4 * 1024;
  static constexpr double kMax = 1250e6;
  double StartRate() const { return lan_ ? 4e6 : 512e3; }
  double BudgetMs() const {
    const double budget = lan_ ? 4. : std::clamp(base_ms_ < 10000 ? base_ms_ * .17 : 10., 8., 24.);
    // At very low rates we get fewer than one ACK per sampling interval.
    // Allow for one small chunk's serialization time, bounded to 22 ms.
    const double spacing = 1000. * kFileMinPacedChunkSize / (std::max)(rate_, kFloor);
    return (std::max)({budget, (std::min)(20., 2.1 * noise_), (std::min)(22., spacing)});
  }
  bool Active(Time now) const {
    if (media_) return now - *media_ < std::chrono::seconds(5);
    // Cover the first stats interval. Dedicated file-only sessions then
    // return to the original high throughput mode.
    return !route_ && first_ && now - *first_ < std::chrono::seconds(2);
  }
  void Reduce(Time now, double factor, double goodput) {
    if (next_cut_ && now < *next_cut_) return;
    const double sustainable = goodput > 0 ? (std::min)(rate_, goodput) : rate_;
    ceiling_ = sustainable + video_up_;
    last_cut_ = last_probe_ = now;
    const double floor = rate_ * (std::min)(.55, factor);
    rate_ = (std::max)({kFloor, floor, (std::min)(rate_ * factor, sustainable * .93)});
    // With only a few KiB/s available, clearing every partial credit could
    // indefinitely starve even the smallest payload on repeated cuts.
    if (rate_ > 128 * 1024) tokens_ = 0;
    next_cut_ = now + std::chrono::milliseconds(lan_ ? 70 : 110);
    cooldown_ = now + std::chrono::milliseconds(lan_ ? 150 : 240);
  }
  void ResetLocked() {
    route_.reset();
    path_start_ = {};
    active_.clear();
    media_.reset();
    first_.reset();
    last_send_.reset();
    last_request_.reset();
    last_delay_.reset();
    noise_ = 0;
    last_cut_.reset();
    last_probe_.reset();
    floor_at_.reset();
    last_fill_.reset();
    interval_.reset();
    ack_floor_.reset();
    next_cut_.reset();
    cooldown_.reset();
    limited_ = false;
    base_ms_ = 1e9;
    previous_ms_ = network_queue_ = 0;
    congested_intervals_ = rising_ = 0;
    video_up_ = ceiling_ = 0;
    playout_ms_ = -1;
    drops_ = 0;
    waiters_.clear();
  }

  mutable std::mutex mutex_;
  std::optional<uint64_t> route_;
  bool lan_ = false, limited_ = false;
  std::optional<Time> media_, first_, last_send_, last_fill_, interval_, next_cut_, cooldown_;
  std::optional<double> ack_floor_;
  std::optional<double> last_delay_;
  double noise_ = 0;
  int congested_intervals_ = 0, rising_ = 0;
  std::optional<Time> last_request_, last_cut_, last_probe_, floor_at_;
  double base_ms_ = 1e9, network_queue_ = 0, video_up_ = 0, ceiling_ = 0, tokens_ = 0, rate_ = 0;
  double min_ms_ = 0, max_ms_ = 0, previous_ms_ = 0;
  uint64_t drops_ = 0, delivered_ = 0;
  int playout_ms_ = -1;
  Time path_start_{};
  struct Waiter { uint64_t id; Time time; uint32_t bytes; };
  std::deque<Waiter> waiters_;
  struct ActiveFlow { uint64_t id; Time time; bool interactive; };
  std::deque<ActiveFlow> active_;
  double priority_ = 0;
};

}  // namespace crossdesk::file_transfer
