#pragma once

#include <arpa/inet.h>

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <limits>
#include <memory>
#include <mutex>
#include <nlohmann/json.hpp>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

#include "display_stream_id.h"
#include "lan_session_manager.h"
#include "minirtc.h"
#include "rd_log.h"
#include "remote_action.h"
#include "stream_names.h"

namespace crossdesk::android_host {

// One instance per explicit wait for assistance. All calls, including
// destruction, run on the manager thread. Live data arrives on RTC workers.
// An early handshake is replayed on the manager thread after incoming returns.
class LanHost {
  using Manager = lan::SessionManager;
  using SessionPtr = Manager::SessionPtr;
  using Receive =
      std::function<void(uint64_t, std::string_view, std::string_view)>;

 public:
  LanHost(std::string directory, std::string name, bool hevc,
          std::function<void(uint64_t, const std::string&)> incoming,
          std::function<void(uint64_t)> closed, Receive receive)
      : hevc_(hevc), incoming_(std::move(incoming)),
        closed_(std::move(closed)),
        receive_(std::move(receive)),
        manager_(PrivateDirectory(directory), MakeHooks()) {
    // No TCP listener is created until the first Tick. A new identity already
    // has a reset in flight. A legacy password migration must be followed by
    // a real reset, even if it successfully restores the saved credential.
    manager_.SetIncomingEnabled(false);
    manager_.SetDiscoveryHostname(name);
    migrating_ =
        manager_.password_pending() && !manager_.access_password().empty();
    reset_failed_ = false;
    if (!manager_.password_pending()) manager_.ResetPassword();
  }

  ~LanHost() { manager_.Stop(); }

  void Tick() {
    manager_.Tick();
    if (ready_ || manager_.password_pending()) return;
    if (migrating_) {
      migrating_ = false;
      reset_failed_ = false;
      manager_.ResetPassword();
      return;
    }
    // A failed reset leaves the previous verifier and password intact.
    if (reset_failed_ || manager_.access_password().empty()) {
      manager_.Stop();
      return;
    }
    ready_ = true;
    manager_.SetIncomingEnabled(true);
    manager_.Tick();
  }

  std::string Endpoint() const {
    if (!ready_ || !manager_.listening()) return {};
    // Android can report cellular and Wi-Fi together. Prefer a private IPv4
    // address, retaining the manager's IPv4/IPv6 order as a fallback.
    std::string address;
    for (const auto& iface : manager_.interfaces()) {
      if (!manager_.ListenerError(iface.address).empty()) continue;
      if (address.empty()) address = iface.address;
      in_addr ipv4{};
      if (inet_pton(AF_INET, iface.address.c_str(), &ipv4) != 1) continue;
      const auto ip = ntohl(ipv4.s_addr);
      if ((ip >> 16) == 0xc0a8) {  // 192.168/16, common on home Wi-Fi
        address = iface.address;
        break;
      }
      if ((ip >> 20) == 0xac1 || (ip >> 24) == 10) address = iface.address;
    }
    if (address.empty()) return {};
    return lan::FormatEndpoint(address, manager_.PortFor(address));
  }

  std::string Password() const {
    return ready_ ? manager_.access_password() : std::string{};
  }

  void Disconnect(uint64_t token) {
    // Close invokes the closed hook synchronously, clearing active_.
    auto session = active_;
    if (token && token == token_ && session) manager_.Close(session);
  }

  // Both arguments are borrowed only for the duration of fn.
  bool WithPeer(
      uint64_t token,
      const std::function<void(MiniRtcPeerPtr*, const std::string&)>& fn) {
    auto session = active_;
    if (!fn || !token || token != token_ || !session || !session->authorized ||
        session->closing || session->failed || !session->peer)
      return false;
    fn(session->peer, session->remote_id);
    return true;
  }

