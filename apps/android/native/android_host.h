#pragma once

#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <optional>

#include <libyuv.h>
#include "android_host_gate.h"
#include "android_lan_host.h"
#include "android_surface_frames.h"

namespace crossdesk::android_host {

// Owned and pumped by NativeSession.RTC. Only Queue runs on the projection
// worker; the camera's buffer is never retained beyond that callback.
class Host {
  using Clock = std::chrono::steady_clock;
  using json = nlohmann::json;
  struct Picture {
    int width = 0, height = 0;
    std::vector<uint8_t> bytes;
  };

 public:
  Host(const std::string& directory, std::string name, std::string version)
      : name_(std::move(name)), version_(std::move(version)),
        lan_(directory, name_,
             [this](uint64_t token, const std::string& label) {
               if (!gate->Connect(true, token, label)) lan_.Disconnect(token);
             },
             [g = gate](uint64_t token) { g->Closed(true, token); },
             [g = gate](uint64_t token, auto stream, auto data) {
               g->Receive(true, token, stream, data);
             }) {}

  bool AnnounceStop(MiniRtcPeerPtr* identity) {
    const auto peer = gate->BeginLocalStop();
    if (!streaming_ || !peer.token) return false;
    static constexpr char notice[] = R"({"type":"host_disconnect"})";
    if (peer.lan) {
      bool sent = false;
      lan_.WithPeer(peer.token, [&](MiniRtcPeerPtr* rtc, const std::string& id) {
        sent = MiniRtcSendReliableDataFrameToPeer(rtc, notice, sizeof(notice) - 1,
            kControlStream, id.data(), id.size()) == 0;
      });
      return sent;
    }
    // Match the exact admitted instance, even on a rapid reconnect by ID.
    return identity && MiniRtcSendPeerAdmissionData(identity, peer.label.c_str(), peer.token,
        notice, sizeof(notice) - 1, kControlStream, true) == 0;
  }

  void Stop(MiniRtcPeerPtr* identity) {
    const auto peer = gate->Stop();
    if (peer.lan) lan_.Disconnect(peer.token);
    else if (peer.token && identity)
      MiniRtcDisconnectPeerInstance(identity, peer.label.c_str(), peer.token);
  }

  bool Queue(const uint8_t* bytes, int64_t capacity, int w, int h, int stride) {
    if (!bytes || !ValidProjectionFrame(capacity, w, h, stride)) return false;
    surface.Clear();
    // The projection worker is the only producer. Never hold up the RTC
    // input pump for an entire high-resolution RGBA conversion.
    writing_.bytes.resize(w * h * 3 / 2);
    if (libyuv::ABGRToNV12(bytes, stride, writing_.bytes.data(), w,
                           writing_.bytes.data() + w * h, w, w, h)) return false;
    writing_.width = w;
    writing_.height = h;
    std::lock_guard lock(frames_);
    std::swap(writing_, pending_);
    queued_ = true;
    return true;
  }

  SurfaceFrames surface;

  std::string Password() const { return lan_.Password(); }

  void Configured(uint32_t request_id, int fps) {
    if (!configuring_ || configuring_->request_id != request_id ||
        (!IsValidVideoFrameRate(fps) || fps > 120)) return;
    configuring_->frame_rate = fps;
    configured_ = true;
  }

