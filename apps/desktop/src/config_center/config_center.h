/*
 * @Author: DI JUNKUN
 * @Date: 2024-05-29
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _CONFIG_CENTER_H_
#define _CONFIG_CENTER_H_

#include <display_resolution.h>
#include <minirtc.h>
#include <nlohmann/json_fwd.hpp>

#include "common/remote_preview_mode.h"

#include <atomic>
#include <cstdint>
#include <cstddef>
#include <filesystem>
#include <initializer_list>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <utility>
#include <string>
#include <string_view>
#include <vector>


namespace crossdesk {

namespace gallery { struct StreamSettings; }

class ConfigCenter {
 public:
  enum class LANGUAGE {
    CHINESE = 0, ENGLISH = 1, RUSSIAN = 2, TRADITIONAL_CHINESE = 3,
    JAPANESE = 4, KOREAN = 5, GERMAN = 6, FRENCH = 7, SPANISH = 8,
    BRAZILIAN_PORTUGUESE = 9, SYSTEM = 10
  };
  enum class CONNECTION_MODE { DEVICE_ID = 0, DIRECT_IP = 1 };
  enum class UPDATE_CHANNEL { STABLE = 0, BETA = 1 };
  using VIDEO_ENCODE_FORMAT = MiniRtcVideoCodec;
#if defined(__APPLE__) || defined(_WIN32)
  // Single source of truth for the platform's default codec, used by the member
  // initializer, by Load()'s missing-key fallback, and by its invalid-value
  // fallback. Apple and Windows hosts default to hardware HEVC; the SDP
  // negotiation still falls back to H.264 with peers that do not offer H.265.
  static constexpr VIDEO_ENCODE_FORMAT kDefaultVideoEncodeFormat =
      VIDEO_ENCODE_FORMAT::H265;
#else
  static constexpr VIDEO_ENCODE_FORMAT kDefaultVideoEncodeFormat =
      VIDEO_ENCODE_FORMAT::H264;
#endif
  enum class TURN_MODE {
    DISABLED = 0,
    AUTO_UDP_TCP = 1,
    FORCE_UDP = 2,
    FORCE_TCP = 3
  };

  struct DesktopPreferences {
    bool prefer_fast_lan_route = true;
    bool discover_paired_shortcuts = true;
    bool show_network_overlay = false;
    bool silent_autostart = true;
    bool gap_compensation = true;
    TURN_MODE turn_mode = TURN_MODE::AUTO_UDP_TCP;
    int default_bitrate_mbps = 0;
    int default_cursor_mode = 0;
  };

 public:
  explicit ConfigCenter(const std::string& config_path = "config.ini");
  ~ConfigCenter();

  // A missing profile permits first-run defaults. A present, unreadable one does not.
  bool ProfileReady() const {
    std::lock_guard lock(preferences_mutex_);
    return writable_;
  }

  struct StreamWindowSize {
    int width;
    int height;
    bool operator==(const StreamWindowSize& other) const {
      return width == other.width && height == other.height;
    }
  };

  struct BitrateTierConfig {
    std::string name;
    int mbps = 0;  // 0 = Auto, 1..100 = explicit Mbps ceiling
    bool operator==(const BitrateTierConfig& other) const {
      return name == other.name && mbps == other.mbps;
    }
  };

  struct NetworkOverlayConfig {
    // Older profiles store only ratios. Edited axes use exact logical pixels.
    float x_ratio = 1.0f;
    float y_ratio = 1.0f;
    std::optional<float> x_logical;
    std::optional<float> y_logical;
    int width = 136;            // logical px (88..460)
    int height = 186;           // logical px (36..460)
    int font_size = 11;         // logical px (8..24)
    int opacity_percent = 78;   // 20..100
    int layout_mode = 0;        // 0 = vertical multi-line, 1 = compact horizontal
    bool show_clock = true;
    bool show_transport = true;
    bool show_fps = true;
    bool show_bitrate = true;
    bool show_rtt = true;
    bool show_frame_latency = true;
    bool show_loss = true;
    bool show_resolution_tier = true;
    bool show_codec = false;
    bool show_endpoints = false;
    // Position/size edit state. Locked by default: legacy profiles without the
    // key stay display-only and never start swallowing video gestures.
    bool editable = false;
    bool operator==(const NetworkOverlayConfig& other) const {
      return x_ratio == other.x_ratio && y_ratio == other.y_ratio &&
             x_logical == other.x_logical && y_logical == other.y_logical &&
             width == other.width && height == other.height &&
             font_size == other.font_size &&
             opacity_percent == other.opacity_percent &&
             layout_mode == other.layout_mode &&
             show_clock == other.show_clock &&
             show_transport == other.show_transport &&
             show_fps == other.show_fps &&
             show_bitrate == other.show_bitrate &&
             show_rtt == other.show_rtt &&
             show_frame_latency == other.show_frame_latency &&
             show_loss == other.show_loss &&
             show_resolution_tier == other.show_resolution_tier &&
             show_codec == other.show_codec &&
             show_endpoints == other.show_endpoints &&
             editable == other.editable;
    }
  };

  // A named, persisted snapshot of NetworkOverlayConfig. The effective
  // overlay config above stays separate: editing the live overlay never
  // silently rewrites a preset, and applying a preset is an explicit action.
  struct NetworkOverlayPreset {
    std::string name;
    NetworkOverlayConfig config;
    bool operator==(const NetworkOverlayPreset& other) const {
      return name == other.name && config == other.config;
    }
  };
  static constexpr std::size_t kMaxNetworkOverlayPresets = 8;
  static constexpr std::size_t kMaxNetworkOverlayPresetNameBytes = 64;
  static constexpr const char* kDefaultNetworkOverlayPresetName = "默认布局";
  // Trims surrounding ASCII whitespace and rejects empty, over-long or
  // control-character names. Returns an empty string when the input is not a
  // usable preset name.
  static std::string NormalizeNetworkOverlayPresetName(const std::string& name);

  // write config
  int SetLanguage(LANGUAGE language);
  int SetAutomaticUpdateChecks(bool enabled);
  int SetUpdateChannel(UPDATE_CHANNEL channel);
  void RecordUpdateCheckMinute(long minute);
  int SetConnectionMode(CONNECTION_MODE mode);
  int SetIpDirectEnabled(bool enabled);
  int SetDesktopRealtimeRateControl(bool enabled);
  int SetDesktopPreferences(const DesktopPreferences& preferences);
  int SetShowNetworkOverlay(bool visible);
  struct FrontendPreferences {
    std::string theme_mode = "light";
    std::string accent_color = "glacierBlue";
    bool open_at_login = false;
    bool capture_prevent_sleep = true;
    bool drag_drop_prompt = true;
    bool clipboard_assist_detect = false;
    bool operator==(const FrontendPreferences& other) const {
      return theme_mode == other.theme_mode && accent_color == other.accent_color &&
             open_at_login == other.open_at_login &&
             capture_prevent_sleep == other.capture_prevent_sleep &&
             drag_drop_prompt == other.drag_drop_prompt &&
             clipboard_assist_detect == other.clipboard_assist_detect;
    }
  };
  FrontendPreferences GetFrontendPreferences() const;
  int SetFrontendPreferences(const FrontendPreferences& preferences);
  struct NetworkProxy {
    enum class Mode { direct, system, http, socks5 };
    Mode mode = Mode::direct;
    std::string host;
    int port = 0;
    // An unattended Windows host gets only the route choice. Never publish
    // a user's HTTP/SOCKS endpoint or PAC to the machine account.
    bool service_system_routes = false;
    bool BypassTunnels() const { return mode == Mode::direct && !service_system_routes; }
    bool IsValid() const;
    bool operator==(const NetworkProxy& other) const {
      return mode == other.mode && host == other.host && port == other.port &&
             service_system_routes == other.service_system_routes;
    }
  };
  NetworkProxy GetNetworkProxy() const;
  int SetNetworkProxy(const NetworkProxy& proxy);
  int SetVideoGapCompensation(bool enabled);
  int SetVideoEncodeFormat(VIDEO_ENCODE_FORMAT video_encode_format);
  int SetVideoFrameRatePreference(int frame_rate);
  int SetVideoTrueColor444(bool enabled);
  int SetTurnMode(TURN_MODE turn_mode);
  int SetForceRelay(bool force_relay);
  int SetServerHost(const std::string& signal_server_host);
  int SetServerPort(int signal_server_port);
  // Flutter onboarding only; all three settings commit or none do.
  int BindInitialServerEndpoint(const std::string& host, int port);
  int SetServerEndpoint(const std::string& address, int port);
  int SetSignalServerCaCertPath(const std::string& path);
  int ClearSignalServerCaCertPath();
  std::filesystem::path ManagedTrustedCertsDir() const;
  bool IsManagedSignalServerCaCert() const;
  int SetSelfHosted(bool enable_self_hosted);
#if defined(__APPLE__) || (defined(__linux__) && !defined(__OHOS__))
  bool MigrateAutostart();
  static bool MigrateAutostartWhileRunning(const std::string& config_path);
#endif
  int SetAutostart(bool enabled);
  int SetDaemon(bool enable_daemon);
  int SetPrivacyScreen(bool enable_privacy_screen);
  int SetPrivacyLocalUnlock(bool allowed);
  int SetPrivacyBlackScreen(bool enabled);
  // style is a PrivacyCoverStyle value passed as int. Unknown values are
  // rejected; kBlack keeps the legacy privacy_black_screen key in sync.
  int SetPrivacyCoverStyle(int style);
  int SetPrivacyCoverColorRgb(std::uint32_t color_rgb);
  int SetPrivacyCoverImagePath(const std::string& path);
  int SetTrustedDevicesOnly(bool enabled);
  int SetRemoteAssistAllowed(bool enabled);
  int SetConfirmIncomingConnections(bool enabled);
  int SetHostFileTransferAllowed(bool allowed);
  int SetShareLanWakeMac(bool enabled);
  int SetHeadlessVirtualDisplay(bool enabled);
  int SetAccountAutoTrustEnabled(bool enabled);
  int SetAllowSameAccountControl(bool allowed);
  int SetRemotePreviewSettings(bool enabled, const std::string& source);
  int SetPauseVideoWhenMinimized(bool enabled);
  int SetInputSensitivity(const std::string& device, int mouse_percent, int wheel_percent);
  // mode: 0 = send shortcuts to the remote session (swallow locally),
  // 1 = prefer local shortcuts (keys still reach the peer as copies).
  // Anything outside [0, 1] is rejected; unknown devices default to 0.
  int SetKeyboardShortcutMode(const std::string& device, int mode);
  // Zero leaves the congestion controller uncapped. An explicit per-device
  // ceiling is a whole number of Mbps in [1, 500]; other devices inherit
  // the desktop preference.
  int SetVideoBitrateCapBps(const std::string& device, int bps);
  // Per-device custom bitrate mode (1..500 Mbps) and saved custom Mbps value.
  int SetCustomBitrateEnabled(const std::string& device, bool enabled);
  int SetCustomBitrateMbps(const std::string& device, int mbps);
  int SetVideoQualityPreset(const std::string& device, int preset);
  // Adaptive resolution toggle: false (default) locks anchored resolution.
  int SetAdaptiveResolutionEnabled(const std::string& device, bool enabled);
  // Cursor mode: 0 = smart, 1 = controller, 2 = host. A device's explicit
  // selection takes precedence over the desktop default, including smart.
  int SetDeviceCursorMode(const std::string& device, int mode);
  // Remembered per-device remote-control UI options.
  int SetSelectedDisplay(const std::string& device, int display_index);
  int SetDeviceVideoFrameRatePreference(const std::string& device, int fps);
  int SetWindowScaleActual(const std::string& device, bool actual);
  int SetWatchModeEnabled(const std::string& device, bool enabled);
  int SetStreamFullscreenEnabled(const std::string& device, bool enabled);
  int SetRemoteAudioEnabled(const std::string& device, bool enabled);
  int SetAudioVolumePercent(const std::string& device, int percent);
  int SetHostMuteEnabled(const std::string& device, bool enabled);
  int SetDevicePrivacyMode(const std::string& device, bool enabled);
  int SetInvertScrollEnabled(const std::string& device, bool enabled);
  int SetTrackpadPinchZoomEnabled(const std::string& device, bool enabled);
  int SetFloatingBallDockedRight(const std::string& device, bool docked_right);
  int SetFloatingBallPosY(const std::string& device, int pos_y);
  int SetBitrateTiers(const std::vector<BitrateTierConfig>& tiers);
  int SetSessionBitrate(const std::string& device, int bps, bool custom);
  // Move between final positions in the tier list. Auto stays at index zero.
  int MoveBitrateTier(int from, int to);
  int SetNetworkOverlayConfig(const NetworkOverlayConfig& config);
  // Replaces the whole preset set and the active selection as one persisted
  // transaction. A non-empty active_name must name one of the presets; its
  // layout also becomes the effective overlay config. An empty preset list is
  // repaired into one default preset captured from the effective layout.
  int SetNetworkOverlayPresetState(
      const std::vector<NetworkOverlayPreset>& presets,
      const std::string& active_name);
  int SetStreamWindowSize(const std::string& device, StreamWindowSize size);
  int SetPortableServicePromptSuppressed(bool suppressed);
  int SetMacPermissionPromptDismissed(bool dismissed);
  int SetFileTransferSavePath(const std::string& path);
  // Host-side consent: the exact destination TCP ports an incoming controller
  // device may ask this host to connect to on 127.0.0.1. Persisted per
  // device key; unknown devices default to the empty set (deny all). Only
  // ports 1-65535 are stored; zero and duplicates never reach the file.
  int SetPortForwardAllowlist(const std::string& device,
                              const std::set<std::uint16_t>& ports);
  // Controller-side rules for one outgoing device: pairs of
  // loopback local listen port -> remote loopback destination port.
  int SetPortForwardRules(const std::string& device,
                          const std::map<std::uint16_t, std::uint16_t>& rules);
  int SetDeviceConnectionMode(const std::string& device, const std::string& mode);
  int SetDevicePreferredLanAddress(const std::string& device, const std::string& address);
  int SetDevicePreferredLanPort(const std::string& device, int port);

  // read config

  LANGUAGE GetLanguage() const;
  CONNECTION_MODE GetConnectionMode() const;
  bool IsIpDirectEnabled() const;
  DesktopPreferences GetDesktopPreferences() const;
  bool PreferFastLanRoute() const { return prefer_fast_lan_route_; }
  bool DiscoverPairedShortcuts() const { return discover_paired_shortcuts_.load(); }
  bool ShowNetworkOverlay() const { return show_network_overlay_; }
  bool SilentAutostart() const { return silent_autostart_; }
  bool AutomaticUpdateChecks() const { return automatic_update_checks_; }
  // No explicit preference: let the installed release choose its default.
  std::optional<UPDATE_CHANNEL> GetUpdateChannel() const;
  long LastUpdateCheckMinute() const { return last_update_check_minute_; }
  VIDEO_ENCODE_FORMAT GetVideoEncodeFormat() const;
  bool IsDesktopRealtimeRateControlEnabled() const { return desktop_realtime_rate_control_.load(); }
  bool VideoGapCompensationEnabled() const { return video_gap_compensation_; }
  MiniRtcDesktopEncodingMode GetDesktopEncodingMode() const {
    return IsDesktopRealtimeRateControlEnabled() ? MiniRtcDesktopEncodingMode::LowLoad
                                                : MiniRtcDesktopEncodingMode::EncoderDefault;
  }
  TURN_MODE GetTurnMode() const;
  int GetDirectStartBitrateBps() const;
  // The controller-side preferred capture frame-rate tier (30/60/90/120/144),
  // applied at session start as min(preference, peer capability, display rate).
  // It is the user's remembered choice, never rewritten by a clamp — only by
  // the user picking a tier. Default 60. Distinct from the legacy per-connection
  // video_frame_rate key the migration deletes.
  int GetVideoFrameRatePreference() const { return video_frame_rate_preference_.load(); }
  // Host-wide capture preference, also offered to new peers during negotiation.
  bool IsVideoTrueColor444() const { return video_true_color_444_.load() != 0; }
  int GetRelayStartBitrateBps() const;
  bool IsReceiverPaddingProbingDisabled() const;
  bool IsForceRelay() const;
  bool IsEnableSrtp() const;
  struct SignalEndpoint {
    std::string host;
    int port;
    std::string ca_cert_path;
  };
  SignalEndpoint GetActiveSignalEndpoint() const;
  std::string GetSignalServerHost() const;
  int GetSignalServerPort() const;
  std::string GetSignalServerCaCertPath() const;
  std::string GetDefaultServerHost() const;
  int GetDefaultSignalServerPort() const;
  bool IsSelfHosted() const;
  bool IsEnableAutostart() const;
  bool IsEnableDaemon() const;
  bool IsEnablePrivacyScreen() const;
  bool IsPrivacyLocalUnlockAllowed() const;
  bool IsPrivacyBlackScreen() const { return privacy_black_screen_.load(); }
  int GetPrivacyCoverStyle() const { return privacy_cover_style_.load(); }
  std::uint32_t GetPrivacyCoverColorRgb() const { return privacy_cover_color_rgb_.load(); }
  std::string GetPrivacyCoverImagePath() const;
  bool IsTrustedDevicesOnly() const;
  bool IsRemoteAssistAllowed() const { return remote_assist_allowed_.load(); }
  bool ConfirmIncomingConnections() const { return confirm_incoming_connections_.load(); }
  bool HostFileTransferAllowed() const { return host_file_transfer_allowed_.load(); }
  bool ShareLanWakeMac() const { return share_lan_wake_mac_.load(); }
  bool HeadlessVirtualDisplay() const { return headless_virtual_display_.load(); }
  bool IsAccountAutoTrustEnabled() const;
  bool AllowSameAccountControl() const { return allow_same_account_control_.load(); }
  bool IsSaveRemotePreviews() const;
  bool UseWallpaperPreview() const { return !remote_preview_screenshot_.load(); }
  RemotePreviewMode GetRemotePreviewMode() const {
    if (!IsSaveRemotePreviews()) return RemotePreviewMode::Disabled;
    return UseWallpaperPreview() ? RemotePreviewMode::Wallpaper
                                 : RemotePreviewMode::Screenshot;
  }
  const char* GetRemotePreviewSource() const {
    return UseWallpaperPreview() ? "wallpaper" : "screenshot";
  }
  bool IsPauseVideoWhenMinimized() const;
  int GetMouseSensitivityPercent() const { return mouse_sensitivity_percent_.load(); }
  int GetWheelSensitivityPercent(const std::string& device) const;
  int GetKeyboardShortcutMode(const std::string& device) const;
  // Ctrl <-> Command swap for Windows<->macOS streams. Off preserves the
  // existing physical-key mapping; stored per controlled device.
  bool IsCtrlCommandSwapEnabled(const std::string& device) const;
  int SetCtrlCommandSwapEnabled(const std::string& device, bool enabled);
  nlohmann::json GetForegroundShortcuts() const;
  int SetForegroundShortcuts(const nlohmann::json& shortcuts);
  int GetVideoBitrateCapBps(const std::string& device) const;
  bool IsCustomBitrateEnabled(const std::string& device) const;
  int GetCustomBitrateMbps(const std::string& device) const;
  int GetVideoQualityPreset(const std::string& device) const;
  bool IsAdaptiveResolutionEnabled(const std::string& device) const;
  int GetDeviceCursorMode(const std::string& device) const;
  int GetSelectedDisplay(const std::string& device) const;
  int GetDeviceVideoFrameRatePreference(const std::string& device) const;
  bool IsWindowScaleActual(const std::string& device) const;
  bool IsWatchModeEnabled(const std::string& device) const;
  bool IsStreamFullscreenEnabled(const std::string& device) const;
  bool IsRemoteAudioEnabled(const std::string& device) const;
  int GetAudioVolumePercent(const std::string& device) const;
  bool IsHostMuteEnabled(const std::string& device) const;
  std::optional<bool> GetDevicePrivacyMode(const std::string& device) const;
  bool IsInvertScrollEnabled(const std::string& device) const;
  bool IsTrackpadPinchZoomEnabled(const std::string& device) const;
  bool IsFloatingBallDockedRight(const std::string& device) const;
  std::optional<int> GetFloatingBallPosY(const std::string& device) const;
  std::vector<BitrateTierConfig> GetBitrateTiers() const;
  NetworkOverlayConfig GetNetworkOverlayConfig() const;
  // Always at least one preset: Load() migrates the effective layout into a
  // default preset and SetNetworkOverlayPresetState repairs an empty list.
  std::vector<NetworkOverlayPreset> GetNetworkOverlayPresets() const;
  // Empty when the effective layout is a custom, non-preset layout.
  std::string GetActiveNetworkOverlayPreset() const;
  std::optional<StreamWindowSize> GetStreamWindowSize(const std::string& device) const;
  static bool MatchesDisplayPreferenceKey(std::string_view native, std::string_view saved);
  std::vector<DisplayResolutionPreference> GetRemoteDisplayPreferences(
      const std::string& device) const;
  bool RememberRemoteDisplayPreference(
      const std::string& device, const DisplayResolutionPreference& preference);
  bool ForgetRemoteDisplayPreference(const std::string& device, const std::string& key);
  gallery::StreamSettings GetDeskHubStreamSettings() const;
  int SetDeskHubStreamSettings(const gallery::StreamSettings& settings);
  std::string GetDeskHubWorkspace() const;
  int SetDeskHubWorkspace(const std::string& workspace);
  std::string GetWindowLayout() const;
  int SetWindowLayout(const std::string& layout);
  std::string GetRecentConnectionAlias(const std::string& device) const;
  int SetRecentConnectionAlias(const std::string& device, const std::string& alias);
  bool IsPortableServicePromptSuppressed() const;
  bool IsMacPermissionPromptDismissed() const;
  std::string GetFileTransferSavePath() const;
  std::set<std::uint16_t> GetPortForwardAllowlist(const std::string& device) const;
  std::map<std::uint16_t, std::uint16_t> GetPortForwardRules(
      const std::string& device) const;
  std::string GetDeviceConnectionMode(const std::string& device) const;
  std::string GetDevicePreferredLanAddress(const std::string& device) const;
  int GetDevicePreferredLanPort(const std::string& device) const;

  int Load();
  int Save();

  // Versioned UTF-8 preferences shared by file export/import and sessions.
  // Import validates the entire payload and publishes only after it is saved.
  static constexpr std::size_t kMaxPortablePreferencesBytes = 256 * 1024;
  bool ExportPortablePreferences(std::string& payload, std::string& error);
  bool ImportPortablePreferences(std::string_view payload, std::string& error);
  bool ExportPortablePreferencesFile(const std::filesystem::path& path,
                                     std::string& error);
  bool ImportPortablePreferencesFile(const std::filesystem::path& path,
                                     std::string& error);
  // Only connection/admission preferences cross into the SYSTEM host profile.
  std::string ExportSharedHostConfig() const;
  int ApplySharedHostConfig(const std::string& contents);

 private:
  int CommitIni(bool warn_only = false);
  using SettingValue = std::pair<const char*, std::string>;
  int StoreValues(std::initializer_list<SettingValue> values);
  int CommitBitrateTiers(std::vector<BitrateTierConfig> normalized);
  int StoreValuesLocked(const SettingValue* values, std::size_t size);
  bool TransferPortablePreferences(std::string_view payload,
                                   std::string* output, std::string& error);
  mutable std::recursive_mutex preferences_mutex_;
  bool writable_ = true;
  std::string config_path_;
  struct IniStorage;
  std::unique_ptr<IniStorage> ini_;
  const char* section_ = "Settings";

  LANGUAGE language_ = LANGUAGE::SYSTEM;
  CONNECTION_MODE connection_mode_ = CONNECTION_MODE::DEVICE_ID;
  bool enable_ip_direct_ = true;
  bool prefer_fast_lan_route_ = true;
  std::atomic<bool> discover_paired_shortcuts_{true};
  bool show_network_overlay_ = false;
  bool silent_autostart_ = true;
  bool automatic_update_checks_ = true;
  FrontendPreferences frontend_preferences_;
  NetworkProxy network_proxy_;
  std::optional<UPDATE_CHANNEL> update_channel_;
  long last_update_check_minute_ = 0;
  int default_bitrate_mbps_ = 0;
  int default_cursor_mode_ = 0;
  std::atomic<bool> desktop_realtime_rate_control_{true};
  bool video_gap_compensation_ = false;
  // This member initializer is what a fresh profile actually gets: Load()
  // returns early (before the key is read) when no config file exists yet, so
  // the in-memory default must already be the platform default.
  VIDEO_ENCODE_FORMAT video_encode_format_ = kDefaultVideoEncodeFormat;
  TURN_MODE turn_mode_ = TURN_MODE::AUTO_UDP_TCP;
  // 8 Mbps matches the library default since D2 — measured safe on a
  // constrained 4 Mbps WAN with probing enabled (wan/D2_BITRATE_AB.md) and
  // strictly better for the opening seconds of fast-LAN sessions. Persisted
  // user values are never rewritten upward by this change.
  static constexpr int kDefaultDirectStartBitrateBps = 8'000'000;
  static constexpr int kDefaultRelayStartBitrateBps = 1'500'000;
  int direct_start_bitrate_bps_ = kDefaultDirectStartBitrateBps;
  int relay_start_bitrate_bps_ = kDefaultRelayStartBitrateBps;
  static constexpr bool kDefaultDisableReceiverPaddingProbing = true;
  bool disable_receiver_padding_probing_ = kDefaultDisableReceiverPaddingProbing;
  std::string signal_server_host_ = "";
  // This fork operates no signalling infrastructure: the factory default is an
  // empty host, and the client stays offline until the user points it at a
  // self-hosted server (or uses direct LAN connections). The upstream public
  // service is never contacted.
  std::string signal_server_host_default_ = "";
  int signal_server_port_ = 0;
  std::string signal_server_ca_cert_ = "";
  int server_port_default_ = 9099;
  bool enable_self_hosted_ = false;
  bool enable_autostart_ = false;
  bool enable_daemon_ = false;
  std::atomic<bool> enable_privacy_screen_{true};
  std::atomic<bool> privacy_local_unlock_allowed_{true};
  std::atomic<bool> privacy_black_screen_{false};
  std::atomic<int> privacy_cover_style_{0};  // PrivacyCoverStyle::kBranded
  // These remain in this local config only; portable/shared settings omit them.
  std::atomic<std::uint32_t> privacy_cover_color_rgb_{0};
  std::string privacy_cover_image_path_;
  std::atomic<bool> trusted_devices_only_{false};
  std::atomic<bool> remote_assist_allowed_{true};
  std::atomic<bool> confirm_incoming_connections_{false};
  std::atomic<bool> host_file_transfer_allowed_{true};
  std::atomic<bool> share_lan_wake_mac_{true};
  std::atomic<bool> headless_virtual_display_{false};
  std::atomic<bool> account_auto_trust_enabled_{true};
  std::atomic<bool> allow_same_account_control_{true};
  std::atomic<bool> save_remote_previews_{true};
  std::atomic<bool> remote_preview_screenshot_{false};
  std::atomic<bool> pause_video_when_minimized_{true};
  std::atomic<int> mouse_sensitivity_percent_{100};
  std::atomic<int> video_frame_rate_preference_{60};
  std::atomic<int> video_true_color_444_{1};
  int legacy_wheel_sensitivity_percent_ = 100;
  std::map<std::string, int> device_wheel_sensitivity_;
  std::map<std::string, int> device_keyboard_shortcut_mode_;
  std::map<std::string, int> device_ctrl_cmd_swap_;
  std::map<std::string, int> device_video_bitrate_cap_bps_;
  std::map<std::string, int> device_custom_bitrate_enabled_;
  std::map<std::string, int> device_custom_bitrate_mbps_;
  std::map<std::string, int> device_video_quality_preset_;
  std::map<std::string, int> device_adaptive_resolution_;
  std::map<std::string, int> device_cursor_mode_;
  std::map<std::string, int> device_selected_display_;
  std::map<std::string, int> device_video_frame_rate_;
  std::map<std::string, int> device_window_scale_actual_;
  std::map<std::string, int> device_watch_mode_;
  std::map<std::string, int> device_stream_fullscreen_;
  std::map<std::string, int> device_audio_enabled_;
  std::map<std::string, int> device_audio_volume_percent_;
  std::map<std::string, int> device_host_mute_enabled_;
  std::map<std::string, int> device_privacy_mode_;
  std::map<std::string, int> device_invert_scroll_;
  std::map<std::string, int> device_trackpad_pinch_zoom_;
  std::map<std::string, int> device_floating_ball_docked_right_;
  std::map<std::string, int> device_floating_ball_pos_y_;
  std::map<std::string, std::vector<DisplayResolutionPreference>> remote_display_preferences_;
  int deskhub_resolution_ = 0;
  int deskhub_frame_rate_ = 0;
  int deskhub_bandwidth_mbps_ = 20;
  std::vector<BitrateTierConfig> bitrate_tiers_;
  NetworkOverlayConfig network_overlay_config_;
  // In-class defaults also serve the fresh-profile path: Load() returns early
  // when no config file exists, so a newly created profile must already hold
  // one meaningful default preset.
  std::vector<NetworkOverlayPreset> network_overlay_presets_ = {
      {kDefaultNetworkOverlayPresetName, NetworkOverlayConfig{}}};
  // Invariant: non-empty only while network_overlay_config_ is exactly this
  // preset's layout. SetNetworkOverlayConfig clears it on direct edits.
  std::string active_network_overlay_preset_ = kDefaultNetworkOverlayPresetName;
  bool portable_service_prompt_suppressed_ = false;
  bool mac_permission_prompt_dismissed_ = false;
  std::string file_transfer_save_path_ = "";
  std::map<std::string, std::set<std::uint16_t>> device_port_forward_allowlist_;
  std::map<std::string, std::map<std::uint16_t, std::uint16_t>>
      device_port_forward_rules_;
  std::map<std::string, std::string> device_connection_mode_;
  std::map<std::string, std::string> device_preferred_lan_address_;
  std::map<std::string, int> device_preferred_lan_port_;
};
}  // namespace crossdesk
#endif
