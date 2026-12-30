#pragma once

#include <cmath>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>
#include "remote_action.h"
#include "preview_subscription.h"
#include "stream_names.h"

namespace crossdesk::android_host {

// NV12 requires even dimensions. Cap the pixel budget in both orientations
// and check the last *visible* row before allocating or reading the image.
inline bool ValidProjectionFrame(int64_t capacity, int w, int h, int stride) {
  return w >= 2 && h >= 2 && w <= 3840 && h <= 3840 && (w <= 2160 || h <= 2160) &&
         !((w | h) & 1) && stride >= w * 4 && stride <= 65536 &&
         capacity >= int64_t(h - 1) * stride + w * 4;
}

// A single request occupies one explicit wait. Never transfer the grant to
// another peer, even if its public device ID is identical after a reconnect.
class Gate {
 public:
  struct Peer {
    bool lan = false;
    uint64_t token = 0;
    std::string label;
  };
  struct Input {
    int flag;
    float x, y;
    int value;
    std::string text{};
  };
  struct VideoRequest : VideoSettings {
    int version = 0, width = 0, height = 0, bitrate = 0;
    bool paused = false;
  };
  struct State {
    Peer peer;
    bool ready = false, watch = false, closed = false;
    std::vector<Input> events;
    std::optional<VideoRequest> video;
  };

  bool Connect(bool lan, uint64_t token, const std::string& label) {
    if (!token || label.empty() || label.size() > 160 ||
        label.find_first_of("@\r\n") != std::string::npos ||
        label.find('\0') != std::string::npos) return false;
    std::lock_guard lock(mutex_);
    if (state_.closed) return false;
    if (state_.peer.token) return Match(lan, token) && state_.peer.label == label;
    state_.peer = {lan, token, label};
    return true;
  }

