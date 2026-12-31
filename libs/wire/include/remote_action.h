/*
 * @Author: DI JUNKUN
 * @Date: 2026-09-01
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _REMOTE_ACTION_H_
#define _REMOTE_ACTION_H_

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include <remote_cursor_shape.h>
#include <display_resolution.h>
#include <cursor_image_codec.h>
#include <video_frame_rate.h>

namespace crossdesk {

enum ControlType {
  invalid = -1,
  mouse = 0,
  keyboard = 1,
  audio_capture = 2,
  host_infomation = 3,
  display_id = 4,
  service_status = 5,
  service_command = 6,
  keyboard_state = 7,
  cursor_state = 8,
  privacy_command = 9,
  privacy_status = 10,
  video_settings = 11,
  video_settings_status = 12,
  text_input = 13,
  video_codec_status = 14,
  display_resolution = 15,
  display_resolution_status = 16,
  // Controller -> host: mute/unmute the host machine's own speaker output
  // while the remote session continues. Payload is the union bool `a`,
  // mirroring audio_capture. Only sent to hosts advertising
  // supports_host_mute; hosts restore the original speaker state when the
  // controlling session ends.
  host_mute = 17,
  // Controller -> host: ask which side owns the cursor for this connection.
  // Carries RemoteAction::cursor_mode. Only sent to hosts advertising
  // supports_cursor_modes, on the reliable control stream.
  cursor_mode_request = 18,
  // Host -> controller: the requested mode echo plus the effective embedded
  // bit for the shared captured video. A controller rejects a state whose
  // mode no longer matches its current request (stale response).
  cursor_mode_state = 19,
  // Older hosts drop this type instead of accidentally switching a rebound slot.
  select_display_source = 20,
  display_source_status = 21,
  // Separate types: a legacy host must not interpret a density change as a
  // resolution request, or a virtual display request as a slot switch.
  display_scale = 30,
  display_scale_status = 31,
  session_virtual_display = 32,
  session_virtual_display_status = 33,
  microphone_request = 34,
  microphone_status = 35,
  restore_display_resolution = 36,
  restore_display_resolution_status = 37,
  host_mute_status = 38,
  // Controller -> host Super Screen lifecycle; status echoes its request ID.
  super_screen = 39,
  super_screen_status = 40,
  // Independent of enable/disable so a legacy host can never interpret a
  // disconnect preference as a display change.
  super_screen_disconnect = 41,
  super_screen_disconnect_status = 42,
  // Controller -> host: ephemeral annotation strokes drawn over the host's
  // screen. Top-level JSON payload:
  //   action: "stroke" | "clear" | "undo"
  //   display_id: target display slot
  //   color: ARGB uint32, width: stroke width in logical px
  //   points: [[nx, ny], ...] normalized to the target display bounds
  remote_annotation = 43,
  // Controller -> host: native precision trackpad gesture (two-finger smooth
  // scroll with phases or two-finger analog pinch-to-zoom).
  trackpad_gesture = 44,
};

enum class HostMuteState : uint8_t { unknown, unmuted, muted };

// Who draws the remote cursor and hence whether it is burned into the video.
// The values are wire values; append only.
enum class CursorMode { smart = 0, controller = 1, host = 2 };

// Packs a cursor mode state into the single atomic controllers publish to
// their UI: requested mode echo in the high bits, effective embedded bit in
// the low bit. -1 is the no-acknowledgement sentinel.
inline constexpr int kCursorModeAckNone = -1;
inline int EncodeCursorModeAck(CursorMode mode, bool embedded) {
  return 2 * static_cast<int>(mode) + (embedded ? 1 : 0);
}

enum MouseFlag {
  move = 0,
  left_down,
  left_up,
  right_down,
  right_up,
  middle_down,
  middle_up,
  wheel_vertical,
  wheel_horizontal,
  // Flags 0..9 are already on the wire. Only send newer flags to peers
  // advertising the corresponding capability: old hosts may warp the cursor.
  move_relative = 9,
  back_down = 10,
  back_up = 11,
  forward_down = 12,
  forward_up = 13,
};

// Mouse button state uses dense bits, independent of the wheel and motion
// flags between middle and back. Keep this order across all input backends.
struct MouseButtonEdges {
  MouseFlag down;
  MouseFlag up;
};
inline constexpr MouseButtonEdges kMouseButtons[] = {
    {left_down, left_up}, {right_down, right_up}, {middle_down, middle_up},
    {back_down, back_up}, {forward_down, forward_up}};
inline constexpr int kMouseButtonCount = sizeof(kMouseButtons) / sizeof(kMouseButtons[0]);
inline constexpr unsigned kAllMouseButtons = (1u << kMouseButtonCount) - 1;

constexpr bool IsSideMouseButton(int flag) {
  return flag >= back_down && flag <= forward_up;
}

// A group can contain legacy peers and peers that support only one extension.
constexpr bool CanSendMouseFlag(int flag, bool relative, bool side_buttons) {
  if (flag == move_relative) return relative;
  if (IsSideMouseButton(flag)) return side_buttons;
  return flag >= move && flag <= wheel_horizontal;
}

constexpr int MouseButtonIndex(int flag) {
  for (int i = 0; i < kMouseButtonCount; ++i)
    if (flag == kMouseButtons[i].down || flag == kMouseButtons[i].up) return i;
  return -1;
}

constexpr unsigned MouseButtonBit(int flag) {
  const int index = MouseButtonIndex(flag);
  return index < 0 ? 0u : 1u << index;
}

constexpr bool IsMouseButtonDown(int flag) {
  const int index = MouseButtonIndex(flag);
  return index >= 0 && flag == kMouseButtons[index].down;
}

constexpr bool IsMouseButtonUp(int flag) {
  const int index = MouseButtonIndex(flag);
  return index >= 0 && flag == kMouseButtons[index].up;
}

constexpr unsigned UpdateMouseButtons(unsigned pressed, int flag) {
  const unsigned bit = MouseButtonBit(flag);
  return IsMouseButtonDown(flag) ? pressed | bit : pressed & ~bit;
}

enum KeyFlag { key_down = 0, key_up };
enum class ServiceCommandFlag : uint8_t {
  send_sas = 0,
  lock_workstation = 1,
  shutdown = 2,
  reboot = 3,
};

// Decoded binary buttons either name an absolute point or use the host cursor.
// Older JSON buttons follow the preceding movement mode.
enum class MousePosition : uint8_t { legacy, absolute, current };

struct Mouse {
  float x;
  float y;
  int s;
  MouseFlag flag;
  // Relative displacement for move_relative as a fraction of the controlled
  // display's width (dx) and height (dy) — the same resolution-independent
  // spirit as the absolute x/y above it, so mid-session resolution
  // adaptation of the encoded stream cannot change sensitivity. The
  // controller computes local point deltas normalised by the rendered video
  // rect in points; the host multiplies by its own display size in points
  // for the Core Graphics point and delta fields. Sub-pixel fractions are
  // preserved here; the host accumulates them losslessly in double.
  // Zero when absent in the wire message.
  float dx;
  float dy;
  MousePosition position;
};

struct Key {
  std::size_t key_value;
  uint32_t scan_code;
  bool extended;
  KeyFlag flag;
};

inline constexpr std::size_t kMaxKeyboardStateKeys = 32;

struct KeyboardStateKey {
  std::size_t key_value;
  uint32_t scan_code;
  bool extended;
};

struct KeyboardState {
  uint32_t seq;
  std::size_t pressed_count;
  KeyboardStateKey pressed_keys[kMaxKeyboardStateKeys];
};

// Optional presentation metadata. Zero preserves pre-metadata peers' behavior.
enum class CursorRenderMode : uint8_t {
  legacy = 0,
  separate,
  embedded,
  hidden,
  unknown,
};

enum class CursorHiddenReason : uint8_t {
  unspecified = 0,
  system_hidden,
  system_suppressed,
  no_pointing_device,
  sampling_failed,
  secure_desktop_pending,
};

struct CursorState {
  uint32_t seq;
  bool visible;
  RemoteCursorShape shape;
  bool position_valid;
  float x;
  float y;
  // Normalized displacement from the input hotspot to the visible cursor
  // anchor. This is presentation metadata and must not affect input mapping.
  float visual_offset_x;
  float visual_offset_y;
  int display_id;
  // Whether receivers should apply the position fields in this message.
  // Shape-only updates set this to false so cursor appearance can remain
  // responsive while position feedback to the input source is suppressed.
  bool position_update;
  // Keep visible/shape for old receivers; new receivers can distinguish an
  // embedded pointer from a hidden pointer and an unavailable sample.
  CursorRenderMode render_mode;
  CursorHiddenReason hidden_reason;
  // Optional host cursor bitmap identity & metrics for pixel-accurate remote
  // cursor synchronization. Zero image_hash means semantic |shape| only.
  uint64_t image_hash;
  uint16_t image_width;
  uint16_t image_height;
  int16_t hotspot_x;
  int16_t hotspot_y;
  float image_scale;
};

enum class HostPlatform { Unknown, Windows, MacOS, Linux, IOS, Android, HarmonyOS };

const char* HostPlatformName(HostPlatform platform);
HostPlatform ParseHostPlatform(const std::string& platform);

struct HostInfo {
  char host_name[64];
  std::size_t host_name_size;
  // Optional; an empty string means the peer version is unknown.
  char app_version[64];
  // Optional; empty when the peer does not report its capture backend.
  char capture_method[32];
  // Optional on the wire; missing or unrecognized values are unknown.
  HostPlatform platform;
  char** display_list;
  std::size_t display_num;
  int* left;
  int* top;
  int* right;
  int* bottom;
  // Optional capability; absent in legacy desktop and web host information.
  bool supports_privacy_screen;
  bool supports_session_virtual_display;
  bool supports_native_virtual_mode;
  uint8_t session_virtual_display_limit;
  bool supports_display_mode_restore;
  bool supports_video_settings;
  bool supports_video_codec_status;
  bool supports_text_input;
  bool supports_deskhub_preview;
  bool data_only;
  bool supports_deskhub_resolution;
  bool supports_deskhub_fps15;
  bool supports_deskhub_bandwidth;
  // Optional capability; absent or false means the peer caps
  // PreviewSubscription.max_bitrate_bps at 100 Mbps (v1.7.7 and earlier).
  bool supports_high_bitrate;
  // Optional capability; absent or false means the peer only understands the
  // legacy 30/60 frame rates. High-rate senders must clamp to 60 without it.
  bool supports_high_fps;
  // Optional; legacy peers keep the original single-file transfer UI.
  bool supports_file_browser;
  bool supports_file_pause;
  bool supports_lan_file_stream;
  bool supports_shell_file_drag;
  bool supports_file_clipboard;
  int file_clipboard_version;
  // Optional capability; absent means the host injects every move as an
  // absolute position and must never receive move_relative input.
  bool supports_relative_mouse;
  uint8_t trackpad_backend;  // 0 legacy, 1 gesture-only synthetic, 2 precision HID
  // Optional capability; absent means the peer only understands plain-text
  // clipboard messages on the clipboard stream. Senders must never deliver
  // clipboard_image frames to peers that do not advertise it.
  bool supports_clipboard_image;
  bool supports_clipboard_image_ack;
  // Optional wake-on-LAN station address of the host's primary interface,
  // canonical AA:BB:CC:DD:EE:FF. Empty when the host cannot determine it.
  // Never required for parsing: legacy peers neither send nor expect it.
  char mac_address[18];
  // Optional capability; absent means the host has no host-side speaker mute
  // control. Controllers must never send host_mute commands to a peer that
  // does not advertise it; legacy peers drop the unknown type harmlessly.
  bool supports_host_mute;
  bool accepts_host_mute_status;
  // Optional capability; absent means the peer neither exposes host-side
  // loopback port forwarding nor understands controller-side forwarding rules.
  bool supports_port_forward;
  // Optional capability for interactive portable settings sync (wire v1).
  bool supports_settings_sync;
  // Optional capability; absent means the peer only understands the JSON
  // RemoteAction input encoding. Binary-capable peers accept the compact
  // input_wire format (input_wire.h) on the same streams; senders must keep
  // emitting exact JSON for peers that do not advertise this.
  bool supports_binary_input;
  bool supports_mouse_side_buttons;
  // Optional capability; absent means the peer has no runtime capture-cursor
  // switch or cursor-mode state reporting. Controllers must never send
  // cursor_mode_request to a peer that does not advertise it; legacy peers
  // drop the unknown control type harmlessly.
  bool supports_cursor_modes;
  // Optional capability; when true, peer can accept/emit CursorState RGBA
  // bitmap payloads (RLE+Base64) cached by image_hash.
  bool supports_cursor_image;
  bool supports_cursor_motion;
  // 0 = legacy speaker, 1 = VB-CABLE, 2 = cable missing, 3 = service host.
  uint8_t voice_route;
  // Host-issued admission generation, zero for clients without a virtual pad.
  uint64_t gamepad_ticket;
  bool supports_microphone_playback;
  bool microphone_playback_allowed;
  bool true_color_444_ready;
  // Only a native Windows host that can keep physical displays recoverable.
  bool supports_super_screen;
  // Shutdown and reboot are opt-in, independently of Windows service status.
  bool supports_power_actions = false;
};

struct ServiceStatus {
  bool available;
  char interactive_stage[32];
};

struct ServiceCommand {
  ServiceCommandFlag flag;
};

enum class PrivacyState { unsupported, off, starting, on, stopping, failed };
enum class PrivacyCommandFlag { query, enable, disable, lock };
struct PrivacyCommand {
  PrivacyCommandFlag flag;
  bool block_local_input;
};
struct PrivacyStatus {
  PrivacyState state;
  bool supported;
  bool input_block_supported;
  bool overlay_active;
  bool input_blocked;
  bool remote_paused;
  uint32_t revision;
  char reason[256];
  // Monotonic event counter retained across status heartbeats and recovery.
  uint32_t local_unlock_revision;
};

struct VideoSettings {
  int quality;     // 0: low, 1: medium, 2: high
  int frame_rate;  // 30/60 legacy; 90/120/144 when the peer supports high fps
  int preference;  // 0: frame rate, 1: quality, 2: balanced
  uint32_t request_id;
  bool accepted;  // Only meaningful in video_settings_status.
  // VideoAdaptiveResolutionMode: 0 = unset/legacy, 1 = disabled (locked), 2 = enabled.
  uint8_t adaptive_resolution;
};

struct VideoCodecStatus {
  char encoder[128];
};

inline bool ValidVideoSettings(const VideoSettings& settings) {
  return settings.quality >= 0 && settings.quality <= 2 &&
         IsValidVideoFrameRate(settings.frame_rate) &&
         settings.preference >= 0 && settings.preference <= 2 &&
         settings.adaptive_resolution <=
             static_cast<uint8_t>(VideoAdaptiveResolutionMode::kEnabled);
}

inline constexpr std::size_t kMaxTextInputBytes = 16 * 1024;

struct SessionVirtualDisplayCommand {
  uint32_t request_id = 0;
  bool create = false;
  bool accepted = false;
  std::string display_key; // Required for release; returned for a confirmed creation.
  std::optional<SessionVirtualMode> mode = std::nullopt; // Creation requests only.
};

enum class MicrophoneReply : uint8_t {
  off, ready, playing, disabled, no_output, busy, not_allowed,
  // Encoded as legacy no_output with an optional reason.
  cable_input_silent, cable_output_silent, cable_app_silent,
};

struct MicrophoneMessage {
  uint32_t id = 0;
  bool enable = false;
  MicrophoneReply reply = MicrophoneReply::off;
};

// Display timings are independent of the encoder's fixed FPS tiers.
inline constexpr bool IsValidSuperScreenRefresh(int hz) {
  return hz >= 1 && hz <= 1000;
}

struct SuperScreenCommand {
  uint32_t request_id = 0;
  bool enabled = false;
  int width = 0;
  int height = 0;
  int fps = 0;
  bool accepted = false;
  int applied_width = 0;
  int applied_height = 0;
  int applied_fps = 0;
  std::string driver;
  std::string error;
  bool keep_on_disconnect = false;
};

struct RemoteAction {
  ControlType type = ControlType::invalid;
  union {
    Mouse m;
    Key k;
    KeyboardState ks;
    CursorState cs;
    HostInfo i{};
    bool a;
    HostMuteState host_mute_state;
    int d;
    ServiceStatus ss;
    ServiceCommand c;
    PrivacyCommand pc;
    PrivacyStatus ps;
    VideoSettings vs;
    VideoCodecStatus vcs;
  };

  // Committed UTF-8 text. Kept outside the POD union for automatic ownership.
  std::string text;
  // Optional host information extension, also returned with resolution status.
  std::vector<DisplayResolutionInfo> display_resolutions;
  std::vector<SessionVirtualMode> session_virtual_modes;
  // Source selection shares the identity and request ID, not the resolution.
  DisplayResolutionChange resolution_change;
  SessionVirtualDisplayCommand virtual_display;
  SuperScreenCommand super_screen;
  MicrophoneMessage microphone;
  // Controller preferences sent with its initial host information.
  std::vector<DisplayResolutionPreference> preferred_display_resolutions;
  // Only meaningful for cursor_mode_request and cursor_mode_state. The state
  // message echoes the requested mode so a controller can discard responses
  // that belong to an older request.
  CursorMode cursor_mode = CursorMode::smart;
  // Only meaningful for cursor_mode_state: whether the host's captured video
  // currently embeds the cursor for every viewer of this shared capture.
  bool cursor_embedded = false;
  // Optional RLE+Base64 RGBA cursor bitmap for cursor_state when cs.image_hash
  // is non-zero and the receiver has not yet cached that hash.
  std::string cursor_image_rgba_rle_b64;

  std::string to_json() const;
  bool from_json(const std::string& json_string);

  static std::string ToJson(const RemoteAction& action);
  static bool FromJson(const std::string& json_string, RemoteAction& output);
};

// Releases the dynamically allocated display arrays held by host information.
// Other RemoteAction variants require no explicit cleanup and are left unchanged.
void FreeRemoteAction(RemoteAction& action);

// One display as advertised in host information; bounds are virtual-desktop
// pixel coordinates.
struct HostDisplay {
  std::string name;
  int left = 0;
  int top = 0;
  int right = 0;
  int bottom = 0;
};

// Builds the host_infomation message advertised on every new connection.
// |host_name| is UTF-8 and truncated at a character boundary to fit the wire
// field size. The display arrays are heap-allocated with the same layout the
// decoder produces; release the result with FreeRemoteAction. An allocation
// failure yields an empty display list rather than a partially filled one.
// Missing or oversized app versions are advertised as unknown (empty).
RemoteAction MakeHostInformation(const std::string& host_name,
                                 const std::vector<HostDisplay>& displays,
                                 bool supports_privacy_screen,
                                 const std::string& app_version = {},
                                 HostPlatform platform = HostPlatform::Unknown);

}  // namespace crossdesk

#endif
