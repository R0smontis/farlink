/*
 * @Author: DI JUNKUN
 * @Date: 2026-09-04
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _REMOTE_SESSION_H_
#define _REMOTE_SESSION_H_

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <queue>
#include <deque>
#include <unordered_map>
#include <string>
#include <vector>
#include <openssl/crypto.h>

#include <remote_action.h>
#include <input_wire.h>
#include <preview_subscription.h>
#include <settings_sync_wire.h>
#include <stream_names.h>
#include "common/access_password.h"
#include "display_info.h"
#include "features/gallery/preview_resolution.h"
#include "features/input/scroll_accumulator.h"
#include "runtime/display_resolution_state.h"
#include "cursor_presentation.h"
#include "minirtc.h"
#include "platform/common/desktop_wallpaper_preview.h"
#include "rendering/video_latency.h"
#include "platform/video_renderer.h"

#include "runtime/net_traffic_stats_cache.h"
#include "runtime/display_fps.h"
#include "runtime/received_video_stats.h"
#include "runtime/live_video_settings.h"
#include "runtime/connection_auth_state.h"

namespace crossdesk {
class PeerEventHandler;
namespace lan {
struct Session;
}
}  // namespace crossdesk

namespace crossdesk::gui_detail {

struct FileTransferState {
  // Guarded by FileTransferManager::workers_mutex_. Pausing an active send
  // releases its queue slot, while retaining a bounded number of open streams.
  unsigned active_sends_ = 0;
  unsigned held_sends_ = 0;

  struct QueuedFile {
    std::filesystem::path file_path;
    std::string file_label;
    std::string remote_id;
    uint32_t file_id = 0;
    uint64_t host_generation = 0;
    uint64_t host_ticket = 0;
  };
  std::queue<QueuedFile> file_send_queue_;
  std::mutex file_queue_mutex_;

  enum class FileTransferStatus { Queued, Sending, Completed, Failed, Receiving, Cancelling, Cancelled };

  struct FileTransferInfo {
    std::string file_name;
    std::string remote_id;
    std::filesystem::path file_path;
    uint64_t file_size = 0;
    FileTransferStatus status = FileTransferStatus::Queued;
    uint64_t sent_bytes = 0;
    uint32_t file_id = 0;
    uint32_t rate_bps = 0;
    bool receiving = false;
    uint32_t wire_file_id = 0;
    bool paused = false;
  };
  std::vector<FileTransferInfo> file_transfer_list_;
  std::mutex file_transfer_list_mutex_;
};

// Runtime state for one connected or connecting remote endpoint. It groups the
// connection, media, input, window and transfer data that share one lifetime.
struct RemoteSession {
  ~RemoteSession() { OPENSSL_cleanse(remote_password_, sizeof(remote_password_)); }
  // Wall membership, stream-window visibility and input ownership are separate.
  std::atomic<bool> wall_managed_{false};
  std::atomic<bool> preview_subscription_supported_{false};
  // Advertised by peers that inject move_relative correctly; stock hosts
  // never see relative input because the controller gates game mode on this.
  std::atomic<bool> supports_relative_mouse_{false};
  std::atomic<uint8_t> trackpad_backend_{0};
  // Device failure is sticky until reconnect, including display-info refreshes.
  std::atomic<bool> trackpad_failed_{false};
  // Advertised by hosts that implement the three-state cursor policy and
  // report the effective embedded state. Controllers must not send
  // cursor_mode_request unless this is true.
  std::atomic<bool> supports_cursor_modes_{false};
  std::atomic<bool> supports_cursor_image_{false};
  // Last cursor_mode_state from the host: 2 * requested_mode + embedded,
  // kCursorModeAckNone until the first acknowledgement. Read as one atomic so
  // a UI thread never observes the mode echo and embedded bit from different
  // messages. Compare the echo with the current request to discard stale
  // responses.
  std::atomic<int> cursor_mode_ack_{kCursorModeAckNone};
  // Advertised by peers implementing the zero-allocation binary input wire
  // (libs/wire/include/input_wire.h). Controllers must keep emitting exact
  // JSON RemoteAction frames while this is false; the wire format is
  // negotiated per connection exactly like supports_relative_mouse_.
  std::atomic<bool> supports_binary_input_{false};
  std::atomic<bool> supports_mouse_side_buttons_{false};
  std::atomic<bool> preview_resolution_supported_{false};
  std::atomic<bool> preview_fps15_supported_{false};
  std::atomic<bool> preview_bandwidth_supported_{false};
  std::atomic<bool> high_bitrate_supported_{false};
  std::atomic<bool> high_fps_supported_{false};
  // Zero outside an eligible Android editor. Never stores remote text.
  std::atomic<int> android_editor_{0};
  // Advertised by peers implementing the chunked PNG clipboard protocol.
  // Image frames must never be sent to a session where this is false.
  std::atomic<bool> clipboard_image_supported_{false};
  std::atomic<bool> supports_settings_sync_{false};
  std::mutex settings_sync_mutex_;
  settings_sync::Request settings_sync_;
  // Advertised by peers with a host-side speaker mute backend. The Host
  // mute control must never send host_mute commands without it.
  std::atomic<bool> host_mute_supported_{false};
  std::atomic<HostMuteState> host_output_mute_{HostMuteState::unknown};
  // UI-thread intent: whether this controller asked the host to mute. The
  // wire command is re-sent on capability advertisement reconnect.
  std::atomic<bool> host_mute_requested_{false};
  std::atomic<bool> supports_power_actions_{false};
  std::atomic<bool> supports_super_screen_{false};
  std::atomic<bool> hdr_enabled_{false};
  std::atomic<uint32_t> hdr_request_id_{0};
  std::atomic<const char*> hdr_status_{nullptr};
  std::chrono::steady_clock::time_point hdr_wait_since_{};
  bool hdr_presented_ = false;
  std::atomic<bool> super_screen_pending_{false};
  std::mutex super_screen_mutex_;
  SuperScreenCommand super_screen_state_;
  uint32_t next_super_screen_request_id_ = 0;
  std::condition_variable super_screen_disconnect_cv_;
  uint32_t super_screen_disconnect_ack_ = 0;
  bool super_screen_disconnect_accepted_ = false;
  bool super_screen_disconnect_intent_ = false;
  bool super_screen_keep_requested_ = false;
  // One-time seeding guard for video_bitrate_cap_bps_: the persisted
  // per-device cap loads once the device preference key is final, never
  // overwriting a cap the user picked in-session.
  std::atomic<bool> bitrate_cap_seeded_{false};
  std::atomic<bool> quality_preset_seeded_{false};
  std::atomic<bool> device_prefs_seeded_{false};
  std::atomic<bool> initial_audio_mute_synced_{false};
  std::atomic<bool> saved_display_applied_{false};
  std::atomic<bool> saved_privacy_applied_{false};
  std::atomic<bool> invert_scroll_enabled_{false};
  std::atomic<bool> trackpad_pinch_zoom_enabled_{true};
  std::atomic<bool> last_pointer_synced_{false};
  std::atomic<float> last_synced_pointer_x_{-1.0f};
  std::atomic<float> last_synced_pointer_y_{-1.0f};
  std::atomic<bool> host_restarting_{false};
  std::atomic<int64_t> host_restart_notice_ns_{0};
  std::atomic<bool> host_disconnected_{false};
  std::atomic<int64_t> host_restart_retry_after_ms_{3000};
  std::atomic<int64_t> host_restart_window_ms_{120000};
  std::string lan_endpoint_address_;
  unsigned lan_endpoint_port_ = 0;
  std::string lan_device_id_;
  std::atomic<bool> preview_needs_sync_{true};
  std::atomic<uint32_t> preview_ack_{0};
  std::atomic<bool> preview_accepted_{false};
  uint32_t preview_request_ = 0;
  PreviewSubscription preview_requested_;
  gallery::PreviewResolutionDebouncer preview_resolution_;
  std::chrono::steady_clock::time_point preview_request_at_{};
  // A standalone file transfer keeps its data channels but subscribes to no
  // video or audio. Applied by the next preview subscription.
  std::atomic<bool> media_paused_for_file_only_{false};
  // Host replies to this controller's automation requests, oldest first,
  // until the UI drains them. Each entry is one JSON object with the
  // request_id, ok, and the host's result fields or its error code.
  static constexpr std::size_t kMaxAutomationResults = 64;
  std::mutex automation_results_mutex_;
  std::deque<std::string> automation_results_;
  // MCP shares the transport with Quick Launch, never its completion queue.
  uint64_t agent_automation_id_ = 0;
  uint64_t agent_automation_binding_ = 0;
  std::string agent_automation_result_;
  // Accessed only on the FFI/UI thread, excluded from normal browser polls.
  uint32_t agent_browser_request_ = 0;
  uint64_t agent_browser_binding_ = 0;
  std::atomic<bool> clipboard_allowed_{false};
  std::atomic<bool> clipboard_requested_{true};
  // Focus may move to Finder/Explorer for a paste. Only consent changes
  // invalidate already published offers, including a rapid off/on toggle.
  std::atomic<uint64_t> clipboard_file_generation_{0};
  void SetClipboardStreamFocused(bool focused) { last_focused_stream_.store(focused); }
  void RevokeClipboardFileOffer() { ++clipboard_file_generation_; }
  bool ClipboardFileSharingEnabled() const {
    return !closing_ && !media_paused_for_file_only_ && connection_status_ == MiniRtcConnectionConnected && stream_window_open_ &&
           control_mouse_ && !watch_only_ && !view_only_locked_ && clipboard_requested_;
  }
  std::atomic<uint64_t> input_generation_{0};
  std::atomic<int> gallery_preview_width_{0};
  std::mutex gallery_frame_mutex_;
  std::vector<unsigned char> gallery_rgba_;
  int gallery_width_ = 0, gallery_height_ = 0;
  uint64_t gallery_sequence_ = 0;
  std::chrono::steady_clock::time_point gallery_frame_at_{};
  VideoLatencyFrame gallery_frame_timing_;
  // Keep preview submission estimates separate from stream presentation times.
  std::shared_ptr<VideoLatencyStats> gallery_video_latency_ =
      std::make_shared<VideoLatencyStats>();
  // Decoder-thread scratch memory, never shared with the UI.
  std::mutex gallery_conversion_mutex_;
  std::vector<unsigned char> gallery_nv12_, gallery_scaled_;
  std::vector<unsigned char> gallery_rgba_back_;
  std::shared_ptr<lan::Session> lan_session_;
  MiniRtcParams params_;
  bool true_color_444_ = false;  // UI-thread intent, not the negotiated wire format.
  inline static std::atomic<uint64_t> next_media_binding_{0};
  std::atomic<uint64_t> media_binding_{++next_media_binding_};
  bool turn_once_ = false;
  bool media_reconnect_queued_ = false;
  std::atomic<bool> host_true_color_ready_{false};
  std::atomic<uint8_t> voice_route_{0};
  std::atomic<uint64_t> gamepad_ticket_{0};
  std::atomic<bool> supports_microphone_playback_{false};
  std::atomic<bool> host_microphone_allowed_{false};
  std::atomic<bool> microphone_pending_{false};
  std::atomic<bool> microphone_active_{false};
  std::atomic<const char*> microphone_error_{""};
  MiniRtcPeerPtr* peer_ = nullptr;
  std::shared_ptr<PeerEventHandler> peer_events_;
  std::atomic<bool> closing_{false};
  // Transport callbacks request window closure; only the UI thread destroys it.
  std::atomic<bool> remote_close_pending_{false};
  std::string audio_label_ = kAudioStream;
  std::string data_label_ = kDataStream;
  std::string mouse_label_ = kMouseStream;
  std::string keyboard_label_ = kKeyboardStream;
  std::string file_label_ = kFileStream;
  std::string control_data_label_ = kControlStream;
  std::string file_feedback_label_ = kFileFeedbackStream;
  std::string clipboard_label_ = kClipboardStream;
  std::string local_id_;
  std::string remote_id_;
  // Stable device/server identity; LAN's remote_id_ is a temporary session key.
  std::string device_preference_key_;
  ScrollAccumulator scroll_;  // UI thread, one fractional remainder per axis and session.
  // Binary input wire encoder state for this session: owns the per-session
  // sequence counter and the cumulative relative-motion counters. UI thread
  // for the Slint input path; the game-mode sender thread uses the same
  // object through the runtime's encoding entry points, so all access is
  // serialized by input_encoder_mutex_.
  std::mutex input_encoder_mutex_;
  input_wire::Encoder input_encoder_;
  bool exit_ = false;
  bool signal_connected_ = false;
  MiniRtcSignalStatus signal_status_ = MiniRtcSignalStatus::MiniRtcSignalClosed;
  std::atomic<bool> connection_established_{false};
  std::atomic<bool> was_connected_{false};
  // Transport callbacks publish changes; the UI thread persists history.
  std::atomic<bool> recent_connection_dirty_{false};
  bool rejoin_ = false;
  bool enable_mouse_control_ = true;
  bool mouse_controller_is_started_ = false;
  // One playback preference for both subscription requests and audio delivery.
  std::atomic<bool> audio_capture_button_pressed_{true};
  std::atomic<bool> control_mouse_{true};
  // Explicit view-only intent also excludes this session from gallery group input.
  // A background gallery preview alone does not impose that restriction.
  std::atomic<bool> watch_only_{false};
  // --view-only is a launch-time restriction: unlike the in-session watch
  // toggle it can never be lifted by the UI, so control admission stays denied
  // for the whole session.
  std::atomic<bool> view_only_locked_{false};
  bool streaming_ = false;
  bool p2p_mode_ = true;
  bool remember_password_ = false;
  // Credential rejection is published by transport callbacks and consumed on
  // the UI thread before session teardown can remove this record.
  std::atomic<bool> credential_rejected_{false};
  std::atomic<bool> password_prompt_reset_pending_{false};
  std::string credential_record_id_;
  char remote_password_[access_password::kMaxLength + 1] = "";
  ConnectionAuthState connection_auth_;
  // Reused across frames by the decode callback thread when a CPU NV12
  // native frame has to be materialized for a renderer that rejects it.
  std::vector<unsigned char> native_cpu_fallback_;

  // Written by the decode callback thread and consumed by the UI thread.
  std::mutex video_frame_mutex_;
  std::shared_ptr<std::vector<unsigned char>> front_frame_;
  std::shared_ptr<std::vector<unsigned char>> back_frame_;
  // Retains the most recent background CPU frame across disconnect cleanup
  // so closing a background window can still update its recent-item thumbnail.
  std::shared_ptr<std::vector<unsigned char>> thumbnail_frame_;
  VideoRenderer::Snapshot thumbnail_snapshot_;
  // Validated JPEG from this host. Protected by video_frame_mutex_ and kept
  // until the final history write even if the renderer has already shut down.
  std::shared_ptr<const std::string> wallpaper_preview_;
  wallpaper_preview::ChunkAssembler wallpaper_assembler_;

  int thumbnail_width_ = 0;
  int thumbnail_height_ = 0;
  std::chrono::steady_clock::time_point background_snapshot_time_;
  bool render_rect_dirty_ = false;
  bool stream_cleanup_pending_ = false;
  int video_width_ = 0;
  int video_height_ = 0;
  int selected_display_ = 0;
  size_t video_size_ = 0;
  uint64_t video_frame_sequence_ = 0;
  VideoLatencyFrame video_frame_timing_;
  // Controller-side connect-request anchor: when this session object was
  // created for an outgoing connection. Shared with the latency stats so the
  // render path can emit the once-per-session first-presented line.
  std::shared_ptr<VideoLatencyStats::SessionObservability> session_observability_ =
      std::make_shared<VideoLatencyStats::SessionObservability>();

  // Called once when an outgoing controller session is created. The connect
  // anchor is the session creation time; resolution arrives per frame and the
  // codec is mirrored when transport reports land.
  void InitSessionObservability(const std::string& remote_id) {
    session_observability_->remote_id = remote_id;
    session_observability_->connect_time = std::chrono::steady_clock::now();
    video_latency_->SetSessionObservability(session_observability_);
  }
  std::shared_ptr<VideoLatencyStats> video_latency_ =
      std::make_shared<VideoLatencyStats>();
  std::atomic<bool> frame_dirty_{true};
  std::atomic<bool> last_focused_stream_{false};
  std::atomic<bool> stream_window_open_{true};
  std::string remote_host_name_;
  // Host metadata belongs to this connection and is protected by
  // remote_version_mutex_.
  std::mutex remote_version_mutex_;
  std::string remote_version_;
  std::string remote_capture_method_;
  std::string trust_reject_reason_;
  bool remote_host_info_received_ = false;
  HostPlatform remote_platform_ = HostPlatform::Unknown;
  std::atomic<HostPlatform> remote_platform_atomic_{HostPlatform::Unknown};
  // Resolved on the UI tick from the per-device preference and this session's
  // negotiated platform. Read by the input hot path without the version lock;
  // false for same-platform/Linux/unknown peers so a group leader's swap never
  // leaks onto followers that cannot use it.
  std::atomic<bool> ctrl_cmd_swap_active_{false};
  // Retain history metadata after disconnect resets the live capabilities.
  HostPlatform recent_platform_ = HostPlatform::Unknown;
  // Canonical wake station address learned from host information on direct
  // LAN sessions. Empty when the peer does not advertise one.
  std::string recent_wake_mac_address_;
  bool remote_service_status_received_ = false;
  std::mutex video_settings_mutex_;
  // Requested and confirmed settings for this remote session only.
  VideoSettings video_settings_{2, 60, 1};
  // The capture tier the user asked for in this session, seeded from the
  // stored preference at session start and replaced only by a chip choice in
  // this session. Never clamped: it is the intent the display/capability
  // re-evaluation converges the wire (active) tier toward, in both directions.
  // Being per-session, a fresh session re-seeds it from the preference rather
  // than inheriting whatever tier a prior session happened to end on.
  int requested_video_frame_rate_ = 60;
  // Refresh rate of the display the stream window is on, published by the UI
  // thread before/while the session negotiates. The transport callback thread
  // reads this atomic so the very first video-settings request can obey the
  // panel without touching SDL or AppKit off the UI thread. Zero means the
  // display is not known yet; callers then apply only the peer capability and
  // let the UI re-evaluation converge once a display is known.
  std::atomic<double> display_refresh_hz_{0.0};
  bool video_settings_supported_ = false;
  VideoSettings applied_video_settings_{2, 60, 1, 0, false};
  LiveVideoSettings live_video_settings_;
  // In-session video bitrate cap (bps; 0 = Auto, no cap). UI-thread written;
  // folded into the subscription's max_bitrate_bps by the preview sync, which
  // is the negotiated runtime wire path. Not under video_settings_mutex_: it
  // feeds the subscription merge, not the video_settings handshake.
  std::atomic<int> video_bitrate_cap_bps_{60'000'000};
  // The two 16-bit bounds travel together across subscription/snapshot threads.
  std::atomic<uint32_t> custom_video_size_{0};
  std::atomic<bool> custom_bitrate_enabled_{false};
  std::atomic<int> custom_bitrate_mbps_{50};
  std::atomic<int> video_quality_preset_{0};
  // Until the controller loads the relay profile, use the economical default.
  std::atomic<bool> relay_profile_applied_{false};
  std::mutex privacy_status_mutex_;
  PrivacyStatus privacy_status_{};
  bool privacy_status_received_ = false;
  bool privacy_unlock_notice_ = false;
  bool privacy_desktop_available_ = true;
  bool privacy_command_pending_ = false;
  uint64_t privacy_command_tick_ = 0;
  uint32_t privacy_request_revision_ = 0;
  uint64_t privacy_status_tick_ = 0;
  bool remote_service_available_ = false;
  std::string remote_interactive_stage_;
  std::vector<DisplayInfo> display_info_list_;
  std::mutex display_resolution_mutex_;
  DisplayResolutionState display_resolution_;
  // Cursor snapshots arrive on the transport callback thread and are applied
  // by the Slint UI thread. Keep the snapshot atomic as a unit so visibility
  // and shape cannot briefly come from different protocol messages.
  std::mutex remote_cursor_state_mutex_;
  CursorState remote_cursor_state_{};
  bool remote_cursor_state_received_ = false;
  // Split sequence tracking for the unreliable cursor position stream.
  // Shape-authoritative updates ride the ordered reliable stream, so they
  // gate on cursor_shape_seq_; position fields gate independently on
  // cursor_position_seq_ so a delayed reliable shape change never loses to
  // a newer unreliable position, and its stale position payload is never
  // applied over a newer one.
  uint32_t cursor_shape_seq_ = 0;
  uint32_t cursor_position_seq_ = 0;
  CursorPresentation cursor_presentation_;
  struct DecodedCursorImage {
    uint64_t hash = 0;
    uint16_t width = 0;
    uint16_t height = 0;
    int16_t hotspot_x = 0;
    int16_t hotspot_y = 0;
    float scale = 1.0f;
    std::vector<uint8_t> rgba;
  };
  static constexpr std::size_t kMaxCachedCursorImages = 64;
  std::unordered_map<uint64_t, DecodedCursorImage> remote_cursor_images_;
  std::deque<uint64_t> remote_cursor_image_order_;
  // Shared by minirtc callbacks, Slint rendering and SDL audio callbacks.
  // Separate the UI's initial Connecting state from an actual ICE callback.
  enum class NegotiationPhase { signaling, authenticating, logged_in, ice_checking, failed };
  std::atomic<NegotiationPhase> negotiation_phase_{NegotiationPhase::signaling};
  // Join may be queued before login, or submitted on an already logged-in peer.
  std::atomic<bool> join_submitted_{false};
  std::atomic<MiniRtcConnectionStatus> connection_status_ = MiniRtcConnectionStatus::MiniRtcConnectionClosed;
  std::atomic<MiniRtcTraversalMode> traversal_mode_{MiniRtcTraversalMode::MiniRtcTraversalUnknown};
  std::string requested_connection_mode_ = "auto";
  int ice_ip_family_ = 0;
  int fps_ = 0;
  DisplayFpsEstimator display_fps_;
  std::chrono::steady_clock::time_point stats_refresh_time_;
  // UI-thread snapshot refreshed with FPS once per second.
  std::optional<VideoLatencyStats::Snapshot> video_latency_snapshot_;
  // UI-thread snapshots of the session-cumulative inter-presentation metrics
  // (D8), refreshed alongside video_latency_snapshot_ at the same 1 Hz tick.
  // Taken with the const copy-out accessors, so refreshing the HUD never
  // disturbs the running accumulator or the teardown summary. The window
  // endpoints are copied too because freezes-per-minute needs the exact
  // measured span as its denominator.
  std::optional<VideoLatencyStats::InterPresentGapStats> inter_present_snapshot_;
  VideoLatencyStats::InterPresentWindow inter_present_window_snapshot_;
  // UI-thread snapshot of the trailing-second decode/render stage windows
  // (D8 per-stage attribution), refreshed at the same 1 Hz tick as the other
  // latency snapshots. Copy-out readers, so refreshing never disturbs the
  // hot decode/render recording paths.
  VideoLatencyStats::StageSnapshot stage_snapshot_;
  NetTrafficStatsCache net_traffic_stats_;
  ReceivedVideoStats received_video_stats_;

  using QueuedFile = FileTransferState::QueuedFile;
  using FileTransferStatus = FileTransferState::FileTransferStatus;
  using FileTransferInfo = FileTransferState::FileTransferInfo;
  FileTransferState file_transfer_;

  std::shared_ptr<VideoRenderer> GetVideoRenderer() const {
    std::lock_guard lock(video_renderer_mutex_);
    return video_renderer_;
  }

  void SetVideoRenderer(std::shared_ptr<VideoRenderer> renderer) {
    std::lock_guard lock(video_renderer_mutex_);
    video_renderer_.swap(renderer);
  }

 private:
  mutable std::mutex video_renderer_mutex_;
  std::shared_ptr<VideoRenderer> video_renderer_;
};

using RemoteSessionPtr = std::shared_ptr<RemoteSession>;

}  // namespace crossdesk::gui_detail

#endif
