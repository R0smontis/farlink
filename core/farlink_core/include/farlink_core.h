#ifndef FARLINK_CORE_H_
#define FARLINK_CORE_H_

#include <stddef.h>
#include <stdint.h>

#if defined(_WIN32)
#if defined(FARLINK_CORE_EXPORTS)
#define FARLINK_CORE_API __declspec(dllexport)
#else
#define FARLINK_CORE_API __declspec(dllimport)
#endif
#else
#define FARLINK_CORE_API __attribute__((visibility("default")))
#endif

#ifdef __cplusplus
extern "C" {
#endif

#define FARLINK_CORE_ABI_VERSION 2

typedef struct FarlinkCore FarlinkCore;

// Zero-copy native video frame callback invoked from MiniRTC decode thread.
// - On macOS/iOS: native_pixel_buffer is a CVPixelBufferRef valid for the
//   duration of this callback (retain if held asynchronously).
// - Fallback: nv12_data / nv12_size carries tightly packed NV12 planes
//   (width * height * 3 / 2), or tightly packed BGRA8 (width * height * 4)
//   for 4:4:4 output or a Windows 4:2:0 BGRA surface without DXGI import.
typedef void (*FarlinkVideoFrameCallback)(void* user_data,
                                          const char* remote_id,
                                          int32_t width,
                                          int32_t height,
                                          const uint8_t* nv12_data,
                                          size_t nv12_size,
                                          void* native_pixel_buffer,
                                          uint64_t sequence);

FARLINK_CORE_API uint32_t farlink_core_abi_version(void);
FARLINK_CORE_API FarlinkCore* farlink_core_create(const char* app_version);
// A failed start never exposes a default profile. Destroy the failed handle
// before retrying. Only START_PROFILE_BUSY warrants automatic retries.
typedef enum FarlinkCoreStartResult {
  FARLINK_CORE_START_OK = 0,
  FARLINK_CORE_START_FAILED = -1,
  FARLINK_CORE_START_PROFILE_BUSY = -2,
  FARLINK_CORE_START_PROFILE_UNAVAILABLE = -3
} FarlinkCoreStartResult;
FARLINK_CORE_API int32_t farlink_core_start(FarlinkCore* core);
FARLINK_CORE_API void farlink_core_tick(FarlinkCore* core, int32_t lan_visible);
// UI thread, only during a requested microphone session. Zero stops the pump.
FARLINK_CORE_API int32_t farlink_core_pump_microphone(FarlinkCore* core);
FARLINK_CORE_API void farlink_core_destroy(FarlinkCore* core);

FARLINK_CORE_API uint64_t farlink_core_state_version(FarlinkCore* core);
FARLINK_CORE_API char* farlink_core_snapshot_json(FarlinkCore* core);
FARLINK_CORE_API void farlink_core_free_string(char* str);

// Optional local client lock in ABI 2. Commands run on the UI thread.
// Use app_lock in the snapshot for the observed state. Passwords are never
// returned or accepted through the general settings JSON patch.
typedef enum FarlinkAppLockAction {
  FARLINK_APP_LOCK_ACTIVITY = 0,
  FARLINK_APP_LOCK_LOCK = 1,
  FARLINK_APP_LOCK_UNLOCK = 2,
  FARLINK_APP_LOCK_CONFIGURE = 3,
  FARLINK_APP_LOCK_DISABLE = 4
} FarlinkAppLockAction;
// For configure, a null/empty new password keeps the current password.
// Results: 0 success, -1 unavailable, -2 invalid, -3 locked,
// -4 incorrect password, -5 storage error (read back the snapshot).
FARLINK_CORE_API int32_t farlink_core_app_lock(
    FarlinkCore* core, int32_t action, const char* current_password,
    const char* new_password, int32_t idle_minutes, int32_t lock_on_start);

// Connection & device actions
FARLINK_CORE_API int32_t farlink_core_connect(FarlinkCore* core,
                                              const char* remote_id,
                                              const char* password,
                                              int32_t remember_password,
                                              int32_t view_only);
// Returns the new session ID (free with farlink_core_free_string), or NULL
// if the attempt could not be started.
FARLINK_CORE_API char* farlink_core_connect_lan(FarlinkCore* core,
                                                const char* address,
                                                uint32_t port,
                                                const char* password,
                                                int32_t remember_password,
                                                const char* saved_device_id,
                                                int32_t view_only);
// Profile-aware variants preserve the C ABI for older clients. ip_family is
// 0 (automatic), 4 or 6. true_color is -1 (default), 0 (420), or 1 (444).
FARLINK_CORE_API int32_t farlink_core_connect_profile(
    FarlinkCore* core, const char* remote_id, const char* password,
    int32_t remember_password, int32_t view_only, int32_t ip_family, int32_t true_color);
FARLINK_CORE_API char* farlink_core_connect_lan_profile(
    FarlinkCore* core, const char* address, uint32_t port, const char* password,
    int32_t remember_password, const char* saved_device_id, int32_t view_only,
    int32_t ip_family, int32_t true_color);
FARLINK_CORE_API void farlink_core_disconnect(FarlinkCore* core,
                                              const char* remote_id);
FARLINK_CORE_API void farlink_core_cancel_connect(FarlinkCore* core,
                                                  const char* remote_id);
FARLINK_CORE_API int32_t farlink_core_reconnect_signal(FarlinkCore* core);
// Inspection may run on a worker thread while tick runs on the UI thread; keep
// core alive until it returns. Null/empty host inspects the active endpoint.
// Trust and clear are UI-thread mutations. Trust request: host, port,
// sha256_fingerprint, pem; response: {ok, error, fingerprint}. Free JSON strings
// with farlink_core_free_string. Clear returns -3 when the local client is locked.
FARLINK_CORE_API char* farlink_core_inspect_server_cert_json(
    FarlinkCore* core, const char* host, int32_t port);
FARLINK_CORE_API char* farlink_core_trust_server_cert_json(
    FarlinkCore* core, const char* request_json);
FARLINK_CORE_API int32_t farlink_core_clear_trusted_server_cert(FarlinkCore* core);
// A successful local rename also queues account sync for a roster device.
// The result is delivered once in the snapshot's device_action_results.
FARLINK_CORE_API int32_t farlink_core_rename_device(FarlinkCore* core,
                                                    const char* remote_id,
                                                    const char* alias);
FARLINK_CORE_API int32_t farlink_core_delete_device(FarlinkCore* core,
                                                    const char* remote_id);
// 0: sent over LAN, 1: queued router wake (with LAN fallback), negative: error.
// Queued results include route, router_name, message and error in device_action_results.
// The session tool wake_device also accepts the device ID and an optional wake_mac.
FARLINK_CORE_API int32_t farlink_core_wake_device(FarlinkCore* core,
                                                  const char* wake_mac);

// Account sync & trust actions
FARLINK_CORE_API void farlink_core_account_login(FarlinkCore* core,
                                                 const char* username,
                                                 const char* password,
                                                 const char* totp_code);
FARLINK_CORE_API void farlink_core_account_register(FarlinkCore* core,
                                                    const char* invite_code,
                                                    const char* username,
                                                    const char* password);
FARLINK_CORE_API void farlink_core_account_sync(FarlinkCore* core);
FARLINK_CORE_API void farlink_core_account_logout(FarlinkCore* core);
FARLINK_CORE_API void farlink_core_account_revoke_device(FarlinkCore* core,
                                                         const char* device_id);
FARLINK_CORE_API int32_t farlink_core_remove_trusted_device(
    FarlinkCore* core, const char* public_key);
FARLINK_CORE_API int32_t farlink_core_set_trusted_only(FarlinkCore* core,
                                                       int32_t enabled);

// Session control center actions (aligned with 05-界面结构.md)
FARLINK_CORE_API int32_t farlink_core_session_set_quality(
    FarlinkCore* core, const char* remote_id, int32_t quality_preset,
    int32_t target_fps, int32_t bitrate_cap_bps, int32_t true_color);
FARLINK_CORE_API int32_t farlink_core_session_select_display(
    FarlinkCore* core, const char* remote_id, int32_t display_index);
FARLINK_CORE_API int32_t farlink_core_session_set_watch_only(
    FarlinkCore* core, const char* remote_id, int32_t watch_only);
FARLINK_CORE_API int32_t farlink_core_session_set_cursor_mode(
    FarlinkCore* core, const char* remote_id, int32_t cursor_mode);
FARLINK_CORE_API int32_t farlink_core_session_set_game_mouse(
    FarlinkCore* core, const char* remote_id, int32_t enabled);
FARLINK_CORE_API int32_t farlink_core_session_set_audio_muted(
    FarlinkCore* core, const char* remote_id, int32_t muted);
FARLINK_CORE_API int32_t farlink_core_session_set_volume(
    FarlinkCore* core, const char* remote_id, int32_t percent);
FARLINK_CORE_API int32_t farlink_core_session_set_host_mute(
    FarlinkCore* core, const char* remote_id, int32_t muted);
FARLINK_CORE_API int32_t farlink_core_session_set_privacy(
    FarlinkCore* core, const char* remote_id, int32_t enabled);
// Request the controller's physical pixel size and negotiated capture rate.
// enabled=false requires width=height=fps=0. Returns 0 when queued.
FARLINK_CORE_API int32_t farlink_core_session_set_super_screen(
    FarlinkCore* core, const char* remote_id, int32_t enabled,
    int32_t width, int32_t height, int32_t fps);

// Isolated file-transfer command group. Call on the same UI thread as tick.
// `open` is a LOCAL, explicit connection-scoped consent action: it uses the
// production FileTransferManager::OpenBrowser policy, never an IPC/service
// permission bypass. Other operations require that grant and the same live
// authenticated, non-watch-only session. Closing a dialog does not revoke the
// connection's browser grant; disconnecting does.
// Commands: open, poll, list(path, local), cancel_list(id),
// thumbnails(paths, local, size = 96), send(path; legacy regular files),
// copy(paths, destination, download), cancel(id).
// The path "@quick_access" lists the shortcuts of that side; each entry has a kind.
// poll returns capabilities, transfer progress and drained browser events.
// One event with the returned id carries all thumbnails of a request.
// Returns JSON {ok:bool, ...}, or NULL for an invalid core. Free the result with
// farlink_core_free_string. Additive/optional symbol within ABI 2.
FARLINK_CORE_API char* farlink_core_files_command_json(
    FarlinkCore* core, const char* remote_id, const char* command_json);

// Optional desktop bridge, called by the runner on its native window thread.
// The view is the runner-owned NSView/HWND. The JSON command binds or clears
// its remote picture, or arms an explicit export from the bound picture.
// export_source reports the host's hit test of the armed press once it has
// left the picture: 0 files, 1 pending, 2 none. The session snapshot carries
// the same answer as shell_export_source. Every other command returns 0 on success.
// A null command detaches the native target before the runner destroys the view.
FARLINK_CORE_API int32_t farlink_core_shell_drag_view(
    FarlinkCore* core, void* view, const char* command_json);

// Desktop session tools. Commands use the live session and its existing
// host authorization. Release replies via farlink_core_free_string.
// display_sources returns the live binding, topology revision and native IDs.
// Source selection and mode changes require those values and the matching key.
// Virtual screen destruction requires the session's owned_virtual_key.
// A successful send is pending until the host confirms the operation. Screen
// selection also waits for the matching decoded stream. Unknown is nullable.
// Media commands require the live session's media.binding as media_binding.
// check_agent_access and session_text require the exact remote_id and positive
// media_binding of an admitted session with live video and encrypted media and
// data. check_agent_access returns ok, control, keyboard and mouse. A watch-only
// session can be viewed with all three input flags false. session_text rechecks
// keyboard access and takes text (1..4000 UTF-8 bytes, no C0, DEL or C1).
// Its ok means accepted for sending on the keyboard stream, not host injection.
// set_microphone and set_true_color take enabled. turn_once takes transport
// (udp, tcp or default). Reconnect responses return the replacement remote_id.
// Read microphone_active, chroma, texture and turn_state after negotiation.
// set_media_paused takes paused. The session then receives no video or audio,
// while file transfer and the file browser keep working.
// list_installed_apps (offset, limit, include_icons) and launch_app
// (application) return a request_id. poll_automation_results drains the
// host's replies as results: {request_id, ok, ...result fields} on success
// (list: apps[{name, path, icon_b64}], total, truncated, next_offset), or
// {request_id, ok:false, error}.
FARLINK_CORE_API char* farlink_core_session_tool_json(
    FarlinkCore* core, const char* remote_id, const char* command_json);

// Zero-copy video & fast-path input
FARLINK_CORE_API void farlink_core_set_video_callback(
    FarlinkCore* core, FarlinkVideoFrameCallback cb, void* user_data);
#if defined(_WIN32)
// BGRA surfaces may originate from either 4:2:0 or 4:4:4 video.
// DXGI handles are borrowed (not CloseHandle-able). Hold the owner through
// the last use of the surface, including while Flutter has it bound.
typedef struct FarlinkD3D11Frame {
  void* device;
  void* shared_handle;
  void* owner;
  void (*retain)(void*);
  void (*release)(void*);
  uint32_t width;
  uint32_t height;
  void* hdr10_texture;  // Borrowed RGB10A2 PQ companion; never import as Flutter BGRA.
} FarlinkD3D11Frame;
typedef struct FarlinkWindowsVideoSink {
  // Return zero to request the packed CPU callback instead.
  int32_t (*submit)(void*, const char*, const FarlinkD3D11Frame*);
  // Unique frames acquired by Flutter's raster thread, -1 before measurement.
  int32_t (*raster_fps)(void*, const char*);
} FarlinkWindowsVideoSink;
FARLINK_CORE_API void farlink_core_set_windows_video_sink(
    FarlinkCore* core, FarlinkVideoFrameCallback fallback, void* user_data,
    FarlinkWindowsVideoSink sink);
#endif
FARLINK_CORE_API void farlink_core_send_mouse(FarlinkCore* core,
                                              const char* remote_id,
                                              int32_t action_flag,
                                              float norm_x,
                                              float norm_y,
                                              float dx,
                                              float dy,
                                              float wheel_y);
// Optional ABI 2 entry point. Pass unnormalized deltas in host pixels/points
// on the same UI thread as tick. Requires session.supports_relative_mouse.
// Both manual game mode and automatic cursor.hidden_by_host use this path.
FARLINK_CORE_API void farlink_core_send_relative_mouse(
    FarlinkCore* core, const char* remote_id, double dx, double dy);
FARLINK_CORE_API void farlink_core_send_key(FarlinkCore* core,
                                            const char* remote_id,
                                            int32_t key_code,
                                            int32_t is_down);

// Permissions & settings
// On macOS, {"headless_virtual_display":bool} is a local-only opt-in for the
// next headless capture start, not an instruction to modify a live desktop.
// {"download_update":true}, {"cancel_update_download":true} and
// {"install_update":true} drive the verified update named by
// local.preferences.update_release_tag. Quit after install_update succeeds.
FARLINK_CORE_API void farlink_core_open_permission_settings(FarlinkCore* core,
                                                            int32_t kind);
FARLINK_CORE_API int32_t farlink_core_update_settings_json(
    FarlinkCore* core, const char* patch_json);

#ifdef __cplusplus
}  // extern "C"
#endif

#endif  // FARLINK_CORE_H_
