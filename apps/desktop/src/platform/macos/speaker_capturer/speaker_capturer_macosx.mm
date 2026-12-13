#import <AudioToolbox/AudioToolbox.h>
#import <Foundation/Foundation.h>
#import <ScreenCaptureKit/ScreenCaptureKit.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstring>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

#include "rd_log.h"
#include "speaker_capturer_macosx.h"

namespace {
// Audio and video enumerate together on connect. Healthy requests can take
// about 900 ms when replayd serializes the two queries. Leave headroom but
// bound dead requests so the capture controller can retry.
constexpr auto kEnumerationTimeout = std::chrono::milliseconds(1500);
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

// ScreenCaptureKit can deliver multiple 10 ms periods per buffer. Keep the
// converter and any partial period on the serial output queue. Core Audio
// handles the ASBD's actual packing, endianness, channel layout and rate.
class StereoPcm16 {
 public:
  StereoPcm16() = default;
  StereoPcm16(const StereoPcm16&) = delete;
  StereoPcm16& operator=(const StereoPcm16&) = delete;
  ~StereoPcm16() {
    if (converter_) AudioConverterDispose(converter_);
  }

  template <class Emit>
  OSStatus AppendStereoPcm16(const AudioBufferList& buffers,
                            const AudioStreamBasicDescription& format,
                            UInt32 frames, Emit emit) {
    if (format.mFormatID != kAudioFormatLinearPCM ||
        format.mFramesPerPacket != 1 || !format.mBytesPerFrame ||
        !format.mChannelsPerFrame || !frames)
      return kAudioConverterErr_FormatNotSupported;
    const bool planar = format.mFormatFlags & kAudioFormatFlagIsNonInterleaved;
    if (buffers.mNumberBuffers != (planar ? format.mChannelsPerFrame : 1))
      return kAudioConverterErr_InvalidInputSize;
    for (UInt32 i = 0; i < buffers.mNumberBuffers; ++i) {
      const auto& buffer = buffers.mBuffers[i];
      if (!buffer.mData || buffer.mDataByteSize / format.mBytesPerFrame < frames)
        return kAudioConverterErr_InvalidInputSize;
    }
    if (!converter_ || std::memcmp(&format, &format_, sizeof(format)) != 0) {
      if (converter_) AudioConverterDispose(converter_);
      converter_ = nullptr;
      pending_ = 0;
      const AudioStreamBasicDescription output{
          48000, kAudioFormatLinearPCM,
          kAudioFormatFlagIsSignedInteger | kAudioFormatFlagIsPacked |
              kAudioFormatFlagsNativeEndian,
          4, 1, 4, 2, 16, 0};
      OSStatus status = AudioConverterNew(&format, &output, &converter_);
      if (status != noErr) return status;
      format_ = format;
    }

    Input input{buffers, frames};
    for (;;) {
      UInt32 count = kFrameSamples - pending_;
      AudioBufferList output{1, {{2, count * 4, frame_ + pending_ * 2}}};
      OSStatus status = AudioConverterFillComplexBuffer(
          converter_, SupplyInput, &input, &count, &output, nullptr);
      if (status != noErr && status != kNeedInput) {
        pending_ = 0;
        AudioConverterReset(converter_);
        return status;
      }
      pending_ += count;
      if (pending_ == kFrameSamples) {
        emit(frame_, sizeof(frame_));
        pending_ = 0;
      }
      if (status == kNeedInput || count == 0) return noErr;
    }
  }

 private:
  static constexpr UInt32 kFrameSamples = 480;
  static constexpr OSStatus kNeedInput = 'wait';
  struct Input {
    const AudioBufferList& buffers;
    UInt32 frames;
  };

  // Supplying zero packets with noErr ends the stream. Report a temporary
  // shortage instead, preserving the resampler state between callbacks.
  static OSStatus SupplyInput(AudioConverterRef, UInt32* packets,
                              AudioBufferList* output,
                              AudioStreamPacketDescription**, void* context) {
    auto& input = *static_cast<Input*>(context);
    *packets = std::exchange(input.frames, 0);
    if (!*packets) return kNeedInput;
    output->mNumberBuffers = input.buffers.mNumberBuffers;
    std::copy_n(input.buffers.mBuffers, output->mNumberBuffers, output->mBuffers);
    return noErr;
  }

  AudioConverterRef converter_ = nullptr;
  AudioStreamBasicDescription format_{};
  int16_t frame_[kFrameSamples * 2];
  UInt32 pending_ = 0;
};

struct AudioCallbackState {
  std::mutex mutex;
  std::condition_variable callback_done_cv;
  crossdesk::SpeakerCapturer::speaker_data_cb callback;
  std::atomic<bool> running{false};
  size_t active_callbacks = 0;
  // A live SCStream continues delivering silent PCM while the desktop is
  // quiet. Monitor complete PCM blocks, never the signal level or video rate.
  using Clock = std::chrono::steady_clock;
  std::atomic<Clock::time_point> last_pcm{};
  StereoPcm16 pcm;
  bool reported_format = false;
  bool reported_signal = false;
  bool reported_error = false;