  void Closed(bool lan, uint64_t token) {
    std::lock_guard lock(mutex_);
    if (Match(lan, token)) CloseLocked();
  }
  Peer Stop() {
    std::lock_guard lock(mutex_);
    CloseLocked();
    return state_.peer;
  }
  // Seal the invitation before sending the last control packet. A remote
  // close, a failed handshake and a repeated stop have nobody to notify.
  Peer BeginLocalStop() {
    std::lock_guard lock(mutex_);
    const bool notify = state_.ready && !state_.closed;
    CloseLocked();
    return notify ? state_.peer : Peer{};
  }
  State Take() {
    std::lock_guard lock(mutex_);
    State copy{state_.peer, state_.ready, state_.watch, state_.closed, {}, state_.video};
    state_.video.reset();
    copy.events.swap(state_.events);
    return copy;
  }
  // Video can continue while the Activity processes the preceding event.
  // Do not drain input, advance permissions or admit a peer from that path.
  Peer StreamingPeer() {
    std::lock_guard lock(mutex_);
    return streaming_ && state_.ready && !state_.closed ? state_.peer : Peer{};
  }
  // Audio may be shared in view-only mode, but only during a live
  // stream. The controller may mute a locally granted stream, never start capture.
  Peer AudioPeer() {
    std::lock_guard lock(mutex_);
    return streaming_ && state_.ready && !state_.closed && audio_ ? state_.peer : Peer{};
  }
  bool OpenInput(bool allowed) {
    std::lock_guard lock(mutex_);
    // The first frame fixes the maximum permission for this invitation.
    // A later local re-confirmation can only restore a suspended grant.
    if (!state_.ready || state_.closed) return false;
    if (!streaming_) {
      streaming_ = true;
      control_permitted_ = allowed && !state_.watch;
    }
    const bool next = control_permitted_ && allowed && !state_.watch;
    if (!next || next != input_) state_.events.clear();
    input_ = next;
    return input_;
  }
  void Receive(bool lan, uint64_t token, std::string_view stream, std::string_view data) {
    if (data.empty() || data.size() > 128 * 1024) return;
    const bool control = stream == kControlStream;
    const bool keys = stream == kKeyboardStream;
    if (!control && (data.size() > (keys ? kMaxTextInputBytes * 6 + 128 : 2048) ||
        (stream != kDataStream && stream != kKeyboardStream && stream != kMouseStream))) return;
    std::lock_guard lock(mutex_);
    if (!Match(lan, token) || state_.closed || (!control && !input_)) return;
    if (control) {
      using nlohmann::json;
      // Do not accept power, files, clipboard, shell or any other desktop
      // command on this endpoint. Read only session intent and video settings.
      const auto msg = json::parse(data.begin(), data.end(), nullptr, false);
      if (!msg.is_object()) return;
      const auto type = msg.find("type");
      if (type == msg.end()) return;
      if (*type == "session_watch_only" && msg.value("enabled", json{}) == true) {
        state_.watch = true;
        input_ = false;
        state_.events.clear();
      } else if (data.size() <= 128 && type->is_number_integer() &&
                 *type == static_cast<int>(audio_capture) && msg.contains("audio_capture") &&
                 msg["audio_capture"].is_boolean()) {
        audio_ = msg["audio_capture"].get<bool>();
      } else if (streaming_ && data.size() <= 2048 && *type == "deskhub_preview") {
        // Only an already approved, streaming peer may change its demand.
        const auto next = PreviewSubscription::Parse(msg);
        if (!next || (last_subscription_ && !next->IsNewerThan(*last_subscription_) &&
            (next->request_id != last_subscription_->request_id ||
             !next->SameSettings(*last_subscription_)))) return;
        if (msg.value("watch_only", json{}) == true) {
          state_.watch = true;
          input_ = false;
          state_.events.clear();
        }
        last_subscription_ = next;
        audio_ = next->audio;
        VideoRequest request{};
        request.quality = next->quality;
        request.request_id = next->request_id;
        request.frame_rate = next->EffectiveFrameRate();
        request.version = next->version;
        request.width = next->width;
        request.height = next->height;
        request.bitrate = next->max_bitrate_bps.value_or(0);
        request.paused = next->fps == 0;
        state_.video = request;
      } else if (streaming_ && !last_subscription_ && data.size() <= 1024 && type->is_number_integer() &&
                 *type == static_cast<int>(video_settings)) {
        RemoteAction request{};
        if (request.from_json(std::string(data)) && request.type == video_settings) {
          state_.video = VideoRequest{request.vs};
        }
      } else if (*type == static_cast<int>(host_infomation)) {
        const auto info = msg.find("host_info");
        if (info == msg.end() || !info->is_object() ||
            (info->contains("data_only") && (*info)["data_only"] != false)) {
          CloseLocked();
        } else {
          state_.ready = true;
        }
      }
      return;
    }
    // Restrict input decoding to bounded input packets. Do not construct arbitrary
    // RemoteAction variants (file operations, launch commands, etc.) here.
    using nlohmann::json;
    const auto packet = json::parse(data.begin(), data.end(), nullptr, false);
    if (!packet.is_object()) return;
    const auto type = packet.find("type");
    if (type == packet.end() || !type->is_number_integer()) return;
    if (keys && *type == static_cast<int>(text_input)) {
      const auto value = packet.find("text");
      if (value == packet.end() || !value->is_string()) return;
      const auto& text = value->get_ref<const std::string&>();
      if (text.empty() || text.size() > kMaxTextInputBytes ||
          text.find('\0') != std::string::npos) return;
      if (packet.contains("editor") && !Integer(packet, "editor", 1, INT32_MAX)) return;
      Push({-3, 0, 0, packet.value("editor", 0), text});
    } else if (data.size() > 2048) {
      return;
    } else if (*type == static_cast<int>(mouse) && stream != kKeyboardStream) {
      const auto m = packet.find("mouse");
      if (m == packet.end() || !m->is_object() || !Integer(*m, "flag", 0, wheel_horizontal) ||
          !Integer(*m, "s", -12000, 12000)) return;
      const auto x = m->find("x"), y = m->find("y");
      if (x == m->end() || y == m->end() || !x->is_number() || !y->is_number() ||
          *x < 0 || *x > 1 || *y < 0 || *y > 1) return;
      int flag = m->at("flag").get<int>();
      if (stream == kDataStream && flag != move) return;
      if (flag == move && !state_.events.empty() && state_.events.back().flag == move)
        state_.events.pop_back();
      // JSON carries whole notches. Android gesture distances use 120 units per notch.
      int units = flag == wheel_vertical || flag == wheel_horizontal ? m->at("s").get<int>() * 120 : 0;
      Push({flag, x->get<float>(), y->get<float>(), units});
    } else if (*type == static_cast<int>(keyboard) && stream == kKeyboardStream) {
      const auto k = packet.find("keyboard");
      if (k == packet.end() || !k->is_object() || !Integer(*k, "flag", key_down, key_up) ||
          !Integer(*k, "key_value", 0, 255)) return;
      Push({k->at("flag") == key_down ? -1 : -2, 0, 0, k->at("key_value").get<int>()});
    }
  }

 private:
  static bool Integer(const nlohmann::json& input, const char* key, int min, int max) {
    const auto it = input.find(key);
    return it != input.end() && it->is_number_integer() &&
           it->get<double>() >= min && it->get<double>() <= max;
  }
  void Push(Input event) {
    // Losing a button up could leave an active gesture. End instead.
    if (state_.events.size() == 128) CloseLocked();
    else state_.events.push_back(event);
  }
  void CloseLocked() {
    state_.closed = true;
    streaming_ = false;
    state_.video.reset();
    input_ = false;
    state_.events.clear();
  }
  bool Match(bool lan, uint64_t token) const {
    return token && state_.peer.lan == lan && state_.peer.token == token;
  }
  std::mutex mutex_;
  State state_;
  std::optional<PreviewSubscription> last_subscription_;
  bool input_ = false, audio_ = true;
  bool control_permitted_ = false;
  bool streaming_ = false;
};
}  // namespace crossdesk::android_host
