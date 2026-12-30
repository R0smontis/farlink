#include "runtime/gui_runtime.h"

#include <SDL3/SDL_timer.h>
#include <openssl/err.h>
#include <openssl/pem.h>
#include <openssl/x509v3.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <fstream>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#include <web_clipboard_protocol.h>
#include <video_frame_rate.h>
#include <input_wire.h>
#include "common/private_file.h"
#include "localization.h"
#include "rd_log.h"
#include "features/input/input_admission.h"
#include "features/input/key_mapping.h"
#include "features/input/trackpad_scroll_policy.h"
#include "features/settings/bitrate_cap_preset.h"
#include "features/settings/video_quality_preset.h"
#include "network/network_proxy.h"
#ifdef _WIN32
#include "platform/windows/input/windows_input_injector.h"
#include "platform/windows/service/autostart_control.h"
#include "service_host.h"
#endif
#if defined(__linux__) && !defined(__OHOS__)
#include "platform/linux/headless/headless_console.h"
#endif

namespace crossdesk {
namespace {

std::string ColonHex(const unsigned char* bytes, size_t size) {
  constexpr char hex[] = "0123456789ABCDEF";
  std::string text;
  if (size) text.reserve(size * 3 - 1);
  for (size_t i = 0; i < size; ++i) {
    if (i) text.push_back(':');
    text.push_back(hex[bytes[i] >> 4]);
    text.push_back(hex[bytes[i] & 15]);
  }
  return text;
}

std::string CertificateFingerprint(X509* certificate) {
  unsigned char digest[EVP_MAX_MD_SIZE];
  unsigned int size = 0;
  if (X509_digest(certificate, EVP_sha256(), digest, &size) != 1) return {};
  return ColonHex(digest, size);
}

bool ParseTlsEndpoint(const std::string& host, int port,
                      MiniRtcSignalServerAddress& endpoint) {
  if (MiniRtcParseSignalServerAddress(host.data(), host.size(), &endpoint) != 0)
    return false;
  if (!endpoint.port) endpoint.port = port;
  return endpoint.port > 0 && endpoint.port <= 65535;
}

std::string UnbracketHost(const char* value) {
  std::string host(value);
  if (!host.empty() && host.front() == '[') host = host.substr(1, host.size() - 2);
  return host;
}

}  // namespace

int GuiRuntime::SetSuperScreenKeepOnDisconnect(const std::string& remote_id,
                                               bool keep) {
  const auto session = FindRemoteSession(remote_id);
  if (!session) return keep ? -1 : 0;
  bool virtual_supported = false;
  bool has_virtual_lease = false;
  {
    std::lock_guard lock(session->display_resolution_mutex_);
    virtual_supported = session->display_resolution_.virtual_supported;
    has_virtual_lease = !session->display_resolution_.virtual_keys.empty() ||
                        !session->display_resolution_.virtual_key.empty();
  }
  if (!session->supports_super_screen_ && !virtual_supported && !has_virtual_lease) {
    return keep ? -1 : 0;
  }
  RemoteAction action{};
  action.type = ControlType::super_screen_disconnect;
  auto& command = action.super_screen;
  {
    std::lock_guard lock(session->super_screen_mutex_);
    const auto& current = session->super_screen_state_;
    const bool super_screen_active =
        current.accepted && current.enabled && !session->super_screen_pending_;
    // Restoration is the default, including on legacy hosts. A timed-out
    // keep request may still have arrived, so explicitly revoke it on retry.
    if (!keep && !session->super_screen_keep_requested_ &&
        !current.keep_on_disconnect) return 0;
    if (keep && !super_screen_active && !has_virtual_lease) return -1;
    do {
      command.request_id = ++session->next_super_screen_request_id_;
    } while (!command.request_id);
    command.keep_on_disconnect = keep;
    session->super_screen_disconnect_ack_ = 0;
    session->super_screen_disconnect_intent_ = keep;
    if (keep) session->super_screen_keep_requested_ = true;
  }
  const auto message = action.to_json();
  {
    std::shared_lock lock(remote_sessions_mutex_);
    if (!session->peer_ || session->closing_ || session->watch_only_ ||
        session->view_only_locked_ || session->connection_status_ != MiniRtcConnectionConnected ||
        MiniRtcSendReliableDataFrame(session->peer_, message.data(), message.size(),
                                     session->control_data_label_.c_str()) != 0)
      return -1;
  }
  // Transport callbacks complete this handshake directly. Waiting for a GUI
  // tick here would deadlock the controller's own disconnect operation.
  std::unique_lock lock(session->super_screen_mutex_);
  if (!session->super_screen_disconnect_cv_.wait_for(lock, std::chrono::seconds(2), [&] {
        return session->super_screen_disconnect_ack_ == command.request_id;
      }) || !session->super_screen_disconnect_accepted_) return -1;
  session->super_screen_keep_requested_ = keep;
  return 0;
}

std::string GuiRuntime::InspectServerCertificateJson(const std::string& host, int port) const {
  // GetActiveSignalEndpoint copies host, port and CA under ConfigCenter's mutex.
  // No UI/runtime lock is held while DNS, connect and TLS inspection run.
  const auto active = CurrentAccountEndpoint();
  const auto& requested_host = host.empty() ? active.host : host;
  const int requested_port = host.empty() ? active.port : port;
  MiniRtcSignalServerAddress requested{}, configured{};
  const bool same_server = ParseTlsEndpoint(requested_host, requested_port, requested) &&
      ParseTlsEndpoint(active.host, active.port, configured) &&
      LowerAscii(requested.host) == LowerAscii(configured.host) && requested.port == configured.port;
  std::unique_ptr<char, decltype(&MiniRtcFreeString)> inspected(
      MiniRtcInspectServerCertificateWithRoute(requested_host.c_str(), requested_port,
          same_server ? active.ca_cert_path.c_str() : "", 10000, active.bypass_tunnels),
      MiniRtcFreeString);
  return inspected ? std::string(inspected.get())
                   : R"({"ok":false,"verify_error_code":"verify_failed","verify_error_detail":"out_of_memory"})";
}

GuiRuntime::TrustServerCertResult GuiRuntime::TrustServerCertificate(
    const std::string& host, int port, const std::string& expected_sha256,
    const std::string& pem) {
  TrustServerCertResult result;
  MiniRtcSignalServerAddress endpoint{};
  if (!config_center_ || !ParseTlsEndpoint(host, port, endpoint)) {
    result.error = "invalid_endpoint";
    return result;
  }
  if (pem.empty() || pem.size() > static_cast<size_t>((std::numeric_limits<int>::max)())) {
    result.error = "invalid_certificate";
    return result;
  }
  std::unique_ptr<BIO, decltype(&BIO_free)> input(
      BIO_new_mem_buf(pem.data(), static_cast<int>(pem.size())), BIO_free);
  std::unique_ptr<BIO, decltype(&BIO_free)> output(BIO_new(BIO_s_mem()), BIO_free);
  if (!input || !output) { result.error = "out_of_memory"; return result; }
  bool has_certificate = false;
  for (;;) {
    std::unique_ptr<X509, decltype(&X509_free)> certificate(
        PEM_read_bio_X509(input.get(), nullptr, nullptr, nullptr), X509_free);
    if (!certificate) break;
    if (!has_certificate) {
      result.fingerprint = CertificateFingerprint(certificate.get());
      if (result.fingerprint.empty()) { result.error = "invalid_certificate"; return result; }
      if (LowerAscii(result.fingerprint) != LowerAscii(expected_sha256)) {
        result.error = "fingerprint_mismatch";
        return result;
      }
      const auto hostname = UnbracketHost(endpoint.host);
      std::unique_ptr<ASN1_OCTET_STRING, decltype(&ASN1_OCTET_STRING_free)> ip(
          a2i_IPADDRESS(hostname.c_str()), ASN1_OCTET_STRING_free);
      const bool matched = ip
          ? X509_check_ip_asc(certificate.get(), hostname.c_str(), 0) == 1
          : X509_check_host(certificate.get(), hostname.c_str(), hostname.size(),
                X509_CHECK_FLAG_NEVER_CHECK_SUBJECT | X509_CHECK_FLAG_NO_PARTIAL_WILDCARDS,
                nullptr) == 1;
      if (!matched) { result.error = "hostname_mismatch"; return result; }
      if (X509_cmp_current_time(X509_get0_notBefore(certificate.get())) >= 0) {
        result.error = "not_yet_valid";
        return result;
      }
      if (X509_cmp_current_time(X509_get0_notAfter(certificate.get())) <= 0) {
        result.error = "expired";
        return result;
      }
    }
    has_certificate = true;
    if (PEM_write_bio_X509(output.get(), certificate.get()) != 1) {
      result.error = "invalid_certificate";
      return result;
    }
  }
  ERR_clear_error();  // PEM's end-of-input is not a TLS verification failure.
  if (!has_certificate) { result.error = "invalid_certificate"; return result; }
  char* encoded = nullptr;
  const auto size = BIO_get_mem_data(output.get(), &encoded);
  const std::string canonical_pem(encoded, static_cast<size_t>(size));
  const auto normalized_host = std::string(endpoint.host) + endpoint.target;
  const std::string authority = std::string(endpoint.host) + ":" + std::to_string(endpoint.port);
  unsigned char digest[EVP_MAX_MD_SIZE];
  unsigned int digest_size = 0;
  if (EVP_Digest(authority.data(), authority.size(), digest, &digest_size, EVP_sha256(), nullptr) != 1) {
    result.error = "invalid_endpoint";
    return result;
  }
  // Endpoint and certificate hashes contain no path metacharacters; including
  // the fingerprint also keeps a replacement separate until its config commits.
  auto key = ColonHex(digest, digest_size) + "-" + result.fingerprint;
  key.erase(std::remove(key.begin(), key.end(), ':'), key.end());
  std::error_code path_error;
  const auto path = std::filesystem::absolute(config_center_->ManagedTrustedCertsDir(), path_error) /
                    (key + ".pem");
  if (path_error) { result.error = "certificate_save_failed"; return result; }
  try {
    private_file::EnsureDirectory(path.parent_path());
    private_file::Write(path, canonical_pem);
  } catch (const std::exception&) {
    result.error = "certificate_save_failed";
    return result;
  }
  const auto previous = CurrentAccountEndpoint();
  const bool was_managed = config_center_->IsManagedSignalServerCaCert();
  const auto previous_cert = config_center_->GetSignalServerCaCertPath();
  if (config_center_->SetServerEndpoint(normalized_host, endpoint.port) != 0 ||
      config_center_->SetSelfHosted(true) != 0 ||
      config_center_->SetSignalServerCaCertPath(path.string()) != 0) {
    if (!was_managed || previous_cert != path.string()) {
      std::error_code error;
      std::filesystem::remove(path, error);
    }
    result.error = "config_save_failed";
    // A preceding endpoint write may already have succeeded. Never leave an
    // account session bound to that previous server or a stale signaling peer.
    AccountEndpointChanged();
    enable_self_hosted_ = config_center_->IsSelfHosted();
    CloseConnectionPeer();
    signal_rebuild_pending_ = true;
    return result;
  }
  const bool service_synced = PublishSharedIdentity(true);
  // The committed CA may already have replaced a managed file. Keep the local
  // runtime on that committed config even if shared-host publication fails.
  enable_self_hosted_ = true;
  const auto current = CurrentAccountEndpoint();
  if (previous.host != current.host || previous.port != current.port) AccountEndpointChanged();
  {
    std::lock_guard lock(account_state_mutex_);
    ClearAccountErrorLocked();
  }
  account_ui_dirty_.store(true, std::memory_order_release);
  CloseConnectionPeer();
  signal_rebuild_pending_ = true;
  result.ok = service_synced;
  if (!service_synced) result.error = "service_sync_failed";
  return result;
}

int GuiRuntime::ClearTrustedServerCertificate() {
  if (!config_center_) return -1;
  // ConfigCenter removes only its old managed file, after committing the clear.
  if (config_center_->ClearSignalServerCaCertPath() != 0) return -1;
  const bool service_synced = PublishSharedIdentity(true);
  {
    std::lock_guard lock(account_state_mutex_);
    ClearAccountErrorLocked();
  }
  account_ui_dirty_.store(true, std::memory_order_release);
  CloseConnectionPeer();
  signal_rebuild_pending_ = true;
  return service_synced ? 0 : -1;
}

std::string GuiRuntime::TrustedServerCertFingerprint() const {
  if (!config_center_) return {};
  const auto path = config_center_->GetSignalServerCaCertPath();
  if (path.empty()) return {};
  std::ifstream file(std::filesystem::path(path), std::ios::binary);
  if (!file) return {};
  // Read only enough for the first PEM certificate, not an unbounded CA file.
  std::array<char, 64 * 1024> bytes;
  file.read(bytes.data(), bytes.size());
  const auto size = file.gcount();
  if (size <= 0) return {};
  std::unique_ptr<BIO, decltype(&BIO_free)> bio(
      BIO_new_mem_buf(bytes.data(), static_cast<int>(size)), BIO_free);
  std::unique_ptr<X509, decltype(&X509_free)> certificate(
      bio ? PEM_read_bio_X509(bio.get(), nullptr, nullptr, nullptr) : nullptr, X509_free);
  if (!certificate) { ERR_clear_error(); return {}; }
  return CertificateFingerprint(certificate.get());
}

bool GuiRuntime::IsTrustedServerCertManaged() const {
  return config_center_ && config_center_->IsManagedSignalServerCaCert();
}

GuiRuntime::GuiRuntime()
    : port_forward_(*this), clipboard_(*this), devices_(*this), transfers_(*this), settings_(*this),
      keyboard_(*this),
      remote_input_(
          [this](const std::string& id, const RemoteAction& action) {
#ifdef _WIN32
            ScopedUserDesktopInputThread input_thread;
#endif
            return ApplyRemoteInput(id, action);
          },
          [this](const std::string& id) {
#ifdef _WIN32
            ScopedUserDesktopInputThread input_thread;
#endif
            const bool keys_released =
                keyboard_.ReleaseRemotePressedKeys(id, "input_queue_reset");
            const bool mouse_released = devices_.ReleaseRemoteMouseButtons(id);
            std::lock_guard lock(remote_pointer_input_mutex_);
            last_remote_pointer_input_time_.erase(id);
            return keys_released && mouse_released ? InputOutcome::applied
                                                   : InputOutcome::failed;
          },
          [](const std::string& id, int64_t queued_ms, int64_t execution_ms,
             InputOutcome outcome) {
            LOG_DEBUG("Remote input result for peer={}", id);
            LOG_WARN(
                "Remote input result: queue_ms={} execution_ms={} result={}",
                queued_ms, execution_ms, InputOutcomeName(outcome));
          },
          [this] { return devices_.ResetToInitialDisplay(); },
          [this](const std::string& id, unsigned mask) {
#ifdef _WIN32
            ScopedUserDesktopInputThread input_thread;
#endif
            return devices_.ReleaseRemoteMouseButtons(id, mask)
                       ? InputOutcome::applied : InputOutcome::failed;
          }) {}

GuiRuntime::~GuiRuntime() {
  {
    std::lock_guard lock(automation_mutex_);
    automation_closing_ = true;
    automation_tasks_.clear();
  }
  // Worker admission callbacks require the live controller and input state.
  desktop_automation_.Stop();
  DrainAccountTasks();
  remote_input_.Stop();
#if _WIN32
  windows_rdp_handoff_allowed_->store(false, std::memory_order_relaxed);
  windows_rdp_handoff_connected_->store(false, std::memory_order_relaxed);
  if (windows_service_worker_) windows_service_worker_->Reset();
#endif
  clipboard_.Shutdown();
  lan_.reset();
  transfers_.Shutdown();
  WaitForSessionCleanup();
  HandleSessionVirtualDisplay(true);
  RestoreHostDisplayResolutions(true);
}

void GuiRuntime::SendRemoteInput(const RemoteAction& action, float wheel_delta) {
  const bool mouse = action.type == ControlType::mouse;
  const bool mouse_move = mouse && (action.m.flag == MouseFlag::move ||
                                    action.m.flag == MouseFlag::move_relative);
  if (!mouse && action.type != ControlType::keyboard &&
      action.type != ControlType::keyboard_state)
    return;
  const std::string& target_id = controlled_remote_id_;
  if (target_id.empty()) return;
  const bool group = gallery_group_control_id_ == target_id;
  const bool releasing = mouse
      ? IsMouseButtonUp(action.m.flag)
      : action.type == ControlType::keyboard
          ? action.k.flag == KeyFlag::key_up : action.ks.pressed_count == 0;
  const auto available = [](const auto& props) {
    return props && SessionAcceptsRemoteInput(
                        props->peer_ != nullptr, props->closing_.load(),
                        props->watch_only_.load() ||
                            props->view_only_locked_.load(),
                        props->connection_status_.load() ==
                            MiniRtcConnectionStatus::MiniRtcConnectionConnected);
  };
  std::shared_lock lock(remote_sessions_mutex_);
  const auto source = remote_sessions_.find(target_id);
  // A lost leader must stop new input, but its followers still need key/button
  // releases before group control is cleared by the UI. A click or key edge
  // additionally requires the source session to still own control; releases
  // stay exempt so an already closing transition cannot strand a held input.
  if (!releasing &&
      (source == remote_sessions_.end() || !source->second ||
       !SessionAcceptsControlInput(
           source->second->peer_ != nullptr,
           source->second->closing_.load(),
           source->second->watch_only_.load() ||
               source->second->view_only_locked_.load(),
           source->second->connection_status_.load() ==
               MiniRtcConnectionStatus::MiniRtcConnectionConnected,
           source->second->control_mouse_)))
    return;
  const bool wheel = mouse && (action.m.flag == MouseFlag::wheel_vertical ||
                               action.m.flag == MouseFlag::wheel_horizontal);
  std::string message;
  for (const auto& [id, props] : remote_sessions_) {
    if ((!group && id != target_id) || !available(props)) continue;
    if (mouse && action.m.flag >= MouseFlag::move_relative &&
        !CanSendMouseFlag(action.m.flag, props->supports_relative_mouse_.load(),
                          props->supports_mouse_side_buttons_.load()))
      continue;
    const bool binary = props->supports_binary_input_.load(std::memory_order_acquire);
    // Ctrl<->Command is opt-in per device and resolved per session, so a
    // same-platform group follower never inherits the leader's mapping. Local
    // chord recognition above already ran on the original action.
    const bool remap_ctrl_command =
        !mouse && props->ctrl_cmd_swap_active_.load(std::memory_order_relaxed);
    std::optional<RemoteAction> mapped_action;
    const RemoteAction* outgoing = &action;
    if (remap_ctrl_command) {
      mapped_action.emplace(action);
      RemapCtrlCommandAction(*mapped_action);
      outgoing = &*mapped_action;
    }
    if (wheel) {
#if defined(__APPLE__)
      constexpr HostPlatform kLocalPlatform = HostPlatform::MacOS;
#elif defined(_WIN32)
      constexpr HostPlatform kLocalPlatform = HostPlatform::Windows;
#elif defined(__OHOS__)
      constexpr HostPlatform kLocalPlatform = HostPlatform::HarmonyOS;
#else
      constexpr HostPlatform kLocalPlatform = HostPlatform::Linux;
#endif
      const int percent = config_center_->GetWheelSensitivityPercent(
          props->device_preference_key_);
      const bool vertical = action.m.flag == MouseFlag::wheel_vertical;
      const auto remote_platform =
          props->remote_platform_atomic_.load(std::memory_order_relaxed);
      const float adjusted_delta = TransformTrackpadScrollDelta(
          vertical, wheel_delta, kLocalPlatform, remote_platform,
          props->invert_scroll_enabled_.load(std::memory_order_relaxed));
      if (adjusted_delta == 0.0f) continue;
      const int steps = WheelFallbackSteps(
          props->scroll_, binary, vertical, adjusted_delta, percent,
          kLocalPlatform, remote_platform, action.m.position);
      if (binary) {
        // Pixel-precise path: logical pixel deltas scale by sensitivity and
        // ride the binary wire as exact continuous values — no quantization,
        // no remainder state. Hosts without native pixel injection
        // (Windows/Linux) accumulate the same stream into their notch-based
        // APIs on the receive side, so nothing is ever dropped.
        const double scaled =
            static_cast<double>(adjusted_delta) * percent / 100.0;
        if (scaled == 0) continue;
        const uint64_t now_us = input_wire::Encoder::NowMicroseconds();
        // Scroll-before-move sync: ScrollPixel carries no coordinates, so if
        // the pointer moved over a different pane (or the preceding unreliable
        // move dropped), push an ordered absolute move on the reliable mouse
        // stream first so the host scrolls under the exact pointer location.
        if (action.m.position != MousePosition::current &&
            std::isfinite(action.m.x) && std::isfinite(action.m.y)) {
          const bool synced = props->last_pointer_synced_.load(std::memory_order_relaxed);
          const float prev_x = props->last_synced_pointer_x_.load(std::memory_order_relaxed);
          const float prev_y = props->last_synced_pointer_y_.load(std::memory_order_relaxed);
          if (!synced || std::abs(action.m.x - prev_x) > 1e-4f ||
              std::abs(action.m.y - prev_y) > 1e-4f) {
            std::array<char, input_wire::kMaxPacketBytes> move_frame{};
            std::size_t move_size = 0;
            {
              std::lock_guard enc_lock(props->input_encoder_mutex_);
              move_size = props->input_encoder_.EncodeMoveAbs(
                  move_frame.data(), action.m.x, action.m.y, now_us);
            }
            if (move_size > 0 &&
                MiniRtcSendReliableDataFrame(props->peer_, move_frame.data(),
                                             move_size,
                                             props->mouse_label_.c_str()) == 0) {
              props->last_synced_pointer_x_.store(action.m.x, std::memory_order_relaxed);
              props->last_synced_pointer_y_.store(action.m.y, std::memory_order_relaxed);
              props->last_pointer_synced_.store(true, std::memory_order_relaxed);
            }
          }
        }
        const float dx_px = vertical ? 0.0f : static_cast<float>(scaled);
        const float dy_px = vertical ? static_cast<float>(scaled) : 0.0f;
        std::array<char, input_wire::kHeaderBytes> frame{};
        std::size_t frame_size = 0;
        {
          std::lock_guard enc_lock(props->input_encoder_mutex_);
          frame_size = props->input_encoder_.EncodeScrollPixel(
              frame.data(), dx_px, dy_px,
              static_cast<int16_t>(vertical ? 0 : steps),
              static_cast<int16_t>(vertical ? steps : 0), now_us);
        }
        if (frame_size == 0) continue;
        {
          std::lock_guard cursor_lock(props->remote_cursor_state_mutex_);
          props->cursor_presentation_.NoteInput(SDL_GetTicks());
        }
        const int result = MiniRtcSendReliableDataFrame(
            props->peer_, frame.data(), frame_size,
            props->mouse_label_.c_str());
        if (result != 0) LOG_WARN("Send remote input failed, ret={}", result);
        continue;
      }
      if (steps == 0) continue;
      RemoteAction scaled{};
      scaled.type = ControlType::mouse;
      scaled.m = action.m;
      scaled.m.s = steps;
      message = scaled.to_json();
    }
    if (mouse) {
      std::lock_guard cursor_lock(props->remote_cursor_state_mutex_);
      props->cursor_presentation_.NoteInput(SDL_GetTicks());
    }
    if (binary) {
      // Zero-allocation binary path: fixed 32-byte frames built on the
      // stack, no JSON DOM anywhere on the input hot path.
      std::array<char, input_wire::kMaxPacketBytes> frame{};
      std::size_t frame_size = 0;
      const uint64_t now_us = input_wire::Encoder::NowMicroseconds();
      std::lock_guard enc_lock(props->input_encoder_mutex_);
      auto& encoder = props->input_encoder_;
      if (mouse) {
        switch (action.m.flag) {
          case MouseFlag::move:
            frame_size =
                encoder.EncodeMoveAbs(frame.data(), action.m.x, action.m.y,
                                      now_us);
            props->last_synced_pointer_x_.store(action.m.x, std::memory_order_relaxed);
            props->last_synced_pointer_y_.store(action.m.y, std::memory_order_relaxed);
            props->last_pointer_synced_.store(true, std::memory_order_relaxed);
            break;
          case MouseFlag::move_relative:
            encoder.AddRelative(action.m.dx, action.m.dy);
            frame_size = encoder.EncodeRelative(frame.data(), now_us);
            props->last_pointer_synced_.store(false, std::memory_order_relaxed);
            break;
          case MouseFlag::left_down:
          case MouseFlag::left_up:
          case MouseFlag::right_down:
          case MouseFlag::right_up:
          case MouseFlag::middle_down:
          case MouseFlag::middle_up:
          case MouseFlag::back_down:
          case MouseFlag::back_up:
          case MouseFlag::forward_down:
          case MouseFlag::forward_up:
            if (action.m.position == MousePosition::current) {
              frame_size = encoder.EncodeMouseButtonCumulative(
                  frame.data(), action.m.flag, 0, now_us);
            } else {
              frame_size = encoder.EncodeMouseButton(
                  frame.data(), action.m.x, action.m.y, action.m.flag, 0, now_us);
              props->last_synced_pointer_x_.store(action.m.x, std::memory_order_relaxed);
              props->last_synced_pointer_y_.store(action.m.y, std::memory_order_relaxed);
              props->last_pointer_synced_.store(true, std::memory_order_relaxed);
            }
            break;
          default:
            break;
        }
      } else if (action.type == ControlType::keyboard) {
        frame_size = encoder.EncodeKey(frame.data(), outgoing->k.key_value,
                                       outgoing->k.scan_code,
                                       outgoing->k.extended, outgoing->k.flag,
                                       now_us);
      } else if (action.type == ControlType::keyboard_state) {
        frame_size =
            encoder.EncodeKeyState(frame.data(), outgoing->ks, now_us);
      }
      if (frame_size == 0) continue;
      const int result = mouse_move
          ? MiniRtcSendDataFrame(props->peer_, frame.data(), frame_size,
                          props->data_label_.c_str())
          : MiniRtcSendReliableDataFrame(
                props->peer_, frame.data(), frame_size,
                mouse ? props->mouse_label_.c_str()
                      : props->keyboard_label_.c_str());
      if (result != 0) LOG_WARN("Send remote input failed, ret={}", result);
      continue;
    }
    // Reuse exactly the leader's mapped coordinates and key metadata. Neither
    // gallery filters nor the follower's preview dimensions affect input.
    // Move updates supersede old positions and must not wait for KCP retries.
    // Use the negotiated unreliable stream; clicks and wheel events remain
    // on the reliable mouse stream, with their own absolute coordinates.
    std::string remapped_message;
    if (remap_ctrl_command) remapped_message = outgoing->to_json();
    else if (message.empty()) message = action.to_json();
    const std::string& wire_message =
        remap_ctrl_command ? remapped_message : message;
    const int result = mouse_move
        ? MiniRtcSendDataFrame(props->peer_, wire_message.data(),
                        wire_message.size(), props->data_label_.c_str())
        : MiniRtcSendReliableDataFrame(
              props->peer_, wire_message.data(), wire_message.size(),
              mouse ? props->mouse_label_.c_str() : props->keyboard_label_.c_str());
    if (result != 0) LOG_WARN("Send remote input failed, ret={}", result);
  }
}

void GuiRuntime::SeedSessionDevicePreferences(RemoteSession& props,
                                              bool background) {
  if (props.device_preference_key_.empty()) return;
  if (props.device_prefs_seeded_.exchange(true)) return;
  const std::string& key = props.device_preference_key_;

  {
    std::lock_guard settings_lock(props.video_settings_mutex_);
    const int preferred = config_center_->GetDeviceVideoFrameRatePreference(key);
    const int preset = config_center_->GetVideoQualityPreset(key);
    props.video_quality_preset_.store(preset);
    props.quality_preset_seeded_.store(true);
    const int quality = VideoQualityPresetWireQuality(ClampVideoQualityPreset(preset));
    constexpr auto adaptive_wire = static_cast<uint8_t>(VideoAdaptiveResolutionMode::kDisabled);
    const int tier = NearestVideoFrameRateTier(preferred);
    const int preference = EffectiveDegradationPreference(tier, adaptive_wire);
    props.video_settings_.quality = quality;
    props.video_settings_.frame_rate = tier;
    props.video_settings_.preference = preference;
    props.video_settings_.adaptive_resolution = adaptive_wire;
    props.applied_video_settings_.quality = quality;
    props.applied_video_settings_.frame_rate = tier;
    props.applied_video_settings_.preference = preference;
    props.applied_video_settings_.adaptive_resolution = adaptive_wire;
    props.requested_video_frame_rate_ = preferred;
  }

  {
    const bool custom_enabled = config_center_->IsCustomBitrateEnabled(key);
    const int custom_mbps = BitrateCapPreset::ClampCustomMbps(
        config_center_->GetCustomBitrateMbps(key));
    const int cap_bps = custom_enabled
                            ? custom_mbps * 1'000'000
                            : VideoQualityPresetBitrate(ClampVideoQualityPreset(
                                  props.video_quality_preset_.load()));
    props.custom_bitrate_enabled_.store(custom_enabled);
    props.custom_bitrate_mbps_.store(custom_mbps);
    props.video_bitrate_cap_bps_.store(cap_bps);
    props.bitrate_cap_seeded_.store(true);
    if (cap_bps > 0 || props.video_quality_preset_.load() != 0) {
      props.preview_needs_sync_ = true;
    }
  }

  props.invert_scroll_enabled_.store(
      config_center_->IsInvertScrollEnabled(key), std::memory_order_relaxed);
  props.trackpad_pinch_zoom_enabled_.store(
      config_center_->IsTrackpadPinchZoomEnabled(key), std::memory_order_relaxed);

  if (!background) {
    props.audio_capture_button_pressed_ = config_center_->IsRemoteAudioEnabled(key);
    if (!props.view_only_locked_.load()) {
      if (config_center_->IsWatchModeEnabled(key)) {
        props.watch_only_.store(true, std::memory_order_release);
        props.control_mouse_ = false;
        props.enable_mouse_control_ = false;
      }
      props.host_mute_requested_.store(config_center_->IsHostMuteEnabled(key));
    }
  }
}

bool GuiRuntime::PrepareSharedGuiIdentity(bool import_existing) {
#ifdef _WIN32
  if (!SupportsServiceAutostart() || shared_identity_) return true;
  if (!import_existing && settings_.Save() != 0) return false;
  if (peer_) {
    CloseConnectionPeer();
    WaitForSessionCleanup();
  }
  std::string error;
  if (!import_existing && !SharedHostIdentity::Prepare(
      path_manager_->GetCachePath(), path_manager_->GetConfigPath() / "trusted-devices",
      config_center_->ExportSharedHostConfig(), error)) {
    LOG_ERROR("Cannot prepare persistent host: {}", error);
    return false;
  }
  auto identity = SharedHostIdentity::AttachGui(path_manager_->GetCachePath(),
      path_manager_->GetConfigPath() / "trusted-devices", import_existing, error);
  if (!identity ||
      (import_existing && config_center_->ApplySharedHostConfig(identity->HostConfig()) != 0)) {
    LOG_ERROR("Cannot load the machine identity: {}", error);
    return false;
  }
  shared_identity_ = std::move(identity);
  managed_host_frontend_ = true;
  StartCrossDeskService();
#else
  (void)import_existing;
#endif
  return true;
}

bool GuiRuntime::PublishSharedIdentity(bool include_config) {
#ifdef _WIN32
  if (managed_host_frontend_) {
    if (!include_config) return true;
    pending_local_config_ =
        {{"op", "config"}, {"config", config_center_->ExportSharedHostConfig()},
         {"privacy_on_connect", config_center_->IsEnablePrivacyScreen()},
         {"request", ++next_local_config_request_}};
    local_config_sent_ = false;
    return true;  // Tick sends after startup/reattachment; errors return to the UI.
  }
  if (shared_identity_) {
    local_host_profile_dirty_ = true;
    std::string error;
    if (!shared_identity_->Publish(include_config ? config_center_->ExportSharedHostConfig()
                                                 : std::string{}, error)) {
      LOG_ERROR("Cannot synchronize the shared device identity: {}", error);
      return false;
    }
  }
#else
  (void)include_config;
#endif
  return true;
}

int GuiRuntime::CreateConnectionPeer() {
  // Tick retries after the old peer's leave notification and socket shutdown.
  if (connection_peer_cleanup_.valid()) return 0;
  signal_rebuild_pending_ = false;
  {
    std::unique_lock lock(remote_sessions_mutex_);
    peer_events_ = std::make_shared<PeerEventHandler>(*this);
  }
  params_.use_cfg_file = false;

  std::string signal_server_ip;
  int signal_server_port;

  if (config_center_->IsSelfHosted()) {
    signal_server_ip = config_center_->GetSignalServerHost();
    signal_server_port = config_center_->GetSignalServerPort();

    const bool use_cached_id = settings_.LoadCachedSelfHostedIdentity();
    if (!use_cached_id) LOG_INFO("No cached self-hosted ID; server will assign one");
  } else {
    signal_server_ip = config_center_->GetDefaultServerHost();
    signal_server_port = config_center_->GetDefaultSignalServerPort();
    settings_.ActivateCachedPublicIdentity();
  }

  const bool self_hosted = config_center_->IsSelfHosted();
  const std::string pending_identity =
      settings_.PendingPasswordChangeIdentity(
          self_hosted, signal_server_ip, signal_server_port);
  bool try_pending_identity = false;
  {
    std::lock_guard<std::mutex> lock(password_change_mutex_);
    if (pending_identity.empty()) {
      credential_recovery_in_progress_ = false;
      credential_recovery_attempt_pending_ = false;
      credential_recovery_action_ = CredentialRecoveryAction::Idle;
    } else if (!credential_recovery_in_progress_) {
      credential_recovery_in_progress_ = true;
      credential_recovery_attempt_pending_ = true;
      LOG_INFO("Recovering an interrupted password change");
    }
    try_pending_identity = credential_recovery_in_progress_ &&
                           credential_recovery_attempt_pending_ &&
                           !pending_identity.empty();
  }

  const char *active_identity =
      self_hosted ? self_hosted_id_ : client_id_with_password_;
#if defined(__linux__) && !defined(__OHOS__)
  // Publish the committed identity; an unconfirmed recovery credential must
  // not be advertised as the current connection password.
  HeadlessConsole::Instance().SetIdentity(active_identity);
#endif
  const auto login_identity = try_pending_identity ? pending_identity.c_str() : active_identity;
  std::strncpy(connection_login_identity_, login_identity,
               sizeof(connection_login_identity_) - 1);
  params_.user_id = connection_login_identity_;

  // self hosted server config
  strncpy(signal_server_ip_self_, config_center_->GetSignalServerHost().c_str(),
          sizeof(signal_server_ip_self_) - 1);
  signal_server_ip_self_[sizeof(signal_server_ip_self_) - 1] = '\0';
  int signal_port = config_center_->GetSignalServerPort();
  if (signal_port > 0) {
    strncpy(signal_server_port_self_, std::to_string(signal_port).c_str(),
            sizeof(signal_server_port_self_) - 1);
    signal_server_port_self_[sizeof(signal_server_port_self_) - 1] = '\0';
  } else {
    signal_server_port_self_[0] = '\0';
  }
  // peer config
  strncpy((char *)params_.signal_server_ip, signal_server_ip.c_str(),
          sizeof(params_.signal_server_ip) - 1);
  params_.signal_server_ip[sizeof(params_.signal_server_ip) - 1] = '\0';
  params_.signal_server_port = signal_server_port;
  signal_server_ca_cert_path_ =
      self_hosted ? config_center_->GetSignalServerCaCertPath() : "";
  params_.signal_server_ca_cert_path =
      signal_server_ca_cert_path_.empty() ? nullptr
                                          : signal_server_ca_cert_path_.c_str();
  // MiniRTC selects the available hardware backend and falls back to software.
  params_.hardware_acceleration = true;
#if defined(_WIN32) || (defined(__linux__) && !defined(__OHOS__)) || defined(__APPLE__)
  // Windows and Linux retain pooled CPU NV12 frames or CUDA device frames;
  // macOS retains VideoToolbox CVPixelBuffers for direct Metal sampling.
  // Only 4:2:0 has a packed NV12 fallback.
  params_.native_video_output = true;
#else
  params_.native_video_output = false;
#endif
  preferred_video_codec_ = config_center_->GetVideoEncodeFormat();
  params_.turn_mode = static_cast<MiniRtcTurnMode>(config_center_->GetTurnMode());
  params_.direct_start_bitrate_bps = config_center_->GetDirectStartBitrateBps();
  params_.relay_start_bitrate_bps = config_center_->GetRelayStartBitrateBps();
  params_.disable_receiver_padding_probing =
      config_center_->IsReceiverPaddingProbingDisabled();
  params_.enable_srtp = config_center_->IsEnableSrtp();
  params_.desktop_encoding_mode = config_center_->GetDesktopEncodingMode();
  params_.video_content_type = MiniRtcVideoContentType::ScreenContent;
  params_.video_chroma_format = HostTrueColorReady()
      ? MiniRtcVideoChromaFormat::Yuv444 : MiniRtcVideoChromaFormat::Yuv420;
  // Bootstrap outgoing media with fixed defaults. Live overrides come only
  // from the authorized controller and apply to its connection on this host.
  params_.video_quality = MiniRtcVideoQuality::MiniRtcVideoQualityHigh;
  params_.video_frame_rate = 60;
  params_.video_degradation_preference = MiniRtcVideoDegradationPreference::MaintainResolution;
  params_.on_receive_video_buffer = nullptr;
  params_.on_receive_audio_buffer = PeerEventHandler::OnReceiveAudioBuffer;
  params_.on_receive_data_buffer = PeerEventHandler::OnReceiveDataBuffer;

  params_.on_receive_video_frame = PeerEventHandler::OnReceiveVideoBuffer;

  params_.on_signal_status = PeerEventHandler::OnSignalStatus;
  params_.on_signal_message = PeerEventHandler::OnSignalMessage;
  params_.on_signal_exchange = PeerEventHandler::OnSignalExchange;
  params_.on_connection_status = PeerEventHandler::OnConnectionStatus;
  params_.on_net_status_report = PeerEventHandler::OnNetStatusReport;

  params_.user_data = peer_events_.get();

  // The previous peer may have left a terminal status behind. Reset it before
  // Init() starts emitting callbacks for the newly selected server.
  signal_connected_ = false;
  device_presence_cache_.SetSignalConnected(false);
  need_to_send_recent_connections_ = true;
  signal_status_ = MiniRtcSignalStatus::MiniRtcSignalConnecting;

  // Complete slow headless display setup before connecting to signaling.
  if (unattended_host_ && devices_.EnsureCaptureReady() != 0) return -1;
  {
    std::unique_lock lock(remote_sessions_mutex_);
    peer_ = MiniRtcCreatePeerWithVideoCodec(&params_, dll_log_path_.c_str(), preferred_video_codec_);
  }
  if (peer_) {
    MiniRtcRequirePeerAdmission(peer_,
        !managed_host_frontend_ && !unattended_host_ &&
        config_center_->ConfirmIncomingConnections());
    LOG_INFO("Create peer instance successful");
    LOG_DEBUG("Local client id: [{}]", client_id_);
#ifdef _WIN32
    if (managed_host_frontend_) {
      if (!local_host_) local_host_ = std::make_shared<LocalHostChannel>(false);
      std::weak_ptr<LocalHostChannel> channel = local_host_;
      BindLocalPeer(peer_, [this, channel](nlohmann::json message) {
        if (message.contains("id")) {
          std::lock_guard lock(local_host_state_mutex_);
          const auto found = mirrored_controllers_.find(message.at("id").get<std::string>());
          if (found == mirrored_controllers_.end()) return false;
          message["epoch"] = found->second;
        }
        const auto connection = channel.lock();
        return connection && connection->Send(message);
      });
      local_host_->Send({{"op", "hello"},
          {"privacy_on_connect", config_center_->IsEnablePrivacyScreen()},
          {"privacy_requested", privacy_.Requested() || config_center_->IsEnablePrivacyScreen()}});
      // Outgoing viewer/direct sessions still register their native streams
      // from the user's local display metadata; this does not start capture.
      devices_.EnsureCaptureReady();
      LOG_INFO("GUI attached to persistent host; no second signaling login");
      return 0;
    }
#endif

    // An incoming connection snapshots the stream names as soon as signaling
    // starts. Register them before Init can deliver the first join.
    devices_.EnsureCaptureReady();
    RegisterStreams(peer_, std::max<size_t>(1, devices_.HostVideoStreamCount()));
    MiniRtcAddDataStream(peer_, web_clipboard::kStream, true);
    signal_proxy_mode_ = network::ApplySignalingProxy(peer_, config_center_->GetNetworkProxy(),
                                                     signal_server_ip, signal_server_port);
    const int ret = MiniRtcInit(peer_);
    if (ret == 0) LOG_INFO("Peer initialization finished");
    return ret;
  }
  LOG_ERROR("Create peer instance failed");
  return -1;
}

void GuiRuntime::HandleRejectedCredentials() {
  std::vector<std::shared_ptr<RemoteSession>> rejected;
  {
    std::shared_lock lock(remote_sessions_mutex_);
    for (const auto& [_, props] : remote_sessions_) {
      if (!props) continue;
      if (props->connection_status_.load(std::memory_order_acquire) ==
          MiniRtcConnectionStatus::MiniRtcConnectionConnected) {
        props->credential_rejected_.store(false, std::memory_order_release);
        props->password_prompt_reset_pending_.store(false, std::memory_order_release);
        std::lock_guard lock(props->remote_version_mutex_);
        props->trust_reject_reason_.clear();
        continue;
      }
      if (props->credential_rejected_.exchange(false, std::memory_order_acq_rel))
        rejected.push_back(props);
    }
  }
  for (const auto& props : rejected) {
    const auto& record_id = props->credential_record_id_;
    if (!record_id.empty()) {
      for (auto& [key, recent] : recent_connections_)
        if (key == record_id) {
          recent.password.clear();
          recent.remember_password = false;
        }
      const int result = thumbnail_ ? thumbnail_->ForgetPassword(record_id) : 0;
      if (result != 0) {
        LOG_WARN("Could not clear rejected saved password for {}", record_id);
      } else {
        reload_recent_connections_ = true;
      }
    }
    std::fill_n(props->remote_password_, sizeof(props->remote_password_), '\0');
    props->remember_password_ = false;
    props->password_prompt_reset_pending_.store(true,
                                                std::memory_order_release);
    if (props->lan_endpoint_port_ != 0) lan_password_rejected_ = true;
  }
}

void GuiRuntime::HandleRecentConnections() {
  if (thumbnail_ && session_cleanup_tasks_.empty()) {
    std::vector<std::shared_ptr<RemoteSession>> sessions;
    {
      std::shared_lock lock(remote_sessions_mutex_);
      for (const auto& [_, props] : remote_sessions_)
        if (props && !props->closing_ && props->was_connected_ &&
            props->recent_connection_dirty_.exchange(false))
          sessions.push_back(props);
    }
    for (const auto& props : sessions) {
      std::string host_name;
      HostPlatform platform;
      std::string wake_mac_address;
      {
        std::lock_guard lock(props->remote_version_mutex_);
        host_name = props->remote_host_name_;
        platform = props->recent_platform_;
        wake_mac_address = props->recent_wake_mac_address_;
      }
      std::shared_ptr<const std::string> wallpaper;
      if (config_center_->GetRemotePreviewMode() == RemotePreviewMode::Wallpaper) {
        std::lock_guard lock(props->video_frame_mutex_);
        wallpaper = props->wallpaper_preview_;
      }
      // Record a successful connection before a preview or host info arrives.
      // The close path still updates its final thumbnail. Remember password
      // controls only credential storage, not whether this device is listed.
      const auto direct = props->lan_session_;
      const Thumbnail::LanTarget target =
          direct ? Thumbnail::LanTarget{direct->target.address,
                                        direct->target.device_id,
                                        direct->target.port,
                                        direct->channel->certificate_sha256}
                 : Thumbnail::LanTarget{};
      const auto record_id =
          direct ? Thumbnail::LanRecordId(target.device_id) : props->remote_id_;
      if (thumbnail_->SaveToThumbnail(
              nullptr, 0, 0, record_id, host_name,
              props->remember_password_ ? props->remote_password_ : "",
              platform, direct ? &target : nullptr, wake_mac_address, wallpaper.get()) == 0)
        reload_recent_connections_ = true;
      else
        LOG_ERROR("Failed to save recent connection");
    }
  }
  if (session_cleanup_tasks_.empty() && reload_recent_connections_ && thumbnail_) {
    uint32_t now_time = SDL_GetTicks();
    if (now_time - recent_connection_image_save_time_ >= 50) {
      // Record the attempt before loading so failures remain throttled for the next retry.
      recent_connection_image_save_time_ = now_time;
      // Rewriting a preview also rewrites its metadata timestamp. Restore the
      // previous order when the record set is unchanged, otherwise a thumbnail
      // refresh alone makes cards jump in the recent strip.
      std::vector<std::string> previous_order;
      previous_order.reserve(recent_connections_.size());
      for (const auto& [key, _] : recent_connections_)
        previous_order.push_back(key);
      int ret = thumbnail_->LoadThumbnail(recent_connections_);
      if (!ret && previous_order.size() == recent_connections_.size()) {
        bool same_records = true;
        for (const auto& [key, _] : recent_connections_) {
          if (std::find(previous_order.begin(), previous_order.end(), key) ==
              previous_order.end()) {
            same_records = false;
            break;
          }
        }
        if (same_records) {
          const auto order_of = [&previous_order](const auto& key) {
            return std::find(previous_order.begin(), previous_order.end(), key) -
                   previous_order.begin();
          };
          std::stable_sort(
              recent_connections_.begin(), recent_connections_.end(),
              [&order_of](const auto& left, const auto& right) {
                return order_of(left.first) < order_of(right.first);
              });
        }
      }
      if (!ret) {
        LOG_INFO("Load recent connection thumbnails");
        reload_recent_connections_ = false;
      }

      recent_connection_ids_.clear();
      for (const auto &conn : recent_connections_) {
        if (conn.second.lan.device_id.empty())
          recent_connection_ids_.push_back(conn.first);
      }
      UpdateLanPresenceTargets();
      need_to_send_recent_connections_ = true;
    }
  }
}



} // namespace crossdesk
