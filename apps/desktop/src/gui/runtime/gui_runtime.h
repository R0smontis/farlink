/*
 * @Author: DI JUNKUN
 * @Date: 2026-09-04
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _GUI_RUNTIME_H_
#define _GUI_RUNTIME_H_

#include <atomic>
#ifdef _WIN32
#include "features/devices/virtual_microphone.h"
#endif
#include <chrono>
#include <filesystem>
#include <functional>
#include <cstdint>
#include <deque>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include <input_wire.h>

#include "desktop_automation.h"
#include "host_audio_mute.h"
#include "features/clipboard/clipboard_controller.h"
#include "features/devices/session_device_manager.h"
#include "features/file_transfer/file_transfer_manager.h"
#include "features/port_forward/port_forward_controller.h"
#include "features/input/keyboard_controller.h"
#include "features/input/gamepad_host.h"
#include "features/input/remote_input_dispatcher.h"
#include "features/settings/settings_manager.h"
#include "network/lan/lan_session_manager.h"
#include "network/lan/paired_contacts.h"
#include "privacy_controller.h"
#include "platform/shell_file_drag.h"
#include "runtime/gui_state.h"
#include "runtime/display_resolution_restoration.h"
#include "runtime/cursor_mode_host.h"
#include "runtime/peer_event_handler.h"
#include "runtime/peer_transport.h"
#include "runtime/privacy_session_policy.h"
#include "runtime/trusted_devices.h"
#include "runtime/incoming_confirmation.h"
#include "runtime/account_session_store.h"
#include "runtime/account_sync_client.h"
#include "runtime/account_sync_types.h"
#ifdef __APPLE__
#include "platform/macos/gui/runtime/mac_permission_migration.h"
#endif
#ifdef _WIN32
#include "local_host_channel.h"
#include "runtime/local_host_status.h"
#endif

namespace crossdesk {

class AccountRuntime;

// Shared GUI runtime. It owns subsystem controllers and cross-cutting session
// state, but no window lifecycle, UI view, or transport callback methods.
class GuiRuntime : protected gui_detail::GuiState {
  friend class AccountRuntime;

 public:
  struct TrustServerCertResult {
    bool ok = false;
    std::string error;
    std::string fingerprint;
  };
  // Inspection may run on a worker thread; trust mutations run on the UI thread.
  std::string InspectServerCertificateJson(const std::string& host, int port) const;
  TrustServerCertResult TrustServerCertificate(const std::string& host, int port,
      const std::string& expected_sha256, const std::string& pem);
  int ClearTrustedServerCertificate();
  std::string TrustedServerCertFingerprint() const;
  bool IsTrustedServerCertManaged() const;
  std::string AccountErrorCode() const;
  bool AccountTlsError() const;
  // An explicit keep request must be acknowledged before LeaveConnection.
  int SetSuperScreenKeepOnDisconnect(const std::string& remote_id, bool keep);
  bool SetSessionVirtualKeepOnDisconnect(const std::string& remote_id, bool keep);

 protected:
  using FileTransferState = gui_detail::FileTransferState;
  using RemoteSession = gui_detail::RemoteSession;

  enum class RemoteUnlockState {
    none,
    service_unavailable,
    lock_screen,
    credential_ui,
    secure_desktop,
  };

  GuiRuntime();
  ~GuiRuntime();

  void InitializeLan();
  void ApplyLanSettings();
  bool LanAvailable() const;
  void TickLan(bool refresh_presence = false);
  void BeginShutdown();
  bool ShutdownDrained();
  void RegisterStreams(MiniRtcPeerPtr* peer, size_t display_count,
                       bool microphone_source = false);
  void ConnectLan(const std::string& address, unsigned port,
                  std::string password, bool remember_password = false,
                  std::string_view saved_device_id = {},
                  std::optional<bool> true_color = std::nullopt,
                  const std::string& expected_certificate = {}, bool data_only = false,
                  int ip_family = 0);
  int WithController(
      const std::string& id,
      const std::function<int(MiniRtcPeerPtr*, const std::string&)>& operation,
      bool require_trusted = true);
  int SendControllerData(const std::string& id, const char* data, size_t size,
                         const char* label);
  // Unreliable/unordered variant for supersedeable traffic (cursor position
  // updates). Uses the same per-controller routing but the lossy data
  // stream, so a dropped frame never stalls behind retransmission.
  int SendControllerDataUnreliable(const std::string& id, const char* data,
                                   size_t size, const char* label);
  std::shared_ptr<PeerEventHandler> ControllerEvents(const std::string& id);
  enum class Demand { any, video, audio };
  std::vector<std::string> ConnectedControllers(Demand demand = Demand::any,
                                                int display = -1);
  int ControllerDisplay(const std::string& id);
  bool ControllerWantsVideo(const std::string& id);
  void UpdateControllerMedia(const std::string& id, bool video, bool audio);
  bool per_session_clipboard_ = false;
  uint64_t HostClipboardGrant(const std::string& id);
  bool IncomingAssistanceAllowed() const;
  void ApplyIncomingAssistancePolicy();
  std::unique_ptr<lan::SessionManager> lan_;
  std::string lan_error_;
  bool lan_password_rejected_ = false;
  std::shared_ptr<lan::Session> lan_connecting_;
  // One-shot flag armed by the --view-only launch option. The first LAN
  // connection created through ConnectLan consumes it and starts with input
  // control disabled, exactly as if the user had toggled control off before
  // any input was captured. UI-initiated connections normally find it false.
  bool lan_view_only_pending_ = false;
  bool lan_stopping_ = false;
  bool stopping_ = false;
  std::chrono::steady_clock::time_point shutdown_report_at_{};
  struct LanController {
    std::shared_ptr<lan::Session> session;
    std::shared_ptr<PeerEventHandler> events;
  };
  // Protected by remote_sessions_mutex_; snapshots acquire callback leases
  // before releasing that lock, so removal cannot race a raw Peer use.
  std::map<std::string, LanController> lan_controllers_;
  int CreateConnectionPeer();
  int ConnectTo(const std::string& remote_id, const char* password,
                bool remember_password, bool bypass_presence_check = false,
                bool background = false,
                const MediaReconnect& media = {});
  void SeedSessionDevicePreferences(RemoteSession& props, bool background);
  static void SyncLiveVideoSettingsLocked(RemoteSession& props, MiniRtcPeerPtr* peer);
  void ApplyTrueColorToSession(RemoteSession& props, bool enabled);
  bool HostTrueColorReady() const;
  bool LocalTrueColorPlaybackAvailable() const;
  const char* SetSessionMicrophone(const std::shared_ptr<RemoteSession>& session,
                                  bool enabled);
  void StopSessionMicrophone(RemoteSession& session, bool notify_peer,
                             const char* reason = "");
  void PollSessionMicrophone();
  void HandleMicrophoneStatus(RemoteSession& session, MicrophoneMessage message);
  void HandleMicrophoneRequest(const std::string& id, PeerEventHandler* source,
                               MicrophoneMessage message);
  void ReceiveMicrophone(const std::string& id, PeerEventHandler* source,
                         const char* pcm, size_t size);
  void NoteMicrophoneRoute(const std::string& id, PeerEventHandler* source, bool secure);
  void WithdrawMicrophonePlayback(const std::string& id = {}, PeerEventHandler* source = nullptr);
  void SetMicrophonePlaybackAllowed(bool enabled);
  bool MicrophonePlaybackSupported() const;
  bool ControllerCanInteract(const std::string& id) {
    std::shared_lock lock(connection_status_mutex_);
    return incoming_sessions_.WantsVideo(id) && !incoming_sessions_.WatchOnly(id);
  }
  bool CanReceiveVoice(const std::string& id) { return ControllerCanInteract(id); }
  bool SuppressSystemAudioForVoice() const;
  const char* MicrophonePlaybackUnavailable() const;
  const char* MicrophoneInputUnavailable(bool may_request = false);
  int SendMicrophoneControl(RemoteSession& session, uint32_t id, bool enabled);
  void SendMicrophoneStatus(const std::string& id, uint32_t request, MicrophoneReply status);
  // UI thread: mute this receiver without stopping audio for other controllers.
  void MuteRemoteAudio(const std::shared_ptr<RemoteSession>& props);
  void UnmuteRemoteAudio(const std::shared_ptr<RemoteSession>& props);
  int RequestSingleDevicePresence(const std::string& remote_id,
                                  const char* password, bool remember_password);
  // Records a failed pre-connect presence attempt as a peerless session so
  // the connection dialog can offer Retry/Cancel instead of a bare alert.
  void RecordConnectionFailure(const std::string& remote_id,
                               const std::string& password,
                               bool remember_password);
  int ForceSignalReconnect();

  void HandleRecentConnections();
  void HandleRejectedCredentials();
  void UpdateLanPresenceTargets();
  void HandleConnectionStatusChange();
  void HandlePendingRejoins();
  // Strict P2P never falls back to a relay. A failed direct traversal keeps
  // the logical session and retries with a fresh peer until it connects or
  // the user cancels.
  void HandleP2pRetries();
  bool P2pRetrying(const std::string& remote_id) const {
    return p2p_retries_.count(remote_id) != 0;
  }
  void CancelPendingConnection(const std::string& remote_id);
  void HandlePendingPresenceProbe();
  void HandlePresenceProbeTimeout();
  bool HasActiveSession();
  void HandleServerControllerDisconnected(const std::string& remote_id,
                                          const char* reason);
  void HandleWindowsServiceIntegration();
  void ProcessAutomationRequests();
  void HandlePrivacy();
  // Host-side cursor-mode negotiation. Requests arrive on the reliable
  // control stream and are remembered per authorized controller; this tick
  // resolves smart mode, applies the shared capture-cursor policy and
  // acknowledges the effective embedded state to every affected controller.
  void RequestHostCursorMode(const std::string& remote_id, CursorMode mode);
  void HandleCursorModes();
  // UI thread: consume the one-shot request to bypass cursor-position echo
  // suppression on the first state after a mode transition.
  bool TakeCursorPositionRefresh(const std::string& remote_id);
  void SyncPrivacyScreenSettings();
  bool IsAuthorizedController(const std::string& remote_id);
  uint64_t HostFileTransferTicket(const std::string& remote);
  bool HostFileTransferAuthorized(const std::string& remote);
  int SetHostFileTransferAllowed(bool allowed);
  bool SettingsSyncAvailable() const;
  bool CanRequestSettingsSync(const RemoteSession& session) const;
  bool SendSettingsSyncFrame(RemoteSession& session, const settings_sync::Frame& frame);
  void CancelSettingsSync(RemoteSession& session);
  void HandleSettingsSyncFrame(const std::string& id, PeerEventHandler* source,
                               std::string_view data);
  void WithdrawSettingsSync(const std::string& id, PeerEventHandler* source);
  static constexpr auto kSettingsConsentSettle = std::chrono::milliseconds(150);
  static constexpr auto kSettingsOfferCooldown = std::chrono::seconds(5);
  struct HostSettingsOffer {
    std::string remote_id;
    std::shared_ptr<PeerEventHandler> source;
    settings_sync::Offer offer;
    settings_sync::Clock::time_point deadline;
    settings_sync::Clock::time_point input_drained_at{};
    bool withdrawn = false;
#ifdef _WIN32
    uint64_t relay_epoch = 0;
    uint64_t relay_until = 0;
    bool relay_withdrawal_sent = false;
#endif
  };
  bool SettingsSyncControllerLive(const HostSettingsOffer& pending);
  bool SendSettingsSyncReply(const HostSettingsOffer& pending,
                             settings_sync::Code code, std::string_view snapshot = {});
#ifdef _WIN32
  void PollSettingsSyncRelay();
  void HandleSettingsSyncRelay(const nlohmann::json& message);
#endif
  // Port forwarding (Wave 4B). Admission requires the advertised capability,
  // an interactive control grant, negotiated SRTP, and direction-specific
  // consent; see port_forward_runtime.cpp for the exact contract.
  int SendPortForwardData(const std::string& remote_id, const char* data,
                          std::size_t size);
  bool PortForwardSessionSecure(const std::string& remote_id);
  bool PortForwardClientActive(const std::string& remote_id);
  std::set<std::uint16_t> HostPortForwardAllowlist(const std::string& remote_id);
  void NotePortForwardPeerSupport(const std::string& remote_id, bool supported);
  void HandlePortForwardFrame(const char* data, std::size_t size,
                              PeerEventHandler* source,
                              const std::string& remote_id);
  void PollPortForward();
  void ResetPortForwardSession(const std::string& remote_id);
  void NoteControllerSrtp(const std::string& remote_id, bool srtp_active);
  // Stable per-device key used to scope consent and rules (signal sessions
  // key by server+id, LAN sessions by device id). Empty for unknown sessions.
  std::vector<std::string> PortForwardAttachableSessions();
  std::vector<std::string> PortForwardReverseCandidates();
  bool PortForwardConnectionInitiator(const std::string& remote_id);
  std::string PortForwardDeviceKey(const std::string& remote_id);
  std::string VerifiedPortForwardConsentKey(const std::string& remote_id);
  std::map<std::uint16_t, std::uint16_t> ConfiguredPortForwardRules(
      const std::string& device_key);
  // Operator workflow surface for the UI: manage controller-side rules for
  // an outgoing session and host-side consent for a controller device. All
  // validation errors are returned as human-readable text; nothing is ever
  // widened silently.
  bool AddPortForwardRule(const std::string& remote_id, std::uint16_t local_port,
                          std::uint16_t remote_port, bool persist,
                          std::string* error);
  bool RemovePortForwardRule(const std::string& remote_id,
                             std::uint16_t local_port, bool persist);
  bool ApprovePortForwardReverseBinding(const std::string& remote_id,
                                        std::string* error);
  bool SetHostPortForwardConsent(const std::string& device_key,
                                 const std::set<std::uint16_t>& ports,
                                 std::string* error);
  PortForwardController::SessionSnapshot PortForwardSnapshot(
      const std::string& remote_id) const;
  void InitializeTrustedDevices(const std::filesystem::path& directory);
  bool PublishSharedIdentity(bool include_config = false);
  bool PrepareSharedGuiIdentity(bool import_existing);
  bool CanConfigureSameAccountControl() const;
  bool AllowAccountTrust() const;
  void MarkPasswordlessController(const std::string& remote_id);
  bool IsPasswordlessController(const std::string& remote_id);
  bool TrustedControllerAllowed(const std::string& remote_id);
  bool BeginControllerTrust(const std::string& remote_id, PeerEventHandler* events, uint64_t transport);
  void ForgetControllerTrust(const std::string& remote_id, PeerEventHandler* events);
  bool HandleDeviceTrustMessage(const std::string& remote_id, PeerEventHandler* events,
                               const char* data, size_t size);
  void TickControllerTrust();
  void SetIncomingConfirmationUi(bool enabled);
  void SyncIncomingAdmissionPolicy();
  bool DecideIncomingConfirmation(const std::string& remote_id, uint64_t ticket, bool allow);
  nlohmann::json IncomingConfirmationSnapshot();
  std::optional<TrustedDevices::Device> VerifiedController(const std::string& remote_id);
  bool TrustController(const std::string& remote_id, const std::string& expected_key);
  bool AddTrustedDevice(const TrustedDevices::Device& device);
  bool RemoveTrustedDevice(const std::string& public_key);
  int SendTrustMessage(const std::string& remote_id, const nlohmann::json& message);
  // Introduced-contact exchange over the authenticated reliable control
  // stream. It only ever produces credential-free quick entries; admission
  // and remembered passwords stay tied to the device trust/manual flows.
  void InitializePairedContacts(const std::filesystem::path& directory);
  void TickPairedContacts();
  void HandlePairedContactsHostInfo(const std::string& id,
                                    const nlohmann::json& message);
  bool HandlePairedContactsMessage(const std::string& id,
                                   PeerEventHandler* events, const char* data,
                                   size_t size);
  void NotePairedContactRemoved(const std::string& record_id);
  void ForgetPairedContactsPeer(const std::string& id);
  void NoteTrustedDevicesChanged();
  void RemovePairedContactsIntroducedBy(const std::string& public_key);
  bool PairedContactRecordLanId(const std::string& record_id,
                                std::string* lan_id) const;
  std::unique_ptr<TrustedDevices> trusted_devices_;
  struct PairedContactsPeer {
    lan::PairedContactHandshake handshake;
    uint64_t exchange_generation = 0;
    uint64_t remote_generation = 0;
    bool opt_out_sent = false;
    // True once this session has completed a signed response. Lets a local
    // re-enable probe the same connection without waiting for new host info.
    bool ever_verified = false;
    std::chrono::steady_clock::time_point last_challenge_receive{};
    std::chrono::steady_clock::time_point last_opt_out_receive{};
    std::chrono::steady_clock::time_point challenge_deadline{};
    std::chrono::steady_clock::time_point next_challenge{};
    std::chrono::steady_clock::time_point next_response{};
    uint64_t opt_out_issued_at = 0;
    std::string opt_out_nonce;
  };
  struct PendingPairedContacts {
    lan::PairedContactBundle bundle;
    std::string from;
  };
  struct PendingPairedOptOut {
    std::string introducer;
  };
  std::unique_ptr<lan::PairedContactsStore> paired_contacts_;
  mutable std::mutex paired_contacts_mutex_;
  std::map<std::string, PairedContactsPeer> paired_contacts_peers_;
  std::vector<PendingPairedContacts> pending_paired_contacts_;
  std::vector<PendingPairedOptOut> pending_paired_opt_outs_;
  // LAN ids proven by a direct signed handshake, keyed by public key. Never
  // populated from third-party contact rows.
  std::map<std::string, std::string> known_lan_ids_;
  // Last endpoint/name written for each auto quick entry, so the UI tick does
  // not rewrite the same record every second.
  struct PairedContactMaterialized {
    std::string address;
    std::string name;
    unsigned port = 0;
  };
  std::map<std::string, PairedContactMaterialized>
      paired_contact_materialized_;
  uint64_t paired_contacts_generation_ = 1;
  std::chrono::steady_clock::time_point next_paired_contacts_tick_{};
  bool paired_contacts_purged_ = true;
  bool SendPairedContactsPayload(const std::string& id,
                                 const std::string& payload);
  bool SendPairedContactsChallenge(const std::string& id);
  bool SendPairedContactsResponse(const std::string& id,
                                  const std::string& nonce);
  bool SendPairedContactsOptOut(const std::string& id);
  bool HandlePairedContactsChallenge(const std::string& id,
                                     PeerEventHandler* events,
                                     const nlohmann::json& message);
  bool HandlePairedContactsOptOut(const std::string& id,
                                  PeerEventHandler* events,
                                  std::string_view wire);
  bool PairedContactsPeerIdentityVerified(const std::string& id,
                                          bool controller_side);
  bool PairedContactsSessionMatches(const std::string& id,
                                    PeerEventHandler* events,
                                    bool* controller_side);
  void TickPairedContactsPeer(const std::string& id, bool controller_side);
  struct ControllerTrust {
    PeerEventHandler* events = nullptr;
    uint64_t transport = 0;
    std::string nonce;
    std::optional<TrustedDevices::Device> verified;
    std::string early_host_info;
    const char* failure_reason = nullptr;
    std::chrono::steady_clock::time_point deadline{}, next_challenge{};
    bool pending = false, invalid = false, closing = false, capable = false;
    ControllerAdmission admission;
    IncomingConfirmation confirmation;
    bool identity_privileges = false;
    bool confirmation_required = false;
    std::optional<TrustedDevices::Source> VerifiedSource(const TrustedDevices* devices) const {
      return devices && !invalid && !closing && verified
          ? devices->SourceOf(verified->public_key) : std::nullopt;
    }
  };
  std::mutex controller_trust_mutex_;
  std::map<std::string, ControllerTrust> controller_trust_;
  std::atomic<bool> incoming_confirmation_ui_{false};
  uint64_t next_incoming_confirmation_ticket_ = 0;
  // The disk cache never grants account trust before verified reconciliation.
  std::atomic<bool> account_mesh_current_{false};
  std::unordered_set<std::string> passwordless_controllers_;
  std::unordered_map<std::string, std::string> pending_connection_mode_overrides_;
  struct P2pRetry {
    unsigned attempts = 0;
    std::chrono::steady_clock::time_point next{};
    bool waiting = false;
  };
  // UI thread. An entry lives from the first traversal failure to connection.
  std::unordered_map<std::string, P2pRetry> p2p_retries_;
  // Account Sync & Auto-Mesh runtime (Phase 3).
  void SetServerCapabilities(const ServerCapabilities& caps);
  ServerCapabilities GetServerCapabilities() const;
  void LoadAccountSession();
  void ReceiveAccountServerEvent(const AccountServerEvent& event, const PeerEventHandler& source);
  void ApplyAccountServerEventLocked(const AccountServerEvent& event);
  void AccountSignalChanged(bool connected, const PeerEventHandler* source);
  void TickControlActivity();
  bool RequestControlDisconnect(const nlohmann::json& request);
  void ReceiveControlSignal(const nlohmann::json& message, const PeerEventHandler& source);
  void AppendControlEvents(nlohmann::json& snapshot);
  bool HandleAccountEvents();
  void StartAccountLogin(const std::string& username, const std::string& password,
                         const std::string& totp_code);
  void StartAccountRegister(const std::string& invite_code,
                            const std::string& username,
                            const std::string& password);
  void StartAccountSync();
  bool StartControlPolicyUpdate(AccountControlPolicy change);
  AccountControlPolicy ControlPolicy() const;
  void StartAccountLogout();
  void StartAccountRevokeDevice(const std::string& device_id);
  void StartAccountSetHostAutoTrust(bool enabled);
  void StartAccountCreateGroup(const std::string& name);
  void StartAccountDeleteGroup(const std::string& group_id);
  void DismissAccountNotification();
  bool IsAccountSignedIn() const;
  bool IsAccountBusy() const;
  std::string AccountUsername() const;
  std::string AccountError() const;
  bool AccountTotpRequired() const;
  std::vector<AccountDevice> AccountSyncedDevices() const;
  std::vector<AccountGroup> AccountSyncedGroups() const;
  std::optional<AccountNotification> ActiveAccountNotification() const;
  AccountEndpoint CurrentAccountEndpoint() const;
  void AccountEndpointChanged();
  void ClearAccountSessionLocked();
  void CompleteAccountLogin(const AccountEndpoint& endpoint, uint64_t generation,
                            AccountSessionResult result);
  void ApplyAccountTrustMeshLocked();
  void FinishAccountOperation();
  void QueueAccountLogoutLocked(const AccountEndpoint& endpoint, AccountSession& session);
  void PushAccountTask(std::future<void> task);
  void DrainAccountTasks();
  void ClearAccountErrorLocked();
  void SetAccountErrorLocked(const AccountApiError& error);

  mutable std::mutex server_capabilities_mutex_;
  ServerCapabilities server_capabilities_;
#if defined(__APPLE__) || defined(_WIN32)
  // The host identity peer is the only source of invite delivery replies.
  // Kept separate from account metadata so it never persists across logins.
  struct DisplayInvitation {
    std::string nonce;
    std::string target_key;
    uint64_t generation;
    std::chrono::steady_clock::time_point deadline;
    std::string status;
  };
  std::map<std::string, DisplayInvitation> display_invitations_; // account_state_mutex_
#endif
  // Signal callbacks only enqueue. Authorization, disconnects and snapshot
  // publication run on the core thread against current admission tickets.
  std::map<std::string, nlohmann::json> control_activity_events_; // account_state_mutex_
  std::deque<nlohmann::json> control_end_requests_;              // account_state_mutex_
  struct PublishedControl {
    std::string handle, controller;
    uint64_t ticket = 0;
    bool watch_only = false, can_disconnect = false, pending = false;
    bool operator==(const PublishedControl&) const = default;
  };
  std::map<std::string, PublishedControl> published_controls_;
  std::chrono::steady_clock::time_point next_control_check_{}, next_control_heartbeat_{};
  std::map<std::string, int64_t> handled_control_requests_;
  uint64_t control_generation_ = 0;
  bool reported_manageable_ = false;
  bool ValidControlPeerLocked(const std::string& peer, const std::string& key, bool manage) const;
  bool ApplyControlDisconnect(const nlohmann::json& request);
  std::unique_ptr<AccountSessionStore> account_session_store_;
  mutable std::mutex account_state_mutex_;
  std::optional<AccountSession> account_session_;
  std::optional<AccountNotification> account_notification_;
  AccountDeviceFeed account_device_feed_;
  uint64_t account_session_generation_ = 0;
  bool account_sync_requested_ = false;
  std::optional<std::chrono::steady_clock::time_point> account_sync_retry_at_;
  std::atomic<bool> account_busy_{false};
  bool account_logout_pending_ = false;
  std::vector<std::pair<AccountEndpoint, AccountSession>> account_logouts_;
  std::atomic<bool> account_ui_dirty_{false};
  std::string account_last_error_;
  std::string account_error_code_;
  bool account_tls_error_ = false;
  bool account_totp_required_ = false;
  std::mutex account_tasks_mutex_;
  std::vector<std::future<void>> account_tasks_;
  void SetControllerPrivacySupport(const std::string& remote_id, bool supported);
  // Caller holds connection_status_mutex_ exclusively. Turns privacy off when
  // any connected controller lacks support, or on for the first automatic one.
  void ApplyPrivacyAdmission(bool automatic_enable);
  void QueuePrivacyCommand(const std::string& remote_id, const PrivacyCommand& command);
  // Host-side speaker mute, driven by controller host_mute commands. The
  // physical mute engages while at least one controller requests it; the
  // original speaker state restores when the last requester unmutes or its
  // session ends, so a crashed controller can never strand the machine
  // muted. No-op on platforms without a backend.
  void ApplyHostMuteCommand(const std::string& remote_id, bool mute);
  void ReleaseHostMute(const std::string& remote_id);
  void PollHostMuteStatus();
  std::vector<DisplayResolutionInfo> QueryHostDisplayResolutions();
  void QueueDisplayResolutionChange(const std::string& id,
                                    PeerEventHandler* source,
                                    const DisplayResolutionChange& change);
  void QueueSessionVirtualDisplay(const std::string& id, PeerEventHandler* source,
                                  const SessionVirtualDisplayCommand& command);
  void HandleSessionVirtualDisplay(bool shutdown = false);
  void HandleSuperScreenAction(const std::string& remote_id,
                               PeerEventHandler* source,
                               const std::string& source_id,
                               const RemoteAction& action);
  void HandleSuperScreenChanges();
  void HandleDisplayResolutionChanges();
  void RestoreHostDisplayResolutions(bool force = false);
  bool ApplyHostDisplayResolution(const DisplayResolutionChange& change);
  void BeginDisplayResolutionStartup(const std::string& id, PeerEventHandler* source);
  void ReceiveDisplayResolutionStartup(const std::string& id, PeerEventHandler* source,
      std::vector<DisplayResolutionPreference> preferences);
  bool DisplayResolutionsReadyForCapture(const std::string& id = {});

  void CloseRemoteSession(std::shared_ptr<RemoteSession> props);
  void CloseAllRemoteSessions();
  void CloseConnectionPeer();
  bool signal_rebuild_pending_ = false;
  void CloseServerController(const std::string& remote_id);
  bool DisconnectIncomingSession(const std::string& id, uint64_t ticket);
  void ResetRemoteSessionResources(std::shared_ptr<RemoteSession> props);
  void HandleSessionCleanup();
  void WaitForSessionCleanup();
  std::shared_ptr<RemoteSession> FindRemoteSession(
      const std::string& remote_id);
  // UI thread: send mapped mouse/keyboard input to the current control target,
  // or every connected session while that target leads DeskHub group control.
  void SendRemoteInput(const RemoteAction& action, float wheel_delta = 0);
  // Local-chord filter consulted before any keyboard action reaches the
  // wire. Returning true consumes the edge entirely: nothing is sent and
  // the key is not tracked as pressed. The base runtime never consumes;
  // the GUI layer overrides it for stream control chords (display cycling,
  // fullscreen). Invoked on the UI thread, the same thread every capture
  // path drains into.
  virtual bool ConsumeLocalKeyChord(const RemoteAction& action) {
    (void)action;
    return false;
  }
#ifdef __APPLE__
  // Game-mode delivery hooks invoked by the session device manager's sender
  // thread — NOT the UI thread. Implementations must be thread-safe against
  // concurrent UI work: the runtime session map is protected by
  // remote_sessions_mutex_, and holding its shared lock while using a
  // session's peer pointer is the established safe pattern (the close path
  // detaches the peer under the unique lock). The sender thread is woken by
  // the capture tap within microseconds, which is what keeps mouse-look
  // latency off the 16 ms UI tick.
  virtual void SendRelativeMouseInput(double dx, double dy) {
    (void)dx;
    (void)dy;
  }
  virtual void SendGameModeButtonInput(int button, bool down) {
    (void)button;
    (void)down;
  }
  virtual void SendGameModeWheelInput(double line_dx, double line_dy,
                                      double point_dx, double point_dy) {
    (void)line_dx;
    (void)line_dy;
    (void)point_dx;
    (void)point_dy;
  }
  // UI-thread hook: state cleanup after the escape chord. Capture release
  // itself already happened on the tap thread, so this never gates input.
  virtual void RequestGameModeExit() {}
#endif
  InputOutcome ApplyRemoteInput(const std::string& remote_id, const RemoteAction& action);
  void HandleAutomation(const std::string& remote_id, const nlohmann::json& request);
  DesktopAutomation desktop_automation_;
  std::mutex automation_mutex_;
  std::deque<std::function<void()>> automation_tasks_;
  bool automation_closing_ = false;
  InputOutcome InjectRemoteMouse(const RemoteAction& action, int display);
  // Host-side binary input decoders, one per controller, guarding the
  // sequence-aware cumulative-motion state. Transport callbacks decode on
  // the network thread, so the map is mutex-protected; decoders are erased
  // when their controller disconnects so a reconnecting session restarts
  // its epoch cleanly.
  std::mutex input_decoder_mutex_;
  std::unordered_map<std::string, input_wire::Decoder> input_decoders_;
  // Translates one binary input frame into the equivalent RemoteAction and
  // applies sequence gating. Returns false for malformed, stale or
  // non-input frames; move_rel_cumulative frames carry their exact delta in
  // the output's dx/dy fields. When a relative-mode click embeds cumulative
  // counters that are ahead of the applied motion, |pre_click_motion| gains
  // a move_relative action covering exactly the missing displacement — the
  // caller must queue it immediately before the click so the batch boundary
  // holds even when unreliable motion packets were lost. Network callback
  // thread.
  bool DecodeBinaryInput(const std::string& remote_id, const char* data,
                         size_t size, RemoteAction& output,
                         RemoteAction* pre_click_motion = nullptr);
  std::string gallery_group_control_id_;

  void ResetRemoteServiceStatus(RemoteSession& props);
  void ApplyRemoteServiceStatus(RemoteSession& props,
                                const ServiceStatus& status);
  RemoteUnlockState GetRemoteUnlockState(const RemoteSession& props) const;
#if _WIN32
  void ResetLocalWindowsServiceState(bool clear_pending_sas);
  std::string WindowsInputStage() const {
    std::lock_guard lock(windows_input_stage_mutex_);
    return windows_input_stage_;
  }
  void PublishWindowsInputStage() {
    std::lock_guard lock(windows_input_stage_mutex_);
    windows_input_stage_ = local_service_status_received_
                               ? local_interactive_stage_ : std::string{};
  }
#endif

#ifdef __APPLE__
  void StartMacPermissionMigration(bool retry);
  std::future<MacPermissionMigrationResult> mac_permission_migration_task_;
  bool mac_permission_migration_failed_ = false;
  bool mac_permission_dialog_dismissed_ = false;
  bool mac_permission_dialog_requested_ = false;
  struct MacPermissionSample {
    bool screen_recording;
    bool accessibility;
    std::optional<bool> microphone;
    ScreenLockState lock;
  };
  ScreenLockState mac_session_lock_ = ScreenLockState::unknown;
  std::future<MacPermissionSample> mac_permission_probe_;
  bool mac_microphone_probe_requested_ = false;
  bool mac_microphone_can_request_ = false;
  static MacPermissionSample ReadMacPermissions(bool microphone);
  static bool CheckScreenRecordingPermission();
  static bool CheckAccessibilityPermission();
  void OpenScreenRecordingPreferences();
  void OpenAccessibilityPreferences();
  void RefreshMacPermissionStatus(bool force);
  bool EnsureMacScreenRecordingPermission();
  bool EnsureMacAccessibilityPermission();
#endif

  PrivacyController privacy_;
  // Host speaker mute state. The mute object is created lazily on the first
  // controller request and destroyed (restoring the original speaker state
  // through RAII) when the last requesting controller unmutes or drops.
  // Guarded by its own mutex because command handling runs on the RTC
  // received-data callback thread while disconnect cleanup runs elsewhere.
  std::mutex host_mute_mutex_;
  std::unique_ptr<HostAudioMute> host_audio_mute_;
  std::set<std::string> host_mute_requesters_;
  // Last report delivered on each subscribed connection, under connection_status_mutex_.
  std::map<std::string, std::optional<HostMuteState>> host_mute_reports_;
  std::atomic<bool> host_mute_report_due_{false};
  std::chrono::steady_clock::time_point next_host_mute_poll_{};
  // Set before initializing callbacks; immutable for the process lifetime.
  bool unattended_host_ = false;
  bool managed_host_frontend_ = false;
  // Only direct LAN controllers get the wake address. A managed frontend
  // must not advertise capture capabilities on the service's mirrored route.
  std::string BuildHostInformation(bool advertise_trust = false,
      const std::vector<DisplayResolutionPreference>& preferences = {},
      bool direct_controller = false,
      const std::vector<DisplayResolutionInfo>* resolutions = nullptr, bool data_only = false,
      const std::string& for_controller = {});
  void AnnounceHostCapabilities(const std::string& id);
  bool ShellDragScreenPoint(const std::string& remote, int display, float x, float y,
                            shell_drag::Point& point);
#ifdef _WIN32
  std::shared_ptr<LocalHostChannel> local_host_;
  // The service owns the capture display for mirrored ID connections.
  int mirrored_drag_display_ = -1;
  shell_drag::DisplayBounds mirrored_drag_bounds_;
  std::atomic<bool> local_gui_ready_{false};
  std::atomic<bool> local_gui_settings_sync_{false};
  std::atomic<bool> local_gui_file_transfer_{false};
  std::optional<bool> local_file_transfer_sent_;
  std::mutex local_host_state_mutex_;
  std::map<std::string, nlohmann::json> local_controller_info_;
  std::map<std::string, uint64_t> mirrored_controllers_;
  uint64_t next_local_host_status_ = 0;
  LocalHostStatus local_host_status_;
  std::atomic<bool> local_host_profile_dirty_{true};
  nlohmann::json pending_local_config_;
  uint64_t next_local_config_request_ = 0;
  bool local_config_sent_ = false;
  std::atomic<std::optional<bool>> mirrored_assistance_;
  std::optional<bool> local_cursor_hidden_sent_;
  std::optional<bool> local_cursor_request_sent_;
  bool local_cursor_policy_ready_ = false;
  bool host_cursor_default_ = true, host_cursor_preference_ = true;
  std::atomic<uint64_t> host_capture_tick_{0};
  bool ForwardUserSessionData(const std::string& id, const std::string& stream,
                              const char* data, size_t size, bool trusted);
  bool IsUserSessionFileFrame(std::string_view stream, const char* data, size_t size) const;
  void PublishLocalHostStatus();
  bool SendLocalHostCommand(nlohmann::json message);
#endif
  bool UserSessionFeaturesAvailable() const {
#ifdef _WIN32
    return !unattended_host_ || local_gui_ready_.load();
#else
    return !unattended_host_;
#endif
  }
  // Shared-capture cursor policy keyed by authorized controller. Guarded by
  // its own mutex because requests arrive on transport callbacks while the
  // tick resolves and acknowledges them.
  CursorModeHost cursor_modes_;
  std::chrono::steady_clock::time_point next_cursor_mode_ack_retry_{};
  // Controllers whose next cursor state must carry a fresh position despite
  // the short input-echo suppression window. Inserted by the UI tick, consumed
  // by the UI tick, and erased by transport-thread disconnect cleanup.
  std::mutex cursor_position_refresh_mutex_;
  std::set<std::string> cursor_position_refresh_;
  PrivacySessionPolicy privacy_sessions_;
  std::mutex privacy_commands_mutex_;
  std::deque<std::pair<std::string, PrivacyCommand>> privacy_commands_;
  struct PendingSuperScreenCommand {
    std::string remote_id;
    std::weak_ptr<PeerEventHandler> source;
    SuperScreenCommand command;
  };
  std::mutex super_screen_commands_mutex_;
  std::deque<PendingSuperScreenCommand> super_screen_commands_;
  struct PendingDisplayResolution {
    std::string remote_id;
    std::weak_ptr<PeerEventHandler> source;
    DisplayResolutionChange change;
    uint64_t epoch;
  };
  struct PendingSessionVirtualDisplay {
    std::string remote_id;
    std::weak_ptr<PeerEventHandler> source;
    uint64_t generation;
    SessionVirtualDisplayCommand command;
    DisplayResolutionState::Clock::time_point capture_deadline{};
  };
  bool SessionVirtualControllerActive(const PendingSessionVirtualDisplay& request);
  void SendSessionVirtualResult(const PendingSessionVirtualDisplay& request,
                                bool accepted, const std::string& key = {});
  std::mutex display_resolution_commands_mutex_;
  std::deque<PendingDisplayResolution> display_resolution_commands_;
  std::vector<PendingSessionVirtualDisplay> session_virtual_commands_;
#if defined(__APPLE__) || defined(_WIN32)
  // Application-thread ownership, independent of capture slot reuse.
  struct SessionVirtualLease {
    // The macOS display ID, or the Windows provisioning ticket.
    uint32_t native_id;
    PendingSessionVirtualDisplay owner;
    std::string key;
    std::optional<PendingSessionVirtualDisplay> pending;
    DisplayResolutionState::Clock::time_point deadline;
    DisplayResolutionState::Clock::time_point next_probe;
    bool releasing = false;
    std::string retain_for_key;
    bool detached = false;
  };
  std::vector<SessionVirtualLease> session_virtual_leases_;
  // Shared by all leases of one connection, even if it closes before the next tick.
  std::unordered_map<uint64_t, std::string> session_virtual_keep_intent_;
  std::optional<PendingSessionVirtualDisplay> last_session_virtual_release_;
  void BeginSessionVirtualRelease(SessionVirtualLease& lease);
#endif
#ifdef _WIN32
  // Super Screen and the session output never share one desktop topology.
  // Returns false once the removal of the session output has stalled.
  bool RetireSessionVirtualForSuperScreen();
#endif
  struct InitialDisplayResolutions {
    std::weak_ptr<PeerEventHandler> source;
    DisplayResolutionStartup state;
    uint64_t generation = 0;
  };
  std::map<std::string, InitialDisplayResolutions> initial_display_resolutions_;
  uint64_t next_display_resolution_startup_ = 0;
  std::vector<DisplayResolutionInfo> last_display_resolutions_;
  uint64_t next_display_resolution_poll_ = 0;
  uint64_t incomplete_topology_since_ = 0;
#ifdef _WIN32
  std::future<std::vector<DisplayResolutionInfo>> display_poll_;
  uint64_t display_poll_epoch_ = 0;
#endif
  // Incremented when the last incoming controller disconnects. Keep the
  // boundary even if a new connection arrives before the application tick.
  std::atomic<uint64_t> display_resolution_epoch_{0};
  uint64_t handled_display_resolution_epoch_ = 0;
  uint64_t next_display_resolution_restore_ = 0;
  DisplayResolutionRestoration display_resolution_restoration_;
  bool privacy_settings_changed_ = false;
  uint32_t last_privacy_revision_ = 0;
  uint64_t last_privacy_status_tick_ = 0;
  // Only one inbound snapshot/prompt can be staged at a time. The UI and
  // transport share pending state, but only the local UI can decide it.
  std::mutex host_settings_sync_mutex_;
  std::optional<HostSettingsOffer> host_settings_sync_;
  settings_sync::Clock::time_point next_settings_offer_{};
  // One input and one output per runtime. Capture can open only after the
  // authorized peer has reserved a real playback device for the request.
  pad::Host gamepad_host_;
  std::mutex microphone_mutex_;
  struct MicrophoneCapture {
    std::weak_ptr<RemoteSession> session;
    SDL_AudioStream* stream = nullptr;
    uint32_t request = 0;
    uint64_t deadline_ms = 0;
    bool received_ready = false;
    bool sent_probe = false;
    bool receiver_played = false;
    bool sent_capture = false;
    uint64_t next_probe_ms = 0;
  } microphone_capture_;
  uint32_t microphone_next_request_ = 0;
  struct MicrophonePlayback {
    std::string id;
    std::shared_ptr<PeerEventHandler> source;
    SDL_AudioStream* stream = nullptr;
    uint32_t request = 0;
    uint64_t deadline_ms = 0, last_report_ms = 0;
    int last_queued = 0;
#ifdef _WIN32
    uint32_t destination = 0;
    uint64_t next_check_ms = 0;
#endif
  } microphone_playback_;
#ifdef _WIN32
  voice::CableMonitor microphone_cable_;
  std::atomic<voice::CableBlock> microphone_cable_warning_{voice::CableBlock::none};
  std::atomic<bool> microphone_cable_dirty_{false};
  const char* CableWarning() const;
  bool UnmuteCableInputFromSettings();
#endif
  std::map<std::string, std::weak_ptr<PeerEventHandler>> microphone_secure_routes_;
  std::atomic<bool> microphone_playback_allowed_{true};
  std::atomic<uint64_t> suppress_system_audio_until_ms_{0};
  PortForwardController port_forward_;
  ClipboardController clipboard_;
  SessionDeviceManager devices_;
  FileTransferManager transfers_;
  SettingsManager settings_;
  KeyboardController keyboard_;
  RemoteInputDispatcher remote_input_;
  std::shared_ptr<PeerEventHandler> peer_events_;
  // Wakes the UI thread so a decoded frame is presented immediately instead of
  // waiting for the next fallback timer tick. Set once by the application shell
  // (macOS uses its display scheduler, other platforms post to the Slint event
  // loop) and cleared during shutdown.
  std::shared_ptr<const std::function<void()>> video_frame_wakeup_;
  void NotifyVideoFrameReady(RemoteSession& session) {
    session.frame_dirty_ = true;
    if (auto wake = std::atomic_load_explicit(&video_frame_wakeup_,
                                              std::memory_order_acquire))
      (*wake)();
  }

 private:
  friend class PortForwardController;
  friend class ClipboardController;
  friend class SessionDeviceManager;
  friend class FileTransferManager;
  friend class SettingsManager;
  friend class KeyboardController;
  friend class PeerEventHandler;
};

}  // namespace crossdesk

#endif
