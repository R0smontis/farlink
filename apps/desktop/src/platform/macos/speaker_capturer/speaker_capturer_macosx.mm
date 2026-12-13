#import <AVFoundation/AVFoundation.h>
#import <Foundation/Foundation.h>
#import <ScreenCaptureKit/ScreenCaptureKit.h>

#include <atomic>
#include <algorithm>
#include <cstddef>
#include <cstring>
#include <vector>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <utility>

#include "rd_log.h"
#include "speaker_capturer_macosx.h"

namespace {
// Per-operation dead-request bounds, from the round-9 measured distribution
// of healthy starts in an uncontended system (n=16): enumeration median
// 160 ms, max 189 ms; startCapture median ~220 ms, max ~495 ms. A dead
// request — the same replayd disruption that kills video streams — never
// completes at all, so the timeout is purely a dead-request detector and its
// cost is retry delay. Enumeration is bounded at 750 ms (4x the worst healthy
// measurement); startCapture keeps 2 s because healthy completions have been
// observed within 1.5x of 750 ms, and a false expiry costs a retry attempt —
// after 3 failed attempts audio is disabled for the session
// (speaker_capture_controller.cpp max_attempts).
constexpr auto kEnumerationTimeout = std::chrono::milliseconds(750);
constexpr auto kCaptureTimeout = std::chrono::milliseconds(2000);

std::string NSErrorToString(NSError* error) {
  if (!error) return "";
  NSString* message = [NSString
      stringWithFormat:@"%@ (%@:%ld), reason=%@", error.localizedDescription, error.domain,
                       (long)error.code, error.localizedFailureReason ?: @""];
  return message.UTF8String ?: "";
}

// Late system replies own only their result, never the capturer or stack data.
// Complete() also tells a late successful start to stop its abandoned stream.
template <typename T>
class CaptureReply {
 public:
  bool Complete(T value) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (expired_) return false;
    value_ = std::move(value);
    ready_ = true;
    wake_.notify_one();
    return true;
  }
  bool Wait(T& value, std::chrono::milliseconds timeout = kCaptureTimeout) {
    std::unique_lock<std::mutex> lock(mutex_);
    if (!wake_.wait_for(lock, timeout, [&] { return ready_; })) {
      expired_ = true;
      return false;
    }
    value = value_;
    return true;
  }

 private:
  std::mutex mutex_;
  std::condition_variable wake_;
  bool ready_ = false;
  bool expired_ = false;
  T value_{};
};

struct ContentReply {
  SCShareableContent* content = nil;
  NSError* error = nil;
};
struct StreamReply {
  NSError* error = nil;
};
struct AudioCallbackState {
  std::mutex mutex;
  std::condition_variable callback_done_cv;
  crossdesk::SpeakerCapturer::speaker_data_cb callback;
  std::atomic<bool> running{false};
  size_t active_callbacks = 0;
  // ScreenCaptureKit delivers audio callbacks on a single serial dispatch
  // queue, so this preallocated stereo s16 carry buffer is owned by that queue
  // whenever active_callbacks > 0 (no mutex held during conversion/fan-out).
  std::vector<short> frame_carry;
  AudioCallbackState() { frame_carry.reserve(4096); }
};

inline short FloatToS16(float v) {
  if (v > 1.0f) v = 1.0f;
  if (v < -1.0f) v = -1.0f;
  return static_cast<short>(v * 32767.0f);
}

inline short ClampS16(int32_t v) {
  if (v > 32767) return 32767;
  if (v < -32768) return -32768;
  return static_cast<short>(v);
}

