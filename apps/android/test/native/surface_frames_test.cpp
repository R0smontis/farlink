#include "android_surface_frames.h"
#include "encoded_frame_admission.h"

#include <cassert>
#include <initializer_list>

int main() {
  using crossdesk::android_host::SurfaceFrames;
  using namespace std::chrono_literals;
  minirtc::EncodedFrameAdmission pacer;
  assert(!pacer.Congested(0, true, false, 30));
  assert(!pacer.Congested(8, true, false, 30));
  assert(!pacer.Congested(24, false, false, 30));
  assert(!pacer.Congested(32, true, false, 30));
  assert(pacer.Congested(62, true, false, 30));
  assert(!pacer.Congested(70, false, false, 30));
  assert(pacer.Congested(75, false, true, 30));
  SurfaceFrames frames;
  auto now = SurfaceFrames::Time{} + 1s;
  int fps = 120;
  auto send = [&](std::initializer_list<uint8_t> bytes, int kind, int generation = 1) {
    return frames.Push(bytes.begin(), bytes.size(), 1440, 3200, fps, true, 123456, kind, generation, now);
  };
  auto delta = [&] { return send({0, 0, 1, 0x41, 0x80}, 0); };
  auto sync = [&] { return send({0, 0, 0, 2, 0x65, 0x80}, 1); };
  assert(delta() == SurfaceFrames::kRequestIdr);
  assert(!frames.TakeDue(now) && frames.NextDelayUs(now) == -1);
  assert(send({0, 0, 0, 8, 0x65, 0xff}, 1) == -1);
  assert(sync() == -1);  // no SPS/PPS
  assert(send({0, 0, 0, 1, 0x67, 0x42}, 2) == 0);
  assert(send({0, 0, 0, 1, 0x68, 0x80}, 2) == 0);
  assert(sync() == 0);
  assert(delta() == 0);
  assert(frames.NextDelayUs(now) == 0);
  auto access_unit = frames.TakeDue(now);
  assert(access_unit && access_unit->idr);
  const auto& first = *access_unit;
  assert(first.width == 1440 && first.height == 3200 && first.fps == 120 && first.enhanced);
  assert(first.bytes.size() == 18 && first.bytes[4] == 0x67 &&
         first.bytes[10] == 0x68 && first.bytes[16] == 0x65);
  assert(first.captured_us == 123456);
  assert(!frames.TakeDue(now) && frames.NextDelayUs(now) == 6250);
  assert(!frames.TakeDue(now + 6249us));
  now += 6250us;
  auto second = frames.TakeDue(now);
  assert(second && !second->idr && frames.NextDelayUs(now) == -1);
  for (int rate : {120, 90, 60, 30}) {
    fps = rate;
    for (int i = 0; i < 60; ++i) {
      now += std::chrono::microseconds(1000000 / rate);
      assert(!delta() && frames.NextDelayUs(now) == 0);
      assert(frames.TakeDue(now));
    }
  }
  fps = 120;
  // The application thread stalled. Keep every dependent picture in order
  // but don't dump them all into the RTP packet queue at the same instant.
  for (int i = 0; i < 4; ++i) {
    now += 8333us;
    assert(!send({0, 0, 1, 0x41, static_cast<uint8_t>(40 + i)}, 0));
  }
  const auto resumed = now;
  for (int i = 0; i < 4; ++i) {
    const int delay = frames.NextDelayUs(now);
    assert(i ? delay > 0 : delay == 0);
    now += std::chrono::microseconds(delay);
    auto next = frames.TakeDue(now);
    assert(next && next->bytes.back() == 40 + i);
  }
  assert(now - resumed <= 8ms && frames.NextDelayUs(now) == -1);
  for (int n = 0; n < 4; ++n) assert(!delta());
  assert(delta() == SurfaceFrames::kRequestIdr);
  assert(!frames.TakeDue(now));
  assert(!sync());
  assert(frames.TakeDue(now)->idr);
  assert(!delta() && frames.NextDelayUs(now) > 0);
  assert(frames.TakeOverflows() == 1 && frames.TakeOverflows() == 0);
  // A receiver FIR must not stall a healthy stream while the hardware
  // prepares an IDR. Pictures already queued retain their references.
  frames.Feedback(1, 0, true, true);
  assert(delta() == SurfaceFrames::kRequestIdr);
  now += 20ms;
  assert(!frames.TakeDue(now)->idr);
  assert(!sync());
  assert(!delta());
  // If a genuine rejection races an already queued IDR, keep that IDR.
  frames.Feedback(1, 0, true, false);
  now += 20ms;
  assert(frames.TakeDue(now)->idr);
  frames.Feedback(1, 9000000, true, false);
  assert(delta() == (9000000 | SurfaceFrames::kRequestIdr));
  assert(!frames.TakeDue(now));
  assert(sync() == 9000000);
  // A replacement codec cannot inherit an old P reference or parameter sets.
  assert(send({0, 0, 1, 0x65, 0x80}, 1, 2) == -1);
  assert(!frames.TakeDue(now));
  assert(send({0, 0, 1, 0x67, 0x42, 0, 0, 1, 0x68, 0x80, 0, 0, 1, 0x65, 0x80},
              1, 2) == 9000000);
  frames.Feedback(1, 500000, true, false);
  assert(frames.TakeDue(now)->idr && !frames.TakeDue(now));
  frames.Clear();
  assert(!frames.TakeDue(now));
  assert(frames.Push(nullptr, 0, 1440, 3200, 120, true, 1, 1, 1) == -1);

  SurfaceFrames hevc;
  hevc.SetHevc(true);
  auto push = [&](std::initializer_list<uint8_t> bytes, int kind, int gen = 1) {
    return hevc.Push(bytes.begin(), bytes.size(), 2136, 3200, 120, false, 10, kind, gen, now);
  };
  assert(push({0, 0, 1, 0x26, 1, 0x80}, 1) == -1);  // no parameter sets
  assert(push({0, 0, 1, 0x40, 1, 2, 0, 0, 1, 0x42, 1, 3, 0, 0, 1, 0x44, 1, 4}, 2) == 0);
  assert(push({0, 0, 0, 3, 0x26, 1, 9}, 1) == 0);  // length-prefixed IDR
  auto intra = hevc.TakeDue(now);
  assert(intra && intra->idr && intra->bytes.size() == 25 && intra->bytes[3] == 0x40 &&
         intra->bytes[9] == 0x42 && intra->bytes[15] == 0x44 && intra->bytes[22] == 0x26);
  assert(push({0, 0, 1, 0x02, 1, 5}, 0) == 0);
  hevc.Feedback(1, 0, true, false);
  assert(push({0, 0, 1, 0x02, 1, 5}, 0) == SurfaceFrames::kRequestIdr);
  assert(!hevc.TakeDue(now));
  assert(push({0, 0, 1, 0x42, 1, 3, 0, 0, 1, 0x2a, 1, 9}, 0) == 0); // CRA
  auto cra = hevc.TakeDue(now);
  assert(cra && cra->idr && cra->bytes.size() == 24 && cra->bytes[15] == 0x44);
  assert(push({0, 0, 1, 0x26, 1, 0x80}, 1, 2) == -1);
  assert(push({0, 0, 1, 0x40, 0, 0x80}, 2, 2) == -1);
  assert(!hevc.TakeDue(now));
}
