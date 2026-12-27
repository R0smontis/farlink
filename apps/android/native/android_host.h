#pragma once

#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <optional>

#include <libyuv.h>
#include "android_host_gate.h"
#include "android_lan_host.h"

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
    if (!bytes || w < 2 || h < 2 || (w | h) & 1 || w > 1920 || h > 1920 ||
        stride < w * 4 || capacity < int64_t(h - 1) * stride + w * 4) return false;
    std::lock_guard lock(frames_);
    pending_.bytes.resize(w * h * 3 / 2);
    if (libyuv::ABGRToNV12(bytes, stride, pending_.bytes.data(), w,
                           pending_.bytes.data() + w * h, w, w, h)) return false;
    pending_.width = w;
    pending_.height = h;
    queued_ = true;
    return true;
  }

  std::string Password() const { return lan_.Password(); }

  json Tick(MiniRtcPeerPtr* identity, bool allow_control) {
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
    if (!peer.lan && (!identity ||
        MiniRtcGetConnectedPeerInstance(identity, peer.label.c_str()) != peer.token))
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
    if (state.watch && controlling_) {
      update["control"] = controlling_ = false;
    }

    // Receipt of a frame is the grant. Nothing sends, admits, or accepts
    // input while the consent/MediaProjection dialogs are on screen.
    bool fresh = false;
    {
      std::lock_guard lock(frames_);
      if (queued_) {
        std::swap(current_, pending_);
        fresh = true;
        queued_ = false;
      }
    }
    if (current_.bytes.empty()) return update;
    if (!admitted_) {
      if (!peer.lan && MiniRtcAdmitPeerInstance(identity, peer.label.c_str(), peer.token))
        return {{"end", "closed"}};
      admitted_ = true;
    }
    // A static Android screen may yield a single ImageReader frame. Keep
    // the encoder fed for its initial key frame and later recovery requests.
    if (fresh || now >= repeat_) {
      bool sent = false;
      auto submit = [&](MiniRtcPeerPtr* rtc, const std::string& id) {
        sent = Submit(rtc, id);
      };
      if (peer.lan) {
        if (!lan_.WithPeer(peer.token, submit)) return {{"end", "closed"}};
      } else {
        submit(identity, peer.label);
      }
      if (!sent) {
        if (++failures_ >= 30) return {{"end", "encoder"}};
      } else {
        failures_ = 0;
        if (!streaming_) {
          streaming_ = true;
          update["control"] = controlling_ = gate->OpenInput(allow_control);
        }
      }
      repeat_ = now + std::chrono::milliseconds(sent && now - *arrival_ > std::chrono::seconds(2) ? 250 : 40);
    }
    if (!allow_control && controlling_) {
      update["control"] = controlling_ = gate->OpenInput(false);
    }
    if (controlling_) {
      for (const auto& e : state.events)
        update["input"].push_back({e.flag, e.x, e.y, e.value});
    }
    return update;
  }

  const std::shared_ptr<Gate> gate = std::make_shared<Gate>();

 private:
  bool Submit(MiniRtcPeerPtr* rtc, const std::string& id) {
    const int w = current_.width, h = current_.height;
    if (w != width_ || h != height_) {
      auto info = MakeHostInformation(name_, {{"Android", 0, 0, w, h}}, false,
                                      version_, HostPlatform::Android);
      std::snprintf(info.i.capture_method, sizeof(info.i.capture_method), "MediaProjection");
      auto message = info.to_json();
      FreeRemoteAction(info);
      if (MiniRtcSendReliableDataFrameToPeer(rtc, message.data(), message.size(),
            kControlStream, id.data(), id.size()) != 0) return false;
      width_ = w;
      height_ = h;
    }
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
  Clock::time_point check_address_{}, repeat_{};
  std::optional<Clock::time_point> arrival_;
  std::mutex frames_;
  Picture pending_, current_;
  int width_ = 0, height_ = 0, failures_ = 0;
  bool queued_ = false, prompted_ = false, admitted_ = false;
  bool streaming_ = false, controlling_ = false;
  LanHost lan_;
};
}  // namespace crossdesk::android_host