// Append audio frames from an AudioBufferList (planar or interleaved, float32
// or s16, arbitrary channel count) directly into stereo-interleaved s16 PCM in
// a single pass with zero intermediate heap allocations.
inline void AppendStereoPcm16(const AudioBufferList* abl,
                              const AudioStreamBasicDescription& asbd,
                              std::vector<short>& out) {
  if (!abl || abl->mNumberBuffers == 0 || asbd.mChannelsPerFrame == 0) return;
  const bool is_float = (asbd.mFormatFlags & kAudioFormatFlagIsFloat) != 0;
  if (!is_float && asbd.mBitsPerChannel != 16) return;
  const size_t sample_bytes = is_float ? sizeof(float) : sizeof(short);
  const int channels = static_cast<int>(asbd.mChannelsPerFrame);
  const bool is_planar =
      (asbd.mFormatFlags & kAudioFormatFlagIsNonInterleaved) != 0 ||
      abl->mNumberBuffers > 1;

  if (is_planar) {
    const int num_ch =
        std::min<int>(channels, static_cast<int>(abl->mNumberBuffers));
    if (num_ch <= 0) return;
    size_t frames = abl->mBuffers[0].mDataByteSize / sample_bytes;
    for (int c = 0; c < num_ch; ++c) {
      if (!abl->mBuffers[c].mData) return;
      frames = std::min(frames,
                        abl->mBuffers[c].mDataByteSize / sample_bytes);
    }
    if (frames == 0) return;
    const size_t base = out.size();
    out.resize(base + frames * 2);
    short* dst = out.data() + base;
    if (is_float) {
      const auto* ch0 = static_cast<const float*>(abl->mBuffers[0].mData);
      if (num_ch == 1) {
        for (size_t i = 0; i < frames; ++i) {
          const short s = FloatToS16(ch0[i]);
          dst[2 * i] = s;
          dst[2 * i + 1] = s;
        }
      } else if (num_ch == 2) {
        const auto* ch1 = static_cast<const float*>(abl->mBuffers[1].mData);
        for (size_t i = 0; i < frames; ++i) {
          dst[2 * i] = FloatToS16(ch0[i]);
          dst[2 * i + 1] = FloatToS16(ch1[i]);
        }
      } else {
        const auto* ch1 = static_cast<const float*>(abl->mBuffers[1].mData);
        for (size_t i = 0; i < frames; ++i) {
          int32_t left = FloatToS16(ch0[i]);
          int32_t right = FloatToS16(ch1[i]);
          for (int c = 2; c < num_ch; ++c) {
            const auto* chc = static_cast<const float*>(abl->mBuffers[c].mData);
            const int32_t extra = static_cast<int32_t>(FloatToS16(chc[i])) / 4;
            if (c % 2 == 0) left += extra;
            else right += extra;
          }
          dst[2 * i] = ClampS16(left);
          dst[2 * i + 1] = ClampS16(right);
        }
      }
    } else {
      const auto* ch0 = static_cast<const short*>(abl->mBuffers[0].mData);
      if (num_ch == 1) {
        for (size_t i = 0; i < frames; ++i) {
          dst[2 * i] = ch0[i];
          dst[2 * i + 1] = ch0[i];
        }
      } else if (num_ch == 2) {
        const auto* ch1 = static_cast<const short*>(abl->mBuffers[1].mData);
        for (size_t i = 0; i < frames; ++i) {
          dst[2 * i] = ch0[i];
          dst[2 * i + 1] = ch1[i];
        }
      } else {
        const auto* ch1 = static_cast<const short*>(abl->mBuffers[1].mData);
        for (size_t i = 0; i < frames; ++i) {
          int32_t left = ch0[i];
          int32_t right = ch1[i];
          for (int c = 2; c < num_ch; ++c) {
            const auto* chc = static_cast<const short*>(abl->mBuffers[c].mData);
            const int32_t extra = static_cast<int32_t>(chc[i]) / 4;
            if (c % 2 == 0) left += extra;
            else right += extra;
          }
          dst[2 * i] = ClampS16(left);
          dst[2 * i + 1] = ClampS16(right);
        }
      }
    }
    return;
  }

  // Interleaved single AudioBuffer.
  if (!abl->mBuffers[0].mData) return;
  const size_t frame_bytes = sample_bytes * static_cast<size_t>(channels);
  const size_t frames = abl->mBuffers[0].mDataByteSize / frame_bytes;
  if (frames == 0) return;
  const size_t base = out.size();
  out.resize(base + frames * 2);
  short* dst = out.data() + base;
  if (is_float) {
    const auto* src = static_cast<const float*>(abl->mBuffers[0].mData);
    if (channels == 2) {
      const size_t total = frames * 2;
      for (size_t i = 0; i < total; ++i) dst[i] = FloatToS16(src[i]);
    } else if (channels == 1) {
      for (size_t i = 0; i < frames; ++i) {
        const short s = FloatToS16(src[i]);
        dst[2 * i] = s;
        dst[2 * i + 1] = s;
      }
    } else {
      for (size_t i = 0; i < frames; ++i) {
        int32_t left = FloatToS16(src[i * channels]);
        int32_t right = FloatToS16(src[i * channels + 1]);
        for (int c = 2; c < channels; ++c) {
          const int32_t extra =
              static_cast<int32_t>(FloatToS16(src[i * channels + c])) / 4;
          if (c % 2 == 0) left += extra;
          else right += extra;
        }
        dst[2 * i] = ClampS16(left);
        dst[2 * i + 1] = ClampS16(right);
      }
    }
  } else {
    const auto* src = static_cast<const short*>(abl->mBuffers[0].mData);
    if (channels == 2) {
      std::memcpy(dst, src, frames * 2 * sizeof(short));
    } else if (channels == 1) {
      for (size_t i = 0; i < frames; ++i) {
        dst[2 * i] = src[i];
        dst[2 * i + 1] = src[i];
      }
    } else {
      for (size_t i = 0; i < frames; ++i) {
        int32_t left = src[i * channels];
        int32_t right = src[i * channels + 1];
        for (int c = 2; c < channels; ++c) {
          const int32_t extra = static_cast<int32_t>(src[i * channels + c]) / 4;
          if (c % 2 == 0) left += extra;
          else right += extra;
        }
        dst[2 * i] = ClampS16(left);
        dst[2 * i + 1] = ClampS16(right);
      }
    }
  }
}
}  // namespace

