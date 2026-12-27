#pragma once

#include <cmath>
#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>
#include "remote_action.h"
#include "stream_names.h"

namespace crossdesk::android_host {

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
  };
  struct State {
    Peer peer;
    bool ready = false, watch = false, closed = false;
    std::vector<Input> events;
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
    State copy{state_.peer, state_.ready, state_.watch, state_.closed, {}};
    copy.events.swap(state_.events);
    return copy;
  }
  bool OpenInput(bool allowed) {
    std::lock_guard lock(mutex_);
    input_ = allowed && state_.ready && !state_.watch && !state_.closed;
    return input_;
  }
  void Receive(bool lan, uint64_t token, std::string_view stream, std::string_view data) {
    if (data.empty() || data.size() > 128 * 1024) return;
    const bool control = stream == kControlStream;
    if (!control && (data.size() > 2048 ||
        (stream != kDataStream && stream != kKeyboardStream && stream != kMouseStream))) return;
    std::lock_guard lock(mutex_);
    if (!Match(lan, token) || state_.closed || (!control && !input_)) return;
    if (control) {
      using nlohmann::json;
      // Do not accept power, files, clipboard, shell or any other desktop
      // command on this endpoint. Only read the controller's session intent.
      const auto msg = json::parse(data.begin(), data.end(), nullptr, false);
      if (!msg.is_object()) return;
      const auto type = msg.find("type");
      if (type == msg.end()) return;
      if (*type == "session_watch_only" && msg.value("enabled", json{}) == true) {
        state_.watch = true;
        input_ = false;
        state_.events.clear();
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
    // Restrict input decoding to two bounded packets. Do not construct arbitrary
    // RemoteAction variants (file operations, launch commands, etc.) here.
    using nlohmann::json;
    const auto packet = json::parse(data.begin(), data.end(), nullptr, false);
    if (!packet.is_object()) return;
    const auto type = packet.find("type");
    if (type == packet.end() || !type->is_number_integer()) return;
    if (*type == static_cast<int>(mouse) && stream != kKeyboardStream) {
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
    input_ = false;
    state_.events.clear();
  }
  bool Match(bool lan, uint64_t token) const {
    return token && state_.peer.lan == lan && state_.peer.token == token;
  }
  std::mutex mutex_;
  State state_;
  bool input_ = false;
};
}  // namespace crossdesk::android_host