  json Tick(MiniRtcPeerPtr* identity, bool allow_control, bool video_only = false) {
    if (video_only) {
      if (!surface_active_ || !streaming_) return {};
      const auto peer = gate->StreamingPeer();
      if (!peer.token || !Connected(peer, identity)) return {{"end", "closed"}};
      if (auto frame = surface.TakeDue()) {
        const int result = SendPicture(peer, identity, &*frame);
        if (result == kClosed) return {{"end", "closed"}};
        if (result < 0 && failures_ >= 30) return {{"end", "encoder"}};
      }
      return {};
    }
    lan_.Tick();
    const auto now = Clock::now();
    json update;
    if (now >= check_address_) {
      check_address_ = now + std::chrono::seconds(1);
      const auto address = lan_.Endpoint();
      if (address != address_) update["lan"] = address_ = address;
    }
    auto state = gate->Take();
    if (state.closed) return {{"end", "closed"}};
    const auto& peer = state.peer;
    if (!peer.token) return update;
    if (!arrival_) arrival_ = now;
    if (!Connected(peer, identity))
      return {{"end", "closed"}};
    if (!state.ready) {
      if (now - *arrival_ > std::chrono::seconds(10)) return {{"end", "handshake"}};
      return update;
    }
    if (!prompted_) {
      prompted_ = true;
      update["peer"] = peer.label;
      update["watch"] = state.watch;
    }
    if (state.watch && !watch_reported_) {
      watch_reported_ = true;
      update["watch"] = true;
    }
    if (state.watch && controlling_) {
      update["control"] = controlling_ = false;
    }
    // Ack suspension on the RTC thread before Android offers a local resume.
    // Never forward a batch taken on the other side of a permission change.
    if (streaming_ && !state.watch && allow_control != controlling_) {
      update["control"] = controlling_ = gate->OpenInput(allow_control);
      state.events.clear();
    }

    // Only verified, locally approved captures reach these queues. Admit
    // exclusively this peer and open input after the first successful send.
    bool fresh = false;
    {
      std::lock_guard lock(frames_);
      if (queued_) {
        std::swap(current_, pending_);
        fresh = true;
        queued_ = false;
      }
    }
    auto encoded = surface.TakeDue();
    if (encoded) {
      surface_active_ = true;
      current_ = {};
    } else if (fresh) {
      surface_active_ = false;
    }
    if (!surface_active_ && current_.bytes.empty()) return update;
    if (!admitted_) {
      if (!peer.lan && MiniRtcAdmitPeerInstance(identity, peer.label.c_str(), peer.token))
        return {{"end", "closed"}};
      admitted_ = true;
    }
    if (state.video) requested_ = state.video;
    if (configuring_ && (configured_ || now >= settings_deadline_)) {
      auto acknowledge = [&](MiniRtcPeerPtr* rtc, const std::string& id) {
        RemoteAction reply{};
        reply.type = video_settings_status;
        reply.vs = *configuring_;
        reply.vs.preference = static_cast<int>(MiniRtcVideoDegradationPreference::MaintainResolution);
        reply.vs.adaptive_resolution = static_cast<uint8_t>(VideoAdaptiveResolutionMode::kDisabled);
        // MediaProjection has already scaled the image. Applying a second
        // 16:9 pixel budget here would shrink portrait sources again.
        reply.vs.accepted = configured_ && MiniRtcUpdateVideoSettings(rtc, id.data(), id.size(),
            MiniRtcVideoQualityHigh, reply.vs.frame_rate,
            MiniRtcVideoDegradationPreference::MaintainResolution) == 0;
        if (reply.vs.accepted) rtc_fps_ = reply.vs.frame_rate;
        const auto message = reply.to_json();
        MiniRtcSendReliableDataFrameToPeer(rtc, message.data(), message.size(),
            kControlStream, id.data(), id.size());
      };
      if (peer.lan) lan_.WithPeer(peer.token, acknowledge);
      else acknowledge(identity, peer.label);
      configuring_.reset();
      configured_ = false;
    }
    // Coalesce fast menu changes. There can only be one surface resize
    // outstanding and its acknowledgement belongs to the same host instance.
    if (requested_ && !configuring_ && now >= next_change_) {
      configuring_ = requested_;
      requested_.reset();
      update["video"] = {configuring_->quality, configuring_->frame_rate, configuring_->request_id};
      next_change_ = now + std::chrono::milliseconds(250);
      settings_deadline_ = now + std::chrono::seconds(2);
    }
    // Only raw pictures may be resubmitted on an idle desktop. A Surface
    // encoder produces a fresh access unit when a static refresh is needed.
    if (surface_active_ ? encoded.has_value() : (fresh || now >= repeat_)) {
      const int result = SendPicture(peer, identity, encoded ? &*encoded : nullptr);
      if (result == kClosed) return {{"end", "closed"}};
      if (result < 0 && failures_ >= 30) return {{"end", "encoder"}};
      if (result == 0 && !streaming_) {
        streaming_ = true;
        update["control"] = controlling_ = gate->OpenInput(allow_control);
      }
      repeat_ = now + std::chrono::milliseconds(result == 0 && now - *arrival_ > std::chrono::seconds(2) ? 250 : 40);
    }
    if (controlling_) {
      for (const auto& e : state.events)
        update["input"].push_back({e.flag, e.x, e.y, e.value});
    }
    return update;
  }

  const std::shared_ptr<Gate> gate = std::make_shared<Gate>();

  int NextTickUs() {
    // If a UI delivery is still approving the stream, the video-only
    // tick cannot consume a picture yet. Do not spin on a zero deadline.
    const int delay = streaming_ && surface_active_ ? surface.NextDelayUs() : -1;
    return delay < 0 ? 10000 : delay;
  }