@interface SpeakerCaptureDelegate : NSObject <SCStreamDelegate, SCStreamOutput> {
  std::shared_ptr<AudioCallbackState> state_;
}
- (instancetype)initWithState:(std::shared_ptr<AudioCallbackState>)state;
@end

@implementation SpeakerCaptureDelegate
- (instancetype)initWithState:(std::shared_ptr<AudioCallbackState>)state {
  self = [super init];
  if (self) state_ = std::move(state);
  return self;
}

- (void)stream:(SCStream*)stream didStopWithError:(NSError*)error {
  state_->running = false;
  SPDLOG_LOGGER_WARN(crossdesk::get_logger(), "System audio stream stopped: {}",
                     NSErrorToString(error));
}

- (void)stream:(SCStream*)stream
    didOutputSampleBuffer:(CMSampleBufferRef)sampleBuffer
                   ofType:(SCStreamOutputType)type {
  if (type != SCStreamOutputTypeAudio) return;
  const auto state = state_;
  crossdesk::SpeakerCapturer::speaker_data_cb callback;
  {
    std::lock_guard<std::mutex> lock(state->mutex);
    if (!state->callback || !state->running.load(std::memory_order_acquire)) {
      return;
    }
    callback = state->callback;
    ++state->active_callbacks;
  }
  struct ActiveGuard {
    std::shared_ptr<AudioCallbackState> s;
    ~ActiveGuard() {
      std::lock_guard<std::mutex> lock(s->mutex);
      if (s->active_callbacks > 0 && --s->active_callbacks == 0) {
        s->callback_done_cv.notify_all();
      }
    }
  } active_guard{state};

  CMAudioFormatDescriptionRef formatDesc =
      CMSampleBufferGetFormatDescription(sampleBuffer);
  if (!formatDesc) return;
  const AudioStreamBasicDescription* asbd =
      CMAudioFormatDescriptionGetStreamBasicDescription(formatDesc);
  if (!asbd || asbd->mChannelsPerFrame == 0) return;

  constexpr size_t kStackBuffers = 8;
  constexpr size_t kStackAblBytes =
      offsetof(AudioBufferList, mBuffers) + kStackBuffers * sizeof(AudioBuffer);
  alignas(AudioBufferList) uint8_t stack_abl[kStackAblBytes];
  std::vector<uint8_t> heap_abl;
  AudioBufferList* abl = reinterpret_cast<AudioBufferList*>(stack_abl);
  size_t abl_size_needed = 0;
  CMBlockBufferRef retained_block = nullptr;
  OSStatus status = CMSampleBufferGetAudioBufferListWithRetainedBlockBuffer(
      sampleBuffer, &abl_size_needed, abl, kStackAblBytes, kCFAllocatorDefault,
      kCFAllocatorDefault,
      kCMSampleBufferFlag_AudioBufferList_Assure16ByteAlignment, &retained_block);
  if (status == kCMSampleBufferError_ArrayTooSmall &&
      abl_size_needed > kStackAblBytes) {
    heap_abl.resize(abl_size_needed);
    abl = reinterpret_cast<AudioBufferList*>(heap_abl.data());
    status = CMSampleBufferGetAudioBufferListWithRetainedBlockBuffer(
        sampleBuffer, &abl_size_needed, abl, heap_abl.size(),
        kCFAllocatorDefault, kCFAllocatorDefault,
        kCMSampleBufferFlag_AudioBufferList_Assure16ByteAlignment,
        &retained_block);
  }
  if (status != noErr) {
    if (retained_block) CFRelease(retained_block);
    return;
  }
  struct BlockReleaseGuard {
    CMBlockBufferRef ref;
    ~BlockReleaseGuard() {
      if (ref) CFRelease(ref);
    }
  } block_guard{retained_block};

  auto& carry = state->frame_carry;
  AppendStereoPcm16(abl, *asbd, carry);

  // 10 ms stereo frames: 480 frames x 2 channels = 960 shorts = 1920 bytes.
  // Fan-out executes outside state->mutex so Stop() never blocks behind
  // capture locking while still draining active_callbacks before returning.
  constexpr size_t kFrameSamples = 480 * 2;
  constexpr size_t kFrameBytes = kFrameSamples * sizeof(short);
  size_t read_pos = 0;
  while (carry.size() - read_pos >= kFrameSamples) {
    if (!state->running.load(std::memory_order_acquire)) break;
    callback(reinterpret_cast<unsigned char*>(carry.data() + read_pos),
             kFrameBytes, "audio");
    read_pos += kFrameSamples;
  }
  if (read_pos > 0) {
    const size_t remaining = carry.size() - read_pos;
    if (remaining > 0) {
      std::memmove(carry.data(), carry.data() + read_pos,
                   remaining * sizeof(short));
    }
    carry.resize(remaining);
  }
}
@end

