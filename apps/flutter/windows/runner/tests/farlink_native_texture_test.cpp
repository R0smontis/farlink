#include "farlink_native_pixel_frame.h"
#include "farlink_nv12_rgba.h"
#include "farlink_raster_mailbox.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <random>
#include <vector>

namespace {

using farlink::windows_runner::ConvertNv12ToRgba;
using farlink::windows_runner::FindWritablePixelFrameSlot;
using farlink::windows_runner::NativePixelFrame;

#ifdef _MSC_VER
#define FARLINK_NOINLINE __declspec(noinline)
#else
#define FARLINK_NOINLINE __attribute__((noinline))
#endif

void Check(bool success, const char* test) {
  if (!success) {
    std::fprintf(stderr, "FAIL: %s\n", test);
    std::exit(1);
  }
}

uint8_t ClampByte(int value) {
  return static_cast<uint8_t>(value < 0 ? 0 : value > 255 ? 255 : value);
}

// Previous Windows bridge conversion, retained as a bit-exact reference.
FARLINK_NOINLINE void ConvertReference(const uint8_t* nv12, size_t width,
                                      size_t height, uint8_t* rgba) {
  const uint8_t* y_plane = nv12;
  const uint8_t* uv_plane = nv12 + width * height;
  for (size_t row = 0; row < height; ++row) {
    const uint8_t* y_row = y_plane + row * width;
    const uint8_t* uv_row = uv_plane + (row / 2) * width;
    uint8_t* dst = rgba + row * width * 4;
    for (size_t col = 0; col < width; col += 2) {
      const int u = static_cast<int>(uv_row[col]) - 128;
      const int v = static_cast<int>(uv_row[col + 1]) - 128;
      for (size_t dx = 0; dx < 2; ++dx) {
        const int y = std::max(0, static_cast<int>(y_row[col + dx]) - 16);
        const int c = 298 * y;
        dst[(col + dx) * 4] = ClampByte((c + 409 * v + 128) >> 8);
        dst[(col + dx) * 4 + 1] = ClampByte((c - 100 * u - 208 * v + 128) >> 8);
        dst[(col + dx) * 4 + 2] = ClampByte((c + 516 * u + 128) >> 8);
        dst[(col + dx) * 4 + 3] = 255;
      }
    }
  }
}

FARLINK_NOINLINE void ConvertProduction(const uint8_t* nv12, size_t width,
                                       size_t height, uint8_t* rgba) {
  ConvertNv12ToRgba(nv12, width, height, rgba);
}

void CompareBuffers(const uint8_t* source, size_t width, size_t height) {
  const size_t bytes = width * height * 4;
  constexpr uint8_t kGuard = 123;
  std::vector<uint8_t> old_rgba(bytes);
  // Deliberately unaligned pointer, with guard bytes on both ends.
  std::vector<uint8_t> new_rgba(bytes + 5, kGuard);
  ConvertReference(source, width, height, old_rgba.data());
  // Every destination byte starts with a value different from its reference.
  for (size_t i = 0; i < bytes; ++i) {
    new_rgba[i + 3] = static_cast<uint8_t>(old_rgba[i] ^ 0xffu);
  }
  ConvertProduction(source, width, height, new_rgba.data() + 3);
  Check(std::memcmp(old_rgba.data(), new_rgba.data() + 3, bytes) == 0,
        "RGBA bytes equal the previous converter");
  Check(new_rgba[0] == kGuard && new_rgba[1] == kGuard && new_rgba[2] == kGuard &&
            new_rgba[bytes + 3] == kGuard && new_rgba[bytes + 4] == kGuard,
        "no output writes beyond bounds");
}

void CheckConversion() {
  std::mt19937 rng(0x4fb2918e);
  for (size_t width = 2; width <= 46; width += 2) {
    for (size_t height = 2; height <= 12; height += 2) {
      // Input is also unaligned, with no overread allowance at the end.
      std::vector<uint8_t> source(width * height * 3 / 2 + 1);
      for (auto& byte : source) byte = static_cast<uint8_t>(rng());
      CompareBuffers(source.data() + 1, width, height);
    }
  }
}

void CheckEveryCodeTriple() {
  const size_t width = 1024;
  const size_t height = 16384;
  const size_t pixels = width * height;
  std::vector<uint8_t> source(pixels * 3 / 2);
  uint32_t chroma = 0;
  for (size_t row = 0; row < height; row += 2) {
    for (size_t col = 0; col < width; col += 2, ++chroma) {
      const size_t y = row * width + col;
      const size_t uv = pixels + row / 2 * width + col;
      source[y] = static_cast<uint8_t>(chroma * 4);
      source[y + 1] = static_cast<uint8_t>(chroma * 4 + 1);
      source[y + width] = static_cast<uint8_t>(chroma * 4 + 2);
      source[y + width + 1] = static_cast<uint8_t>(chroma * 4 + 3);
      source[uv] = static_cast<uint8_t>(chroma >> 6);
      source[uv + 1] = static_cast<uint8_t>(chroma >> 14);
    }
  }
  CompareBuffers(source.data(), width, height);
  std::puts("PASS: all 16,777,216 Y/U/V input triples match the previous converter");
}

void CheckFrameStorage() {
  NativePixelFrame frame;
  const std::array<uint8_t, 6> nv12_black{{16, 16, 16, 16, 128, 128}};
  const std::array<uint8_t, 24> nv12_wider{};
  const std::array<uint8_t, 16> black{
      {0, 0, 0, 255, 0, 0, 0, 255, 0, 0, 0, 255, 0, 0, 0, 255}};
  int allocations = 0;
  auto allocate = [&](size_t bytes) {
    ++allocations;
    return std::unique_ptr<uint8_t[]>(new (std::nothrow) uint8_t[bytes]);
  };
  Check(frame.WriteNv12(nv12_black.data(), 2, 2, allocate) && allocations == 1,
        "initial RGBA allocation");
  auto* const published = frame.pixels();
  Check(frame.width == 2 && frame.height == 2 &&
            std::memcmp(published, black.data(), black.size()) == 0,
        "initial publication exposes fully initialized RGBA");
  auto fail_allocation = [&](size_t bytes) {
    Check(bytes == 64, "growth requests the exact new size");
    return std::unique_ptr<uint8_t[]>{};
  };
  Check(!frame.WriteNv12(nv12_wider.data(), 8, 2, fail_allocation) &&
            frame.width == 2 && frame.height == 2 && frame.pixels() == published &&
            std::memcmp(published, black.data(), black.size()) == 0,
        "failed growth leaves the reused published frame intact");
  Check(frame.WriteNv12(nv12_wider.data(), 8, 2, allocate) && allocations == 2 &&
            frame.width == 8 && frame.height == 2,
        "growth can retry and publish new dimensions");
  auto* const grown = frame.pixels();
  Check(frame.WriteNv12(nv12_black.data(), 2, 2, allocate) &&
            frame.width == 2 && frame.height == 2 && frame.pixels() == grown &&
            std::memcmp(grown, black.data(), black.size()) == 0,
        "shrinking overwrites the exposed prefix and retains the backing");
  Check(frame.WriteNv12(nv12_wider.data(), 8, 2, allocate) &&
            frame.width == 8 && frame.height == 2 && frame.pixels() == grown &&
            allocations == 2,
        "regrowth within high-water capacity does not allocate");

}

void CheckWritableSlotSelection() {
  std::array<std::shared_ptr<NativePixelFrame>, 3> frames{};
  std::shared_ptr<NativePixelFrame> latest;
  std::mutex mutex;
  std::lock_guard lock(mutex);
  const std::array<uint8_t, 6> small{{16, 16, 16, 16, 128, 128}};
  std::array<uint8_t, 24> wide{};
  wide.fill(128);
  std::fill_n(wide.begin(), 16, 82);
  auto newer = wide;
  std::fill_n(newer.begin(), 16, 172);
  constexpr size_t kSmallBytes = 16;
  constexpr size_t kWideBytes = 64;
  const auto choose = [&](size_t bytes) {
    return FindWritablePixelFrameSlot(frames, latest, bytes);
  };

  Check(choose(kSmallBytes) == 0, "cold selection preserves stock slot order");
  frames[0] = std::make_shared<NativePixelFrame>();
  Check(frames[0]->WriteNv12(small.data(), 2, 2), "warm small first slot");
  latest = frames[0];
  std::shared_ptr<const NativePixelFrame> held_small = latest;
  Check(choose(kWideBytes) == 1, "initial resize bypasses a leased slot");
  frames[1] = std::make_shared<NativePixelFrame>();
  Check(frames[1]->WriteNv12(wide.data(), 8, 2), "warm wide second slot");
  latest = frames[1];
  held_small.reset();

  int growth_attempts = 0;
  const auto reject_growth = [&](size_t size) {
    Check(size == kWideBytes, "fallback attempts exact growth");
    ++growth_attempts;
    return std::unique_ptr<uint8_t[]>{};
  };
  Check(choose(kWideBytes) == 1, "already sized unleased latest beats small slot");
  Check(latest->WriteNv12(newer.data(), 8, 2, reject_growth) &&
            growth_attempts == 0,
        "reuse publishes even when growth would fail");
  std::array<uint8_t, kWideBytes> expected{};
  ConvertNv12ToRgba(newer.data(), 8, 2, expected.data());
  Check(std::memcmp(latest->pixels(), expected.data(), expected.size()) == 0,
        "the selected backing has the same complete RGBA output");

  std::shared_ptr<const NativePixelFrame> held_wide = latest;
  Check(choose(kWideBytes) == 0, "leased latest is ineligible, keep stock fallback");
  Check(!frames[0]->WriteNv12(wide.data(), 8, 2, reject_growth) &&
            growth_attempts == 1 && frames[0]->width == 2 &&
            latest == frames[1] &&
            std::memcmp(held_wide->pixels(), expected.data(), expected.size()) == 0,
        "failed fallback grow leaves old slots and latest unchanged");
  Check(frames[0]->WriteNv12(wide.data(), 8, 2), "retry fallback grow");
  latest = frames[0];
  std::shared_ptr<const NativePixelFrame> held_first = latest;
  Check(choose(kWideBytes) == 2, "only cold third slot remains writable");
  frames[2] = std::make_shared<NativePixelFrame>();
  Check(frames[2]->WriteNv12(wide.data(), 8, 2), "warm third slot");
  latest = frames[2];
  std::shared_ptr<const NativePixelFrame> held_third = latest;
  Check(held_third == frames[2] && choose(kWideBytes) == frames.size(),
        "all leased means no writable slot");
  held_wide.reset();
  Check(choose(kWideBytes) == 1, "released lease restores that slot's eligibility");
  held_first.reset();
  Check(choose(kWideBytes) == 0, "multiple warm choices retain first-slot order");
}

void CheckRasterMailbox() {
  using namespace std::chrono_literals;
  struct Frame {
    int id;
    int width = 3840;
    bool CanQueueWith(const Frame& other) const { return width == other.width; }
  };
  using Mailbox = farlink::windows_runner::RasterMailbox<Frame>;
  const auto start = Mailbox::Clock::time_point{};
  Mailbox frames;
  const auto take = [&](Mailbox::Clock::time_point now) {
    const auto frame = frames.Take(now);
    return frame ? frame->id : -1;
  };
  frames.Publish({1}, start);
  frames.Publish({2}, start + 6ms);
  Check(take(start + 8ms) == 1 && frames.NeedsNextPass(),
        "coalesced notifications leave a second raster pass to schedule");
  Check(take(start + 14ms) == 2 && frames.NeedsNextPass(),
        "the last frame drains once without another producer callback");
  Check(!frames.Take(start + 20ms) && !frames.NeedsNextPass(),
        "an idle desktop stops lookahead without repeating the final frame");

  frames.Publish({3}, start + 21ms);
  frames.Publish({4}, start + 28ms);
  Check(take(start + 32ms) == 4 && !frames.NeedsNextPass(),
        "late raster skips stale video instead of adding a frame of latency");
  frames.Publish({5}, start + 40ms);
  frames.Publish({6}, start + 42ms);
  frames.Publish({7}, start + 44ms);
  Check(take(start + 45ms) == 7 && !frames.NeedsNextPass(),
        "an overrun returns directly to the live edge");
  frames.Publish({8}, start + 50ms);
  frames.Publish({9, 1920}, start + 56ms);
  Check(take(start + 58ms) == 9 && !frames.NeedsNextPass(),
        "resize never displays the old resolution first");
  frames.Publish({10}, start + 60ms);
  Check(take(start + 1s) == 10, "idle view retains the terminal frame");

  // A 160 Hz desktop can produce bursts at 6.25 ms with skipped ticks.
  // Two decoded images periodically land before a single Flutter callback.
  for (int fps : {120, 144}) {
    int delivered = 0;
    Mailbox burst;
    for (int tick = 0; tick <= 160; ++tick) {
      const auto now = start + tick * 6250us;
      if (tick % (fps == 144 ? 10 : 4) != 0) {
        burst.Publish({tick}, now);
      }
      if (tick % 10 == 1) continue;
      if (burst.Take(now + 1ms)) ++delivered;
    }
    Check(delivered == fps, "short vsync gaps preserve the source cadence");
  }
}

void Benchmark(size_t width, size_t height, int repetitions) {
  using Clock = std::chrono::steady_clock;
  using Converter = void (*)(const uint8_t*, size_t, size_t, uint8_t*);
  std::vector<uint8_t> source(width * height * 3 / 2);
  std::vector<uint8_t> rgba(width * height * 4);
  std::mt19937 rng(0xbeb73988);
  for (auto& byte : source) byte = static_cast<uint8_t>(rng());
  CompareBuffers(source.data(), width, height);
  volatile unsigned int probe = 0;
  auto timed = [&](Converter converter) {
    const auto start = Clock::now();
    for (int frame = 0; frame < repetitions; ++frame) {
      converter(source.data(), width, height, rgba.data());
      probe += rgba[static_cast<size_t>(frame) * 16997 % rgba.size()];
    }
    return std::chrono::duration<double, std::milli>(Clock::now() - start).count()
           / repetitions;
  };
  std::array<double, 7> baseline{};
  std::array<double, 7> optimized{};
  for (size_t i = 0; i < baseline.size(); ++i) {
    if (i % 2 == 0) {
      baseline[i] = timed(ConvertReference);
      optimized[i] = timed(ConvertProduction);
    } else {
      optimized[i] = timed(ConvertProduction);
      baseline[i] = timed(ConvertReference);
    }
  }
  std::sort(baseline.begin(), baseline.end());
  std::sort(optimized.begin(), optimized.end());
  std::printf("%zux%zu median CPU conversion (ms): old=%.3f, new=%.3f, %.2fx\n",
              width, height, baseline[3], optimized[3], baseline[3] / optimized[3]);
}

}  // namespace

int main(int argc, char** argv) {
  CheckConversion();
  CheckFrameStorage();
  CheckWritableSlotSelection();
  CheckRasterMailbox();
  if (argc > 1 && std::strcmp(argv[1], "--exhaustive") == 0) {
    CheckEveryCodeTriple();
  }
  if (argc > 1 && std::strcmp(argv[1], "--benchmark") == 0) {
    Benchmark(1920, 1080, 12);
    Benchmark(3840, 2160, 6);
  }
  std::puts("PASS: Flutter native texture conversion and backing storage");
}