 private:
  static bool Connected(const Gate::Peer& peer, MiniRtcPeerPtr* identity) {
    return peer.lan || (identity &&
        MiniRtcGetConnectedPeerInstance(identity, peer.label.c_str()) == peer.token);
  }

  // One submission on the RTC thread. A positive result is temporary
  // backpressure or keyframe recovery, not an encoder failure.
  static constexpr int kClosed = -2;
  int SendPicture(const Gate::Peer& peer, MiniRtcPeerPtr* identity,
                  const SurfaceFrames::Frame* encoded) {
    int status = -1;
    auto submit = [&](MiniRtcPeerPtr* rtc, const std::string& id) {
      if (!encoded) {
        status = Submit(rtc, id) ? 0 : -1;
        return;
      }
      const auto& frame = *encoded;
      if (!Information(rtc, id, frame.width, frame.height, frame.enhanced ? "Shizuku Surface" :
                       "MediaProjection Surface", frame.enhanced)) {
        surface.Feedback(frame.generation, 0, true);
        return;
      }
      if (rtc_fps_ != frame.fps && MiniRtcUpdateVideoSettings(rtc, id.data(), id.size(),
              MiniRtcVideoQualityHigh, frame.fps,
              MiniRtcVideoDegradationPreference::MaintainResolution) == 0)
        rtc_fps_ = frame.fps;
      MiniRtcEncodedH264 packet{frame.bytes.data(), frame.bytes.size(),
          static_cast<uint32_t>(frame.width), static_cast<uint32_t>(frame.height),
          frame.captured_us, frame.idr};
      MiniRtcEncoderFeedback feedback{};
      const int result = MiniRtcSendEncodedH264ToPeer(rtc, &packet, display_.c_str(),
          id.data(), id.size(), &feedback);
      surface.Feedback(frame.generation, feedback.target_bitrate_bps,
                       feedback.request_idr || result < 0);
      status = result < 0 ? -1 : result;
    };
    if (peer.lan) {
      if (!lan_.WithPeer(peer.token, submit)) return kClosed;
    } else {
      submit(identity, peer.label);
    }
    if (status == 0) failures_ = 0;
    if (status < 0) ++failures_;
    return status;
  }

  bool Information(MiniRtcPeerPtr* rtc, const std::string& id, int w, int h,
                   const char* method, bool high_fps) {
    if (w != width_ || h != height_ || method_ != method) {
      auto info = MakeHostInformation(name_, {{"Android", 0, 0, w, h}}, false,
                                      version_, HostPlatform::Android);
      info.i.supports_video_settings = true;
      info.i.supports_high_fps = high_fps;
      std::snprintf(info.i.capture_method, sizeof(info.i.capture_method), "%s", method);
      auto message = info.to_json();
      FreeRemoteAction(info);
      if (MiniRtcSendReliableDataFrameToPeer(rtc, message.data(), message.size(),
            kControlStream, id.data(), id.size()) != 0) return false;
      width_ = w;
      height_ = h;
      method_ = method;
    }
    return true;
  }

  bool Submit(MiniRtcPeerPtr* rtc, const std::string& id) {
    const int w = current_.width, h = current_.height;
    if (!Information(rtc, id, w, h, "MediaProjection", false)) return false;
    MiniRtcVideoFrame frame{};
    frame.data = reinterpret_cast<const char*>(current_.bytes.data());
    frame.size = current_.bytes.size();
    frame.width = w;
    frame.height = h;
    frame.captured_timestamp = MiniRtcGetSystemTimeMicros(rtc);
    return MiniRtcSendVideoFrameToPeer(rtc, &frame, display_.c_str(), id.data(), id.size()) == 0;
  }

  std::string name_, version_, address_;
  const std::string display_ = MakeDisplayStreamId(0);
  Clock::time_point check_address_{}, repeat_{}, next_change_{}, settings_deadline_{};
  std::optional<VideoSettings> requested_, configuring_;
  bool configured_ = false;
  std::optional<Clock::time_point> arrival_;
  std::mutex frames_;
  Picture writing_, pending_, current_;
  std::string method_;
  int width_ = 0, height_ = 0, failures_ = 0, rtc_fps_ = 60;
  bool surface_active_ = false;
  bool queued_ = false, prompted_ = false, admitted_ = false;
  bool streaming_ = false, controlling_ = false, watch_reported_ = false;
  LanHost lan_;
};
}  // namespace crossdesk::android_host