namespace crossdesk {
class SpeakerCapturerMacosx::Impl {
 public:
  speaker_data_cb callback;
  SCStream* stream = nil;
  SpeakerCaptureDelegate* delegate = nil;
  dispatch_queue_t queue = nil;
  std::shared_ptr<AudioCallbackState> state;
};

SpeakerCapturerMacosx::SpeakerCapturerMacosx() : impl_(new Impl) {}
SpeakerCapturerMacosx::~SpeakerCapturerMacosx() {
  Destroy();
  delete impl_;
}

int SpeakerCapturerMacosx::Init(speaker_data_cb cb) {
  impl_->callback = std::move(cb);
  if (!impl_->queue) {
    dispatch_queue_attr_t attr = dispatch_queue_attr_make_with_qos_class(
        DISPATCH_QUEUE_SERIAL, QOS_CLASS_USER_INITIATED, 0);
    impl_->queue = dispatch_queue_create("SpeakerAudio.Queue", attr);
  }
  return 0;
}

int SpeakerCapturerMacosx::Start() {
  @autoreleasepool {
    if (!impl_->callback) return -1;
    if (IsRunning()) return 0;
    if (Stop() != 0) return -1;

    // A cached SCDisplay becomes invalid after hotplug, sleep or a display
    // reconfiguration. Obtain a fresh snapshot on every start/reconnection.
    const auto enumeration_started = std::chrono::steady_clock::now();
    auto content_reply = std::make_shared<CaptureReply<ContentReply>>();
    [SCShareableContent
        getShareableContentWithCompletionHandler:^(SCShareableContent* content, NSError* error) {
          content_reply->Complete({content, error});
        }];
    ContentReply content;
    if (!content_reply->Wait(content, kEnumerationTimeout)) {
      LOG_ERROR("Timed out refreshing system audio capture displays");
      return -1;
    }
    if (content.error || !content.content) {
      LOG_ERROR("Failed to refresh system audio capture displays: {}",
                NSErrorToString(content.error));
      return -1;
    }
    SCDisplay* display = nil;
    const auto main_id = CGMainDisplayID();
    for (SCDisplay* candidate in content.content.displays) {
      if (candidate.displayID == main_id) {
        display = candidate;
        break;
      }
    }
    if (!display) display = content.content.displays.firstObject;
    if (!display) {
      LOG_ERROR("No display available for system audio capture");
      return -1;
    }
    const auto enumeration_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - enumeration_started).count();
    LOG_INFO("Starting system audio capture with current display {} (enumeration took {} ms)",
             display.displayID, enumeration_ms);

    SCStreamConfiguration* config = [[SCStreamConfiguration alloc] init];
    // Minimize the video side of this audio-only SCStream. ScreenCaptureKit
    // defaults width/height to the display's full Retina resolution,
    // minimumFrameInterval to uncapped native refresh (120Hz ProMotion),
    // queueDepth to 8, and showsCursor to YES — causing WindowServer/replayd
    // to composite and discard a second full-resolution 120Hz desktop stream
    // alongside ScreenCapturerSckImpl and visibly stutter the host cursor.
    config.width = 2;
    config.height = 2;
    config.minimumFrameInterval = CMTimeMake(1, 1);
    config.queueDepth = 1;
    config.showsCursor = NO;
    config.scalesToFit = NO;
    config.capturesAudio = YES;
    config.sampleRate = 48000;
    // Stereo capture: desktop audio is overwhelmingly stereo content, and
    // the encoder negotiates per-peer mono downmix internally, so one
    // capture feeds mixed mono/stereo sessions without reconfiguration.
    config.channelCount = 2;
    SCContentFilter* filter = [[SCContentFilter alloc] initWithDisplay:display
                                                      excludingWindows:@[]];
    impl_->state = std::make_shared<AudioCallbackState>();
    impl_->state->callback = impl_->callback;
    impl_->delegate = [[SpeakerCaptureDelegate alloc] initWithState:impl_->state];
    impl_->stream = [[SCStream alloc] initWithFilter:filter
                                       configuration:config
                                            delegate:impl_->delegate];
    NSError* output_error = nil;
    if (!impl_->stream || ![impl_->stream addStreamOutput:impl_->delegate
                                                     type:SCStreamOutputTypeAudio
                                       sampleHandlerQueue:impl_->queue
                                                    error:&output_error]) {
      LOG_ERROR("Failed to attach system audio output: {}", NSErrorToString(output_error));
      Stop();
      return -1;
    }
    // Register a no-op screen output so replayd does not emit repeated
    // "stream output NOT found. Dropping frame" errors for the 1Hz 2x2 dummy
    // video surface; SpeakerCaptureDelegate immediately ignores non-audio
    // sample buffers.
    [impl_->stream addStreamOutput:impl_->delegate
                              type:SCStreamOutputTypeScreen
                sampleHandlerQueue:impl_->queue
                             error:nil];

    auto start_reply = std::make_shared<CaptureReply<StreamReply>>();
    SCStream* stream = impl_->stream;
    impl_->state->running = true;
    [stream startCaptureWithCompletionHandler:^(NSError* error) {
      if (!start_reply->Complete({error}) && !error) {
        [stream stopCaptureWithCompletionHandler:nil];
      }
    }];
    StreamReply started;
    if (!start_reply->Wait(started)) {
      LOG_ERROR("Timed out starting system audio capture");
      Stop();
      return -1;
    }
    if (started.error || !impl_->state->running) {
      LOG_ERROR("Failed to start system audio capture: {}", NSErrorToString(started.error));
      Stop();
      return -1;
    }
    const auto start_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - enumeration_started).count();
    LOG_INFO("System audio stream start completed in {} ms", start_ms);
    return 0;
  }
}

