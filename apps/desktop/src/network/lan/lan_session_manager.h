/*
 * @Author: DI JUNKUN
 * @Date: 2026-10-24
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _LAN_SESSION_MANAGER_H_
#define _LAN_SESSION_MANAGER_H_

#include <atomic>
#include <chrono>
#include <deque>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string_view>

#include "lan_auth_limiter.h"
#include "lan_discovery.h"
#include "lan_route.h"
#include "lan_transport.h"
#include "minirtc.h"

namespace crossdesk::lan {
struct Session {
  enum Phase {
    Connecting,
    AwaitAuth,
    AwaitTrustProof,
    Authenticating,
    Preparing,
    AwaitAuthResult,
    AwaitOffer,
    AwaitAnswer,
    Negotiating,
    Connected,
    Closing,
    Closed
  } phase = Connecting;
  Transport::ChannelPtr channel;
  // Always the user's saved logical endpoint, even when media later uses a
  // verified physical alternative discovered for this same host.
  Target target;
  // Saved-device reconnect only: the discovery hint and the unauthenticated
  // channel verifying it. `channel` stays the saved route until the hint
  // presents the saved endpoint's exact TLS certificate on a physical NIC.
  DiscoveredPeer physical_hint;
  Transport::ChannelPtr physical_channel;
  route::SavedProbe physical_route;
  std::chrono::steady_clock::time_point physical_deadline;
  std::string saved_error;
  bool auth_started = false;
  std::string key, session_id, local_id, remote_id, auth_request, trust_nonce;
  std::string password, error;
  bool incoming = false;
  uint64_t epoch = 0, receive_seq = 0, send_seq = 0;
  std::chrono::steady_clock::time_point deadline;
  MiniRtcPeerPtr* peer = nullptr;  // Only published/cleared by the manager.
  std::atomic<bool> closing{false}, authorized{false}, ready{false},
      failed{false};
  std::atomic<int> failure_code{-1};
  std::mutex signal_mutex;
  size_t signal_count = 0, signal_bytes = 0;
  std::deque<std::string> signals, pending_receive;
  std::shared_ptr<void> callback_owner;
  std::function<void()> drain_callbacks;
  static int SendSignal(const char* data, size_t size, void* context);
  static void Error(MiniRtcDirectError error, void* context);
  void Status(MiniRtcConnectionStatus status);
};

// All public methods run on the GUI manager thread. Only Session's bounded
// callback entry points are callable by RTC workers.
class SessionManager {
 public:
  using SessionPtr = std::shared_ptr<Session>;
  struct Prepared {
    MiniRtcPeerPtr* peer = nullptr;
    std::shared_ptr<void> callback_owner;
    std::function<void()> drain_callbacks;
  };
  struct Hooks {
    // Called on the manager to take device snapshots; returned work runs off
    // UI.
    std::function<std::function<Prepared()>(const SessionPtr&)> prepare;
    std::function<void(const SessionPtr&)> attached, connected, closed;
    std::function<void(const std::string&)> error;
    std::function<nlohmann::json(const std::string& nonce)> prove_trust;
    std::function<bool(const nlohmann::json& proof, const std::string& nonce)>
        verify_trust;
  };
  SessionManager(std::filesystem::path directory, Hooks hooks);
  // Outgoing-only. The caller owns the registered peer and closes it after
  // draining the manager, with the returned Session still alive for callbacks.
  SessionManager(MiniRtcPeerPtr* controller_peer, Hooks hooks);
  ~SessionManager();
  Identity& identity() { return identity_; }
  // Refreshed by Tick; UI and listener maintenance share the same snapshot.
  const std::vector<Interface>& interfaces() const { return interfaces_; }
  void SetListenAll(bool enabled);
  // Enable or revoke incoming sessions without affecting outgoing connections.
  void SetIncomingEnabled(bool enabled);
  unsigned PortFor(const std::string& address) const {
    return identity_.PortFor(identity_.listen_all() ? kAllInterfaces : address);
  }
  void Configure(const std::string& address, unsigned port);
  bool password_pending() const { return reset_job_.valid(); }
  void ResetPassword();
  void SetPassword(std::string password);
  bool listening() const { return !listeners_.empty(); }
  struct ListenerIssue {
    std::string address;
    unsigned port;
    std::string error;
  };
  std::string ListenerError(const std::string& address) const;
  std::optional<ListenerIssue> TakeListenerWarning();
  const std::string& access_password() const { return access_password_; }
  int RetryAfter(const std::string& address, unsigned port) const;
  // A full 32-hex saved_device_id marks an ordinary saved-device reconnect:
  // discovery may then offer a fresh physical path for that same host. The
  // alternative carries no credentials until its real TLS certificate matches
  // the certificate observed on the saved endpoint and its local socket is on
  // a physical NIC. Literal-IP and first-use connections pass no id and keep
  // connecting exactly to the supplied endpoint.
  SessionPtr Connect(const std::string& address, unsigned port,
                     std::string password,
                     std::string_view saved_device_id = {},
                     const std::string& expected_certificate = {});
  void Close(const SessionPtr& session, const std::string& error = {});
  void Tick();
  void Stop();
  bool Quiescent() const;
  std::string PendingWork() const;
  // Presence announcement never carries credentials; peers still authenticate
  // through the unchanged PAKE password exchange after connecting.
  void SetDiscoveryHostname(const std::string& hostname);
  std::vector<DiscoveredPeer> DiscoveredPeers() const;
  using PresenceClock = std::chrono::steady_clock;
  struct PresenceTarget {
    std::string record_id;
    std::string address;
    unsigned port;
    std::string certificate_sha256;
  };
  void SetPresenceTargets(std::vector<PresenceTarget> targets);
  void RefreshPresence();
  std::optional<bool> RecentPresence(
      std::string_view record_id, PresenceClock::time_point now) const;


 private:
  void Prepare(const SessionPtr& session);
  void BeginAuth(const SessionPtr& session);
  bool StartPhysicalRoute(const SessionPtr& session);
  void HandlePhysicalEvent(const SessionPtr& session,
                           const Transport::Event& event);
  void AdoptPhysicalRoute(const SessionPtr& session);
  void ClosePhysicalChannel(const SessionPtr& session);
  void FinishPhysicalRoute(const SessionPtr& session,
                           route::SavedProbe::Action action,
                           const char* reason);
  void Message(const SessionPtr& session, const std::string& text);
  bool Send(const SessionPtr& session, nlohmann::json message,
            bool sequenced = false);
  void Dispose(const SessionPtr& session);
  void Fail(const SessionPtr& session, const std::string& error,
            int retry_after = 0);
  void RefreshListeners();
  void ReplaceListener(const std::string& address, unsigned port, bool save,
                       bool allow_fallback = false);
  void RetireListener(uint64_t id);
  void SetListenerError(const std::string& address, unsigned port,
                        const std::string& error);
  MiniRtcPeerPtr* controller_peer_ = nullptr;
  Identity identity_;
  Hooks hooks_;
  Transport transport_;
  std::vector<Interface> interfaces_;
  std::map<uint64_t, SessionPtr> sessions_;
  struct AuthJob {
    SessionPtr session;
    std::future<DeviceAuthLimiter::Result> result;
  };
  struct PrepareJob {
    SessionPtr session;
    std::future<Prepared> result;
  };
  std::vector<AuthJob> auth_jobs_;
  std::vector<PrepareJob> prepare_jobs_;
  // Unauthenticated saved-route candidates are not sessions: their events are
  // consumed here and can never authorize, fail or notify the saved session.
  std::map<uint64_t, SessionPtr> physical_channels_;
  struct PresenceCheck {
    Target target;
    std::string certificate_sha256;
    Transport::ChannelPtr channel;
    PresenceClock::time_point next_probe{}, deadline{}, expires{};
    bool responded = false;
  };
  void FinishPresence(PresenceCheck& check, bool responded,
                      PresenceClock::time_point now);
  std::map<std::string, PresenceCheck, std::less<>> presence_checks_;
  PresenceClock::time_point next_presence_scan_{};
  std::vector<std::future<void>> cleanup_jobs_;
  DeviceAuthLimiter auth_limiter_;
  CredentialWorkLimiter credential_work_limiter_;
  std::map<std::string, std::chrono::steady_clock::time_point> retry_at_;
  struct Listener {
    uint64_t id;
    unsigned port;
  };
  std::map<std::string, Listener> listeners_;
  std::map<std::string, ListenerIssue> listener_errors_, listener_warnings_;
  uint64_t epoch_ = 1;
  bool stopping_ = false, network_drained_ = false;
  bool incoming_enabled_ = true;
  std::chrono::steady_clock::time_point interface_check_{};
  std::future<std::pair<std::string, nlohmann::json>> reset_job_;
  std::string access_password_;
  // Null in controller-only mode: the embedded controller has no listener and
  // must never announce presence.
  std::unique_ptr<Discovery> discovery_;
  std::string discovery_hostname_;
};
}  // namespace crossdesk::lan

#endif