 private:
  static std::filesystem::path PrivateDirectory(const std::string& directory) {
    if (!std::filesystem::path(directory).is_absolute() ||
        directory.find('\0') != std::string::npos)
      throw std::invalid_argument("Missing private Android LAN directory");
    const auto path = std::filesystem::path(directory) / "lan";
    InitLogger(path.string());
    if (MiniRtcConfigureLogging(MiniRtcLogOff, nullptr, nullptr) != 0)
      throw std::runtime_error("Unable to configure MiniRTC logging");
    return path;
  }

  static uint64_t NextToken() {
    static std::atomic<uint64_t> last{0};
    auto previous = last.load();
    while (previous != std::numeric_limits<uint64_t>::max()) {
      if (last.compare_exchange_weak(previous, previous + 1))
        return previous + 1;
    }
    return 0;  // Exhaustion must never recycle an old token.
  }

  // Owned by this particular Prepared peer through MiniRtcDestroyPeer.
  // Workers never look up the host's current session or its current token.
  struct Callbacks {
    Callbacks(const SessionPtr& s, Receive fn)
        : session(s), receive(std::move(fn)) {}
    std::weak_ptr<lan::Session> session;
    Receive receive;
    std::mutex receiving;
    uint64_t token = 0;
    bool watch_only = false;
    std::string early_handshake;

    // The controller may send its host information before our next Tick.
    // Preserve only one bounded handshake, never queue input or other commands.
    void BufferHandshake(std::string_view stream, std::string_view data) {
      if (stream != kControlStream || data.empty() || data.size() > 128 * 1024)
        return;
      const auto message = nlohmann::json::parse(data, nullptr, false);
      const auto type = message.find("type");
      if (type == message.end()) return;
      // Desktop sends this restriction immediately before its host info.
      // Latch only the restriction, without retaining the command packet.
      if (*type == "session_watch_only" &&
          message.value("enabled", nlohmann::json{}) == true) {
        watch_only = true;
        return;
      }
      const auto info = message.find("host_info");
      if (!early_handshake.empty() || !type->is_number_integer() ||
          *type != static_cast<int>(ControlType::host_infomation) ||
          info == message.end() || !info->is_object())
        return;
      // Preserve the original wire data, including data_only, for JNI's
      // normal handshake validation and admission policy.
      early_handshake.assign(data);
    }

    void Bind(uint64_t value) {
      std::lock_guard lock(receiving);
      const auto s = session.lock();
      if (!s || !s->authorized || s->closing || s->failed) return;
      token = value;
      if (watch_only)
        receive(token, kControlStream,
                R"({"type":"session_watch_only","enabled":true})");
      if (!early_handshake.empty() && !s->closing && !s->failed) {
        auto handshake = std::move(early_handshake);
        receive(token, kControlStream, handshake);
      }
    }

    static void Status(MiniRtcConnectionStatus status, const char* id,
                       size_t length, void* user) {
      if (!user) return;
      auto s = static_cast<Callbacks*>(user)->session.lock();
      if (s && id && std::string_view(id, length) == s->remote_id)
        s->Status(status);
    }

    static void Data(const char* data, size_t size, const char* id,
                     size_t length, const char* stream, size_t stream_size,
                     void* user) {
      if (!user || !data || !stream || !id) return;
      auto& self = *static_cast<Callbacks*>(user);
      if (!self.receive) return;
      std::lock_guard lock(self.receiving);
      auto s = self.session.lock();
      if (!s || s->closing || s->failed ||
          std::string_view(id, length) != s->remote_id)
        return;
      try {
        if (!self.token)
          self.BufferHandshake({stream, stream_size}, {data, size});
        else if (s->authorized)
          self.receive(self.token, {stream, stream_size}, {data, size});
      } catch (...) {
        s->failed = true;
      }
    }
  };