  void ReportError(const char* operation, OSStatus status) {
    if (reported_error) return;
    reported_error = true;
    SPDLOG_LOGGER_WARN(crossdesk::get_logger(), "System audio {} failed: {}",
                       operation, status);
  }
};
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
  {
    std::lock_guard<std::mutex> lock(state->mutex);
    if (!state->callback || !state->running.load(std::memory_order_acquire)) {
      return;
    }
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

  if (!sampleBuffer || !CMSampleBufferIsValid(sampleBuffer)) return;
  const CMItemCount samples = CMSampleBufferGetNumSamples(sampleBuffer);
  if (samples <= 0 || samples > UINT32_MAX) return;  // Skip empty markers.
  if (!CMSampleBufferDataIsReady(sampleBuffer)) {
    OSStatus status = CMSampleBufferMakeDataReady(sampleBuffer);
    if (status != noErr) {
      state->ReportError("buffer preparation", status);
      return;
    }
  }
  const auto format = CMSampleBufferGetFormatDescription(sampleBuffer);
  const auto* asbd = format ? CMAudioFormatDescriptionGetStreamBasicDescription(format)
                            : nullptr;
  if (!asbd) {
    state->ReportError("stream format", kCMSampleBufferError_InvalidMediaFormat);
    return;
  }

  // CoreMedia can return kCMSampleBufferError_ArrayTooSmall even for an
  // oversized list. Pass the exact size, including for interleaved stereo
  // (one AudioBuffer) and planar stereo (two AudioBuffers).
  constexpr size_t kStereoAblBytes =
      offsetof(AudioBufferList, mBuffers) + 2 * sizeof(AudioBuffer);
  alignas(AudioBufferList) uint8_t stack_abl[kStereoAblBytes];
  size_t abl_bytes = 0;
  OSStatus status = CMSampleBufferGetAudioBufferListWithRetainedBlockBuffer(
      sampleBuffer, &abl_bytes, nullptr, 0, nullptr, nullptr, 0, nullptr);
  if (status != noErr || abl_bytes < sizeof(AudioBufferList)) {
    state->ReportError("buffer sizing", status != noErr ? status : kCMSampleBufferError_InvalidSampleData);
    return;
  }
  std::vector<uint8_t> heap_abl;
  if (abl_bytes > sizeof(stack_abl)) heap_abl.resize(abl_bytes);
  auto* abl = reinterpret_cast<AudioBufferList*>(
      heap_abl.empty() ? stack_abl : heap_abl.data());
  CMBlockBufferRef retained_block = nullptr;
  status = CMSampleBufferGetAudioBufferListWithRetainedBlockBuffer(
      sampleBuffer, nullptr, abl, abl_bytes, nullptr, nullptr,
      kCMSampleBufferFlag_AudioBufferList_Assure16ByteAlignment, &retained_block);
  if (status == noErr) {
    status = state->pcm.AppendStereoPcm16(*abl, *asbd, static_cast<UInt32>(samples),
        [&](int16_t* frame, size_t bytes) {
          if (!state->running.load(std::memory_order_acquire)) return;
          state->last_pcm = AudioCallbackState::Clock::now();
          if (!state->reported_format) {
            state->reported_format = true;
            SPDLOG_LOGGER_INFO(crossdesk::get_logger(),
                "System audio PCM ready: rate={}, channels={}, bits={}, flags={}, buffers={}",
                asbd->mSampleRate, asbd->mChannelsPerFrame, asbd->mBitsPerChannel,
                asbd->mFormatFlags, abl->mNumberBuffers);
          }
          if (!state->reported_signal &&
              std::any_of(frame, frame + bytes / sizeof(*frame),
                          [](int16_t sample) { return sample < -1 || sample > 1; })) {
            state->reported_signal = true;
            SPDLOG_LOGGER_INFO(crossdesk::get_logger(), "System audio signal detected");
          }
          state->callback(reinterpret_cast<unsigned char*>(frame), bytes, "audio");
        });
    if (status != noErr) state->ReportError("PCM conversion", status);
  } else {
    state->ReportError("buffer extraction", status);
  }
  if (retained_block) CFRelease(retained_block);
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
    [SCShareableContent getShareableContentExcludingDesktopWindows:YES
        onScreenWindowsOnly:YES
        completionHandler:^(SCShareableContent* content, NSError* error) {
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
    // Keep the discard-only video output tiny and infrequent to avoid a
    // second high-resolution desktop composite alongside the video stream.
    // ScreenCaptureKit delivers audio on an independent sample clock.
    config.width = 2;
    config.height = 2;
    config.minimumFrameInterval = CMTimeMake(1, 1);
    config.queueDepth = 1;
    config.showsCursor = NO;
    config.scalesToFit = NO;
    config.capturesAudio = YES;
    config.excludesCurrentProcessAudio = NO;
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
    // Give the first audio buffer a full health interval after startup.
    impl_->state->last_pcm = AudioCallbackState::Clock::now();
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
      state->callback_done_cv.wait(
          lock, [&] { return state->active_callbacks == 0; });
      state->callback = nullptr;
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

bool SpeakerCapturerMacosx::IsRunning() const {
  const auto& state = impl_->state;
  if (!state || !state->running) return false;
  // A successful start reply alone does not guarantee audio delivery. Let
  // SpeakerCaptureController replace a stream whose audio queue has stalled.
  if (AudioCallbackState::Clock::now() - state->last_pcm.load() > kCaptureTimeout) {
    LOG_WARN("System audio stream stopped delivering PCM");
    return false;
  }
  return true;
}

int SpeakerCapturerMacosx::Destroy() {
  const int result = Stop();
  impl_->callback = nullptr;
  impl_->queue = nil;
  return result;
}
int SpeakerCapturerMacosx::Pause() { return Stop(); }
int SpeakerCapturerMacosx::Resume() { return Start(); }
}  // namespace crossdesk