int SpeakerCapturerMacosx::Stop() {
  @autoreleasepool {
    if (auto state = std::exchange(impl_->state, {})) {
      std::unique_lock<std::mutex> lock(state->mutex);
      state->running.store(false, std::memory_order_release);
      state->callback = nullptr;
      state->callback_done_cv.wait(
          lock, [&] { return state->active_callbacks == 0; });
    }
    SCStream* stream = impl_->stream;
    impl_->stream = nil;
    impl_->delegate = nil;
    if (!stream) return 0;
    auto stop_reply = std::make_shared<CaptureReply<StreamReply>>();
    [stream stopCaptureWithCompletionHandler:^(NSError* error) {
      stop_reply->Complete({error});
    }];
    StreamReply stopped;
    if (!stop_reply->Wait(stopped)) {
      LOG_ERROR("Timed out stopping system audio capture; callbacks revoked");
      return -1;
    }
    // A start failure or daemon restart can leave an already stopped stream.
    // Its references have been discarded, so future starts can recover.
    if (stopped.error) LOG_WARN("System audio stop reply: {}", NSErrorToString(stopped.error));
    return 0;
  }
}

bool SpeakerCapturerMacosx::IsRunning() const { return impl_->state && impl_->state->running; }

int SpeakerCapturerMacosx::Destroy() {
  const int result = Stop();
  impl_->callback = nullptr;
  impl_->queue = nil;
  return result;
}
int SpeakerCapturerMacosx::Pause() { return Stop(); }
int SpeakerCapturerMacosx::Resume() { return Start(); }
}  // namespace crossdesk