  static Manager::Prepared PreparePeer(const SessionPtr& session,
                                       Receive receive, bool hevc) {
    auto callbacks = std::make_shared<Callbacks>(session, std::move(receive));
    MiniRtcParams params{};
    params.user_id = session->local_id.c_str();
    params.user_data = callbacks.get();
    params.on_connection_status = Callbacks::Status;
    params.on_receive_data_buffer = Callbacks::Data;
    params.hardware_acceleration = true;
    params.enable_srtp = true;
    params.turn_mode = MiniRtcTurnDisabled;
    params.video_content_type = MiniRtcVideoContentType::ScreenContent;
    params.video_quality = MiniRtcVideoQualityHigh;
    params.video_frame_rate = 60;
    params.video_degradation_preference =
        MiniRtcVideoDegradationPreference::MaintainResolution;

    Manager::Prepared result;
    result.callback_owner = callbacks;
    result.drain_callbacks = [callbacks] {
      std::lock_guard lock(callbacks->receiving);
      callbacks->token = 0;
    };
    auto destroy = [](MiniRtcPeerPtr* peer) { MiniRtcDestroyPeer(&peer); };
    std::unique_ptr<MiniRtcPeerPtr, decltype(destroy)> peer(
        MiniRtcCreatePeerWithVideoCodec(&params, nullptr,
                                        hevc ? MiniRtcVideoCodec::H265 : MiniRtcVideoCodec::H264),
        destroy);
    const auto display = MakeDisplayStreamId(0);
    if (!peer || MiniRtcAddVideoStream(peer.get(), display.c_str()) != 0 ||
        MiniRtcAddAudioStream(peer.get(), kAudioStream) != 0 ||
        MiniRtcAddDataStream(peer.get(), kDataStream, false) != 0)
      return {};
    for (const char* stream :
         {kMouseStream, kKeyboardStream, kControlStream, kClipboardStream,
          kFileStream, kFileFeedbackStream, kClipboardFilesStream,
          kPortForwardStream, kSettingsSyncStream})
      if (MiniRtcAddDataStream(peer.get(), stream, true) != 0) return {};
    result.peer = peer.release();
    return result;
  }

  Manager::Hooks MakeHooks() {
    Manager::Hooks hooks;
    hooks.error = [this](const std::string&) { reset_failed_ = true; };
    hooks.prepare = [this](const SessionPtr& session) {
      // Only the manager's password verifier can reach this hook. Reserve
      // before async preparation so two valid requests cannot both attach.
      if (!ready_ || !session->incoming || active_)
        throw std::runtime_error("Android LAN host unavailable");
      active_ = session;
      return [session, receive = receive_, hevc = hevc_]() mutable {
        return PreparePeer(session, std::move(receive), hevc);
      };
    };
    hooks.attached = [](const SessionPtr&) {};
    hooks.connected = [this](const SessionPtr& session) {
      if (session != active_ || !session->authorized || session->closing ||
          session->failed || !incoming_) {
        manager_.Close(session);
        return;
      }
      token_ = NextToken();
      if (!token_) {
        manager_.Close(session);
        return;
      }
      try {
        incoming_(token_, session->channel->remote_address);
        // Allow synchronous WithPeer/Disconnect in incoming. Publish to
        // workers only after JNI has registered this exact request.
        if (active_ == session)
          std::static_pointer_cast<Callbacks>(session->callback_owner)
              ->Bind(token_);
      } catch (...) {
        manager_.Close(session);
      }
    };
    hooks.closed = [this](const SessionPtr& session) {
      if (session != active_) return;
      active_.reset();
      const auto token = std::exchange(token_, 0);
      if (token && closed_) {
        try {
          closed_(token);
        } catch (...) {
          // SessionManager still needs to dispose the peer.
        }
      }
    };
    return hooks;
  }

  const bool hevc_;
  std::function<void(uint64_t, const std::string&)> incoming_;
  std::function<void(uint64_t)> closed_;
  Receive receive_;
  SessionPtr active_;
  uint64_t token_ = 0;
  bool migrating_ = false, reset_failed_ = false, ready_ = false;
  // Destroy first so Stop and the manager's async drain retain all hook state.
  Manager manager_;
};

}  // namespace crossdesk::android_host
