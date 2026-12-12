#include "application/gui_application.h"

#include <SDL3/SDL.h>
#include <openssl/rand.h>
#include <remote_action.h>
#include <input_wire.h>
#include <slint.h>
#include <tinyfiledialogs.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <future>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <nlohmann/json.hpp>
#include <optional>
#include <random>
#include <set>
#include <shared_mutex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "common/access_password.h"
#include "common/filesystem_utf8.h"
#include "crossdesk_ui.h"
#include "features/about/about_catalog.h"
#ifndef __OHOS__
#include "features/update/update_check_ui.h"
#include "features/update/update_installer.h"
#include "features/update/update_session_recovery.h"
#endif
#include "features/feedback/diagnostic_export.h"
#include "features/file_transfer/transfer_notification_layout.h"
#include "features/file_transfer/transfer_notification_state.h"
#include "features/file_transfer/file_browser_window.h"
#include "features/file_transfer/shell_drag_controller.h"
#include "features/gallery/gallery_fullscreen_transition.h"
#include "features/gallery/gallery_window_state.h"
#include "features/gallery/gallery_workspace.h"
#include "features/gallery/preview_bandwidth.h"
#include "features/gallery/preview_resolution.h"
#include "features/input/game_mode_capture_state.h"
#include "features/input/key_mapping.h"
#include "features/input/keyboard_platform_support.h"
#include "features/input/pointer_motion.h"
#include "features/input/trackpad_scroll_policy.h"
#include "features/input/stream_keyboard_focus.h"
#include "features/settings/bitrate_cap_preset.h"
#include "features/settings/bitrate_tiers.h"
#include "features/settings/network_overlay.h"
#include "features/settings/network_overlay_presets.h"
#include "filesystem_utf8.h"
#include "app/launch_options.h"
#include "localization.h"
#include "network/lan/wake_on_lan.h"
#include "platform.h"
#include "platform/machine_identity.h"
#ifndef __OHOS__
#include "platform/instance_activation.h"
#endif
#include "platform/video_renderer.h"
#include "rendering/slint_video_presenter.h"
#include "rendering/video_geometry.h"
#include "rendering/video_frame_diagnostics.h"
#include "privacy/privacy_cover_style.h"
#include "runtime/privacy_control_state.h"
#include "features/settings/video_quality_preset.h"
#if _WIN32
#include <windows.h>

#include "platform/windows/gui/slint_backend.h"
#include "platform/windows/input/windows_input_marker.h"
#include "platform/windows/gui/session_end_observer.h"
#include "platform/windows/gui/tray/win_tray.h"
#include "platform/windows/gui/window_icons.h"
#include "platform/windows/gui/window_taskbar.h"
#include "platform/windows/gui/window_chrome.h"
#include "platform/windows/service/autostart_control.h"
#include "platform/windows/service/interactive_desktop.h"
#include "platform/windows/service/unattended_config.h"
#elif defined(__APPLE__)
#include "platform/macos/gui/tray/mac_tray.h"
#include "platform/macos/gui/video_frame_scheduler.h"
#include "platform/window_drag.h"
#include "platform/macos/gui/macos_cursor_sync.h"
#include "platform/macos/gui/macos_trackpad_bridge.h"
#elif defined(__OHOS__)
#include "platform/harmony/harmony_autostart.h"
#include "platform/harmony/gui/tray/harmony_tray.h"
#include "platform/harmony/gui/window_state.h"
#include "tools/file_transfer.h"
#elif (defined(__linux__) && !defined(__OHOS__))
#include <GL/gl.h>
#include <X11/Xatom.h>
#include <X11/Xcursor/Xcursor.h>
#include <X11/Xlib.h>
#include <unistd.h>

#include "platform/linux/gui/cuda_graphics.h"
#include "platform/linux/gui/tray/linux_tray.h"
#include "platform/linux/gui/wayland_activation.h"
#include "platform/linux/headless/headless_console.h"
// Xlib defines Status as a macro; keep it out of the rest of this file.
#undef Status
#endif
#include "rd_log.h"
#include "server_window_state.h"
#include "signal_server_settings.h"
#include <minirtc.h>
#include "ui/model_update.h"
#include "ui/ui_localization.h"
#include "window_geometry.h"
#include "window_presentation.h"

namespace crossdesk {
namespace {

using namespace std::chrono_literals;

bool SupportsControlHandCursor([[maybe_unused]] const slint::Window& window) {
#if defined(_WIN32)
  return LoadCursorW(nullptr, IDC_HAND) != nullptr;
#elif defined(__linux__) && !defined(__OHOS__)
  // Match winit's pointer aliases, without using any move/grab fallback.
  constexpr const char* names[] = {"pointer", "hand2", "hand1", "hand",
                                  "pointing_hand"};
  if (window.wayland_surface()) {
    const char* theme = std::getenv("XCURSOR_THEME");
    for (const char* name : names) {
      if (auto* images = XcursorLibraryLoadImages(name, theme, 24)) {
        const bool available = images->nimage > 0;
        XcursorImagesDestroy(images);
        if (available) return true;
      }
    }
    return false;
  }
  std::unique_ptr<Display, decltype(&XCloseDisplay)> display{
      XOpenDisplay(nullptr), XCloseDisplay};
  if (!display) return false;
  for (const char* name : names) {
    const Cursor cursor = XcursorLibraryLoadCursor(display.get(), name);
    if (cursor != None) {
      XFreeCursor(display.get(), cursor);
      return true;
    }
  }
  return false;
#else
  // AppKit supplies pointingHandCursor; other adapters resolve pointer.
  return true;
#endif
}

std::optional<std::string> GenerateRandomPassword(std::string_view current) {
  constexpr std::string_view alphabet =
      "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz";
  constexpr auto unbiased_limit = 256 - 256 % alphabet.size();
  std::string password;
  do {
    password.clear();
    while (password.size() < access_password::kGeneratedLength) {
      unsigned char value;
      if (RAND_bytes(&value, sizeof(value)) != 1) {
        return std::nullopt;
      }
      // Reject the incomplete bucket so every character is equally likely.
      if (value < unbiased_limit) {
        password.push_back(alphabet[value % alphabet.size()]);
      }
    }
  } while (password == current ||
           password.find_first_not_of("0123456789") == std::string::npos);
  return password;
}

std::string CreatePasswordChangeRequestId(uint64_t sequence) {
  const auto timestamp = std::chrono::system_clock::now()
                             .time_since_epoch()
                             .count();
  std::random_device random;
  return std::to_string(timestamp) + "-" + std::to_string(random()) + "-" +
         std::to_string(sequence);
}

#if (defined(__linux__) && !defined(__OHOS__)) && !defined(__APPLE__)
bool HasNonEmptyEnvironmentVariable(const char* name) {
  const char* value = std::getenv(name);
  return value != nullptr && value[0] != '\0';
}

class ScopedUnsetEnvironmentVariable {
 public:
  explicit ScopedUnsetEnvironmentVariable(const char* name) : name_(name) {
    if (const char* value = std::getenv(name_)) {
      original_value_ = value;
    }
    unsetenv(name_);
  }

  ~ScopedUnsetEnvironmentVariable() {
    if (original_value_) {
      setenv(name_, original_value_->c_str(), 1);
    } else {
      unsetenv(name_);
    }
  }

  ScopedUnsetEnvironmentVariable(const ScopedUnsetEnvironmentVariable&) =
      delete;
  ScopedUnsetEnvironmentVariable& operator=(
      const ScopedUnsetEnvironmentVariable&) = delete;

 private:
  const char* name_;
  std::optional<std::string> original_value_;
};

::Window X11GetActiveWindow(Display* display) {
  if (!display) {
    return 0;
  }

  const ::Window root = DefaultRootWindow(display);
  const Atom active_window_atom =
      XInternAtom(display, "_NET_ACTIVE_WINDOW", True);
  if (active_window_atom != None) {
    Atom actual_type = None;
    int actual_format = 0;
    unsigned long item_count = 0;
    unsigned long bytes_after = 0;
    unsigned char* data = nullptr;
    if (XGetWindowProperty(display, root, active_window_atom, 0, 1, False,
                           XA_WINDOW, &actual_type, &actual_format, &item_count,
                           &bytes_after, &data) == Success &&
        actual_type == XA_WINDOW && actual_format == 32 && item_count == 1 &&
        data) {
      const ::Window active_window = *reinterpret_cast<const ::Window*>(data);
      XFree(data);
      return active_window;
    }
    if (data) {
      XFree(data);
    }
  }

  ::Window focused_window = 0;
  int revert_to = RevertToNone;
  XGetInputFocus(display, &focused_window, &revert_to);
  return focused_window == None || focused_window == PointerRoot
             ? 0
             : focused_window;
}

std::optional<unsigned long> X11GetWindowProcessId(Display* display,
                                                   ::Window x11_window) {
  if (!display || !x11_window) {
    return std::nullopt;
  }

  const Atom process_id_atom = XInternAtom(display, "_NET_WM_PID", True);
  if (process_id_atom == None) {
    return std::nullopt;
  }

  Atom actual_type = None;
  int actual_format = 0;
  unsigned long item_count = 0;
  unsigned long bytes_after = 0;
  unsigned char* data = nullptr;
  const int status = XGetWindowProperty(
      display, x11_window, process_id_atom, 0, 1, False, XA_CARDINAL,
      &actual_type, &actual_format, &item_count, &bytes_after, &data);
  if (status != Success || actual_type != XA_CARDINAL || actual_format != 32 ||
      item_count != 1 || !data) {
    if (data) {
      XFree(data);
    }
    return std::nullopt;
  }

  const auto process_id = *reinterpret_cast<const unsigned long*>(data);
  XFree(data);
  return process_id;
}

bool X11WindowMatches(Display* display, ::Window x11_window,
                      const slint::Window& slint_window) {
  if (!display || !x11_window) {
    return false;
  }

  XWindowAttributes attributes;
  if (!XGetWindowAttributes(display, x11_window, &attributes)) {
    return false;
  }

  int root_x = 0;
  int root_y = 0;
  ::Window child = 0;
  if (!XTranslateCoordinates(display, x11_window, DefaultRootWindow(display), 0,
                             0, &root_x, &root_y, &child)) {
    return false;
  }

  const auto position = slint_window.position();
  const auto size = slint_window.size();
  constexpr int kGeometryTolerance = 4;
  return std::abs(root_x - position.x) <= kGeometryTolerance &&
         std::abs(root_y - position.y) <= kGeometryTolerance &&
         std::abs(attributes.width - static_cast<int>(size.width)) <=
             kGeometryTolerance &&
         std::abs(attributes.height - static_cast<int>(size.height)) <=
             kGeometryTolerance;
}

std::string X11WindowTitle(Display* display, ::Window window) {
  if (!display || !window) return {};
  unsigned char* name = nullptr;
  unsigned long length = 0, remaining = 0;
  Atom type = None;
  int format = 0;
  XGetWindowProperty(display, window, XInternAtom(display, "_NET_WM_NAME", False),
                     0, 1024, False, XInternAtom(display, "UTF8_STRING", False),
                     &type, &format, &length, &remaining, &name);
  const std::string title = name && format == 8
      ? std::string(reinterpret_cast<char*>(name), length) : std::string{};
  if (name) XFree(name);
  return title;
}

bool X11ActivateWindow(Display* display, std::string_view title) {
  if (!display) return false;
  Atom type = None;
  int format = 0;
  unsigned long count = 0, remaining = 0;
  unsigned char* data = nullptr;
  const auto root = DefaultRootWindow(display);
  if (XGetWindowProperty(display, root, XInternAtom(display, "_NET_CLIENT_LIST", False),
                         0, 4096, False, XA_WINDOW, &type, &format, &count,
                         &remaining, &data) != Success || !data) {
    if (data) XFree(data);
    return false;
  }
  bool activated = false;
  if (type == XA_WINDOW && format == 32) {
    const auto* windows = reinterpret_cast<const ::Window*>(data);
    for (unsigned long i = 0; i < count; ++i) {
      if (X11GetWindowProcessId(display, windows[i]) !=
          static_cast<unsigned long>(getpid())) continue;
      if (X11WindowTitle(display, windows[i]) != title) continue;
      XEvent event{};
      event.xclient.type = ClientMessage;
      event.xclient.window = windows[i];
      event.xclient.message_type = XInternAtom(display, "_NET_ACTIVE_WINDOW", False);
      event.xclient.format = 32;
      event.xclient.data.l[0] = 1;
      event.xclient.data.l[1] = CurrentTime;
      activated = XSendEvent(display, root, False,
                             SubstructureRedirectMask | SubstructureNotifyMask,
                             &event) != 0;
      XFlush(display);
      break;
    }
  }
  XFree(data);
  return activated;
}

#endif

#if _WIN32
HICON LoadSlintTrayIcon() {
  HMODULE module = GetModuleHandleW(nullptr);
  HICON icon = reinterpret_cast<HICON>(
      LoadImageW(module, L"IDI_ICON1", IMAGE_ICON, 0, 0, LR_DEFAULTSIZE));
  return icon ? icon : LoadIconW(nullptr, IDI_APPLICATION);
}
#endif

slint::SharedString UiText(std::string_view value) {
  return slint::SharedString(value);
}

slint::SharedString TrustFingerprint(std::string fingerprint) {
  for (size_t i = 8; i < fingerprint.size(); i += 9) fingerprint.insert(i, " ");
  return UiText(fingerprint);
}

ui::TrustedDeviceEntry TrustRow(const TrustedDevices::Device& device,
                               const std::string& remote = {}) {
  auto id = device.device_id;
  if (id.rfind("C-", 0) == 0) id.erase(0, 2);
  return {UiText(remote), UiText(device.public_key),
      UiText(device.name.empty() ? id : device.name), UiText(id), {},
      device.source == TrustedDevices::Source::Account};
}

std::string FormatPeerId(const char* id) {
  if (!id) {
    return {};
  }
  std::string compact(id);
  if (compact.size() != 9) {
    return compact;
  }
  compact.insert(3, " ");
  compact.insert(7, " ");
  return compact;
}

std::string FormatRemotePeerIdInput(std::string_view input) {
  std::string digits = gallery::Workspace::NormalizeId(std::string(input));
  digits.erase(std::remove_if(digits.begin(), digits.end(),
                              [](unsigned char c) {
                                return c < '0' || c > '9';
                              }),
               digits.end());
  if (digits.size() > 9) {
    digits.resize(9);
  }
  if (digits.size() > 3) {
    digits.insert(3, " ");
  }
  if (digits.size() > 7) {
    digits.insert(7, " ");
  }
  return digits;
}

std::string CompactPeerId(std::string id) {
  return gallery::Workspace::NormalizeId(id);
}

std::string Trim(std::string value) {
  const auto first =
      std::find_if_not(value.begin(), value.end(),
                       [](unsigned char ch) { return std::isspace(ch) != 0; });
  const auto last =
      std::find_if_not(value.rbegin(), value.rend(), [](unsigned char ch) {
        return std::isspace(ch) != 0;
      }).base();
  if (first >= last) {
    return {};
  }
  return std::string(first, last);
}

#if !defined(__APPLE__) && !defined(_WIN32)
std::string DecodeDroppedPath(std::string text) {
  const size_t line_end = text.find_first_of("\r\n");
  if (line_end != std::string::npos) {
    text.resize(line_end);
  }
  text = Trim(std::move(text));
  if (text.rfind("file://localhost/", 0) == 0) {
    text.erase(0, 16);
    text.insert(text.begin(), '/');
  } else if (text.rfind("file://", 0) == 0) {
    text.erase(0, 7);
  }

  std::string decoded;
  decoded.reserve(text.size());
  auto hex_value = [](char value) -> int {
    if (value >= '0' && value <= '9') return value - '0';
    if (value >= 'a' && value <= 'f') return value - 'a' + 10;
    if (value >= 'A' && value <= 'F') return value - 'A' + 10;
    return -1;
  };
  for (size_t i = 0; i < text.size(); ++i) {
    if (text[i] == '%' && i + 2 < text.size()) {
      const int high = hex_value(text[i + 1]);
      const int low = hex_value(text[i + 2]);
      if (high >= 0 && low >= 0) {
        decoded.push_back(static_cast<char>((high << 4) | low));
        i += 2;
        continue;
      }
    }
    decoded.push_back(text[i]);
  }
  return decoded;
}
#endif

std::optional<int> ParsePort(const slint::SharedString& text) {
  const std::string value(text);
  int port = 0;
  const auto [end, error] =
      std::from_chars(value.data(), value.data() + value.size(), port);
  if (error != std::errc{} || end != value.data() + value.size() || port <= 0 ||
      port > 65535) {
    return std::nullopt;
  }
  return port;
}

std::string ConnectionStatusText(MiniRtcConnectionStatus status, int language) {
  switch (status) {
    case MiniRtcConnectionStatus::MiniRtcConnectionConnected:
      return localization::p2p_connected[language];
    case MiniRtcConnectionStatus::MiniRtcConnectionConnecting:
      return localization::p2p_connecting[language];
    case MiniRtcConnectionStatus::MiniRtcConnectionGathering:
      return localization::p2p_gathering[language];
    case MiniRtcConnectionStatus::MiniRtcConnectionDisconnected:
      return localization::p2p_disconnected[language];
    case MiniRtcConnectionStatus::MiniRtcConnectionNoSuchTransmissionId:
      return localization::no_such_id[language];
    case MiniRtcConnectionStatus::MiniRtcConnectionIncorrectPassword:
      return localization::reinput_password[language];
    case MiniRtcConnectionStatus::MiniRtcConnectionClosed:
      return localization::p2p_closed[language];
    case MiniRtcConnectionStatus::MiniRtcConnectionRemoteUnavailable:
      return localization::device_offline[language];
    case MiniRtcConnectionStatus::MiniRtcConnectionFailed:
    default:
      return localization::p2p_failed[language];
  }
}

std::string FormatResolution(int width, int height) {
  return std::to_string(width) + " × " + std::to_string(height);
}

std::string FormatBitrate(uint32_t bits_per_second) {
  char text[48];
  if (bits_per_second < 1000) {
    std::snprintf(text, sizeof(text), "%u bps", bits_per_second);
  } else if (bits_per_second < 1000000) {
    std::snprintf(text, sizeof(text), "%u kbps", bits_per_second / 1000);
  } else {
    std::snprintf(text, sizeof(text), "%.1f Mbps", bits_per_second / 1000000.0);
  }
  return text;
}

std::string FormatTransferRate(uint32_t bits_per_second) {
  return bits_per_second == 0 ? std::string{} : FormatBitrate(bits_per_second);
}

std::string FormatLossRate(float loss_rate) {
  if (loss_rate < 0.01f) {
    return "0%";
  }
  char text[24];
  std::snprintf(text, sizeof(text), "%.0f%%", loss_rate * 100.0f);
  return text;
}

std::string FormatFileSize(uint64_t bytes) {
  char text[48];
  if (bytes < 1024) {
    std::snprintf(text, sizeof(text), "%llu B",
                  static_cast<unsigned long long>(bytes));
  } else if (bytes < 1024 * 1024) {
    std::snprintf(text, sizeof(text), "%.2f KB", bytes / 1024.0);
  } else if (bytes < 1024ULL * 1024ULL * 1024ULL) {
    std::snprintf(text, sizeof(text), "%.2f MB", bytes / (1024.0 * 1024.0));
  } else {
    std::snprintf(text, sizeof(text), "%.2f GB",
                  bytes / (1024.0 * 1024.0 * 1024.0));
  }
  return text;
}

uint32_t DecodeFirstUtf8CodePoint(const std::string& text) {
  if (text.empty()) {
    return 0;
  }
  const auto* bytes = reinterpret_cast<const unsigned char*>(text.data());
  if (bytes[0] < 0x80) {
    return bytes[0];
  }
  if ((bytes[0] & 0xE0) == 0xC0 && text.size() >= 2) {
    return ((bytes[0] & 0x1F) << 6) | (bytes[1] & 0x3F);
  }
  if ((bytes[0] & 0xF0) == 0xE0 && text.size() >= 3) {
    return ((bytes[0] & 0x0F) << 12) | ((bytes[1] & 0x3F) << 6) |
           (bytes[2] & 0x3F);
  }
  if ((bytes[0] & 0xF8) == 0xF0 && text.size() >= 4) {
    return ((bytes[0] & 0x07) << 18) | ((bytes[1] & 0x3F) << 12) |
           ((bytes[2] & 0x3F) << 6) | (bytes[3] & 0x3F);
  }
  return 0;
}

int SlintKeyToWindowsVk(const std::string& text) {
  const uint32_t key = DecodeFirstUtf8CodePoint(text);
  if (key >= 'a' && key <= 'z') {
    return static_cast<int>(key - 'a' + 'A');
  }
  if ((key >= 'A' && key <= 'Z') || (key >= '0' && key <= '9')) {
    return static_cast<int>(key);
  }
  if (key >= 0xF704 && key <= 0xF71B) {
    return 0x70 + static_cast<int>(key - 0xF704);
  }

  switch (key) {
    case 0x08:
      return 0x08;
    case 0x09:
    case 0x19:
      return 0x09;
    case 0x0A:
      return 0x0D;
    case 0x1B:
      return 0x1B;
    case 0x7F:
      return 0x2E;
    case 0x10:
      return 0xA0;
    case 0x15:
      return 0xA1;
    case 0x11:
      return 0xA2;
    case 0x16:
      return 0xA3;
    case 0x12:
      return 0xA4;
    case 0x13:
      return 0xA5;
    case 0x17:
      return 0x5B;
    case 0x18:
      return 0x5C;
    case 0x14:
      return 0x14;
    case 0x20:
      return 0x20;
    case 0xF700:
      return 0x26;
    case 0xF701:
      return 0x28;
    case 0xF702:
      return 0x25;
    case 0xF703:
      return 0x27;
    case 0xF727:
      return 0x2D;
    case 0xF729:
      return 0x24;
    case 0xF72B:
      return 0x23;
    case 0xF72C:
      return 0x21;
    case 0xF72D:
      return 0x22;
    case 0xF72F:
      return 0x91;
    case 0xF730:
      return 0x13;
    case 0xF731:
      return 0x2C;
    case 0xF734:
      return 0xB2;
    case 0xF735:
      return 0x5D;
    case 0xF748:
      return 0xA6;
    case ';':
    case ':':
      return 0xBA;
    case '\'':
    case '"':
      return 0xDE;
    case '`':
    case '~':
      return 0xC0;
    case ',':
    case '<':
      return 0xBC;
    case '.':
    case '>':
      return 0xBE;
    case '/':
    case '?':
      return 0xBF;
    case '\\':
    case '|':
      return 0xDC;
    case '[':
    case '{':
      return 0xDB;
    case ']':
    case '}':
      return 0xDD;
    case '-':
    case '_':
      return 0xBD;
    case '=':
    case '+':
      return 0xBB;
    case '!':
      return '1';
    case '@':
      return '2';
    case '#':
      return '3';
    case '$':
      return '4';
    case '%':
      return '5';
    case '^':
      return '6';
    case '&':
      return '7';
    case '*':
      return '8';
    case '(':
      return '9';
    case ')':
      return '0';
    default:
      return -1;
  }
}

struct WindowDragState {
  bool active = false;
  bool use_global_pointer = false;
  float pointer_start_x = 0;
  float pointer_start_y = 0;
  float last_local_x = 0;
  float last_local_y = 0;
  float global_to_physical_scale = 1;
  slint::PhysicalPosition window_start;
  slint::PhysicalPosition last_target;
#if (defined(__linux__) && !defined(__OHOS__)) && !defined(__APPLE__)
  std::unique_ptr<Display, decltype(&XCloseDisplay)> x11_display{nullptr,
                                                              XCloseDisplay};
  slint::Timer pointer_timer;
#endif

  bool ReadGlobalPointer(float* x, float* y) {
#if (defined(__linux__) && !defined(__OHOS__)) && !defined(__APPLE__)
    const char* driver = SDL_GetCurrentVideoDriver();
    if (driver && std::strcmp(driver, "x11") == 0) {
      // Slint can dispatch motion before SDL pumps its XInput2 events, and
      // pointer warps do not emit raw motion at all. Query X11 directly so
      // dragging never depends on SDL's cached global pointer position.
      if (!x11_display) {
        x11_display.reset(XOpenDisplay(nullptr));
      }
      if (!x11_display) {
        return false;
      }
      ::Window root, child;
      int root_x, root_y, local_x, local_y;
      unsigned int buttons;
      if (!XQueryPointer(x11_display.get(), DefaultRootWindow(x11_display.get()),
                         &root, &child, &root_x, &root_y, &local_x, &local_y,
                         &buttons)) {
        return false;
      }
      *x = static_cast<float>(root_x);
      *y = static_cast<float>(root_y);
      return true;
    }
#endif
    SDL_GetGlobalMouseState(x, y);
    return true;
  }
};

bool CanUseGlobalPointerPosition() {
  const char* driver = SDL_GetCurrentVideoDriver();
  if (driver == nullptr) {
    return false;
  }
#if (defined(__linux__) && !defined(__OHOS__)) && !defined(__APPLE__)
  // Wayland deliberately does not expose global pointer coordinates or allow
  // clients to position top-level windows.
  return std::strcmp(driver, "wayland") != 0;
#else
  return true;
#endif
}

// Place the native cursor in the stream's client area so Slint hit-tests its
// ordinary controls at the same position as the scaled video cursor.
bool PlaceStreamControlPointer(const slint::Window& window, float x, float y) {
#if defined(_WIN32)
  const HWND hwnd = window.win32_hwnd();
  if (!hwnd || GetForegroundWindow() != hwnd) return false;
  RECT client{};
  POINT current{};
  if (!GetClientRect(hwnd, &client) || IsRectEmpty(&client) || !GetCursorPos(&current) ||
      GetAncestor(WindowFromPoint(current), GA_ROOT) != hwnd ||
      !ScreenToClient(hwnd, &current) || !PtInRect(&client, current)) return false;
  const float scale = window.scale_factor();
  POINT target{std::clamp(std::lround(x * scale), client.left, client.right - 1),
               std::clamp(std::lround(y * scale), client.top, client.bottom - 1)};
  return ClientToScreen(hwnd, &target) && GetAncestor(WindowFromPoint(target), GA_ROOT) == hwnd &&
         SetCursorPos(target.x, target.y) && GetCursorPos(&current) &&
         current.x == target.x && current.y == target.y;
#elif defined(__APPLE__)
  const float scale = window.scale_factor();
  return PlaceMacStreamControlPointer(window.appkit_view(), x * scale, y * scale);
#elif defined(__linux__) && !defined(__OHOS__)
  if (window.wayland_surface()) return false;
  std::unique_ptr<Display, decltype(&XCloseDisplay)> display(XOpenDisplay(nullptr), XCloseDisplay);
  if (!display) return false;
  const auto active = X11GetActiveWindow(display.get());
  if (!X11WindowMatches(display.get(), active, window) ||
      X11GetWindowProcessId(display.get(), active) != static_cast<unsigned long>(getpid()))
    return false;
  const auto size = window.size();
  if (!size.width || !size.height) return false;
  const float scale = window.scale_factor();
  const int px = std::clamp<long>(std::lround(x * scale), 0, size.width - 1);
  const int py = std::clamp<long>(std::lround(y * scale), 0, size.height - 1);
  // Specifying the source window also limits the warp to its visible area.
  XWarpPointer(display.get(), active, active, 0, 0, 0, 0, px, py);
  ::Window root, child;
  int root_x, root_y, client_x, client_y;
  unsigned int buttons;
  return XQueryPointer(display.get(), active, &root, &child, &root_x, &root_y,
                       &client_x, &client_y, &buttons) && client_x == px && client_y == py;
#else
  return false;
#endif
}

constexpr int kWaylandTitlebarLogicalHeight = 32;

SDL_DisplayID DisplayForSlintWindow(const slint::Window& window) {
  const auto position = window.position();
  const auto size = window.size();
#if defined(__APPLE__)
  const float scale = std::max(window.scale_factor(), 0.01f);
  const SDL_Point center{
      static_cast<int>(
          std::lround(position.x / scale + size.width / (2.0f * scale))),
      static_cast<int>(
          std::lround(position.y / scale + size.height / (2.0f * scale)))};
#else
  const SDL_Point center{
      position.x + static_cast<int>(size.width / 2),
      position.y + static_cast<int>(size.height / 2)};
#endif
  const SDL_DisplayID display = SDL_GetDisplayForPoint(&center);
  return display != 0 ? display : SDL_GetPrimaryDisplay();
}

// Refresh rate (Hz) of the display a Slint window is currently on, or 0.0 when
// it cannot be determined (no cheap equivalent / unspecified), which callers
// treat as "unknown, impose no restriction". Prefers the precise rational rate
// (e.g. NTSC 60000/1001 = 59.94) and falls back to the float rate.
double RefreshRateForSlintWindow(const slint::Window& window) {
  const SDL_DisplayID display = DisplayForSlintWindow(window);
  if (display == 0) return 0.0;
  const SDL_DisplayMode* mode = SDL_GetCurrentDisplayMode(display);
  if (!mode) return 0.0;
  if (mode->refresh_rate_numerator > 0 && mode->refresh_rate_denominator > 0) {
    return static_cast<double>(mode->refresh_rate_numerator) /
           static_cast<double>(mode->refresh_rate_denominator);
  }
  return mode->refresh_rate > 0.0f ? static_cast<double>(mode->refresh_rate) : 0.0;
}

#if !defined(__APPLE__) && !defined(_WIN32)
window_geometry::PhysicalSize PhysicalWindowSize(const slint::Window& window,
                                                 float logical_width,
                                                 float logical_height) {
  const auto size = window.size();
  if (size.width > 0 && size.height > 0) {
    return {static_cast<int>(size.width), static_cast<int>(size.height)};
  }

  const float scale = std::max(window.scale_factor(), 0.01f);
  return {std::max(1, static_cast<int>(std::lround(logical_width * scale))),
          std::max(1, static_cast<int>(std::lround(logical_height * scale)))};
}
#endif

#if !defined(__APPLE__)
window_geometry::PhysicalRect PhysicalDisplayBounds(const SDL_Rect& bounds) {
  return {bounds.x, bounds.y, bounds.w, bounds.h};
}
#endif

#if defined(_WIN32)
std::optional<slint::PhysicalPosition> LoadWindowsWindowPosition(
    const nlohmann::json& saved, const char* x_key, const char* y_key) {
  if (!saved.contains(x_key) || !saved.contains(y_key)) return std::nullopt;
  if (saved.value("version", 1) >= 3)
    return slint::PhysicalPosition({saved.at(x_key).get<int32_t>(),
                                    saved.at(y_key).get<int32_t>()});

  // Older Windows layouts divided absolute desktop offsets by the window's
  // scale and did not record its monitor. Prefer the primary if ambiguous.
  const auto x = saved.at(x_key).get<double>();
  const auto y = saved.at(y_key).get<double>();
  const auto coordinate = [](double value) {
    return static_cast<int32_t>(std::clamp(std::round(value),
        double(std::numeric_limits<int32_t>::min()),
        double(std::numeric_limits<int32_t>::max())));
  };
  const auto on_display = [&](SDL_DisplayID id) {
    const float scale = std::max(1.0f, SDL_GetDisplayContentScale(id));
    return slint::PhysicalPosition({coordinate(x * scale), coordinate(y * scale)});
  };
  const auto contains = [](SDL_DisplayID id, slint::PhysicalPosition p) {
    SDL_Rect bounds{};
    const SDL_Point point{p.x, p.y};
    return SDL_GetDisplayBounds(id, &bounds) && SDL_PointInRect(&point, &bounds);
  };
  const auto primary = SDL_GetPrimaryDisplay();
  auto position = on_display(primary);
  if (contains(primary, position)) return position;
  int count = 0;
  SDL_DisplayID* displays = SDL_GetDisplays(&count);
  for (int i = 0; displays && i < count; ++i) {
    const auto candidate = on_display(displays[i]);
    if (contains(displays[i], candidate)) {
      position = candidate;
      break;
    }
  }
  SDL_free(displays);
  return position;
}
#endif

bool PositionWindowAtCenter(slint::Window& window, const slint::Window& anchor,
                            float logical_width, float logical_height,
                            [[maybe_unused]] slint::LogicalSize minimum) {
  if (!CanUseGlobalPointerPosition()) {
    return false;
  }

  const SDL_DisplayID display = DisplayForSlintWindow(anchor);
  SDL_Rect usable_bounds{};
  if (display == 0 || !SDL_GetDisplayUsableBounds(display, &usable_bounds)) {
    LOG_WARN("Unable to obtain usable display bounds for stream window: {}",
             SDL_GetError());
    return false;
  }

#if defined(__APPLE__)
  const float target_x =
      static_cast<float>(usable_bounds.x) +
      std::max(0.0f, (usable_bounds.w - logical_width) / 2.0f);
  const float target_y =
      static_cast<float>(usable_bounds.y) +
      std::max(0.0f, (usable_bounds.h - logical_height) / 2.0f);
  window.set_position(
      slint::LogicalPosition(slint::Point<float>{target_x, target_y}));
#elif defined(_WIN32)
  return FitAndCenterWindowsWindow(window, PhysicalDisplayBounds(usable_bounds),
      std::max(1.0f, SDL_GetDisplayContentScale(display)), minimum,
      slint::LogicalSize({logical_width, logical_height}));
#else
  const auto target = window_geometry::CenteredPosition(
      PhysicalDisplayBounds(usable_bounds),
      PhysicalWindowSize(window, logical_width, logical_height));
  window.set_position(slint::PhysicalPosition(
      slint::Point<int32_t>{target.x, target.y}));
#endif
  return true;
}

template <typename WindowHandle>
void DragWindow(WindowHandle& component, int phase, float mouse_x,
                float mouse_y, WindowDragState& state) {
  if (phase == 1) {
#if defined(__APPLE__)
    // Let AppKit run the native move loop. This preserves macOS window
    // snapping, Spaces, multi-display, and high-DPI behavior without manually
    // updating the window position for every pointer event.
    if (!StartNativeWindowDrag()) {
      LOG_WARN("Unable to start native macOS window drag");
    }
    state.active = false;
    return;
#endif
    auto& window = component->window();
    state.active = true;
    state.last_local_x = mouse_x;
    state.last_local_y = mouse_y;
    state.window_start = window.position();
    state.last_target = state.window_start;
    state.use_global_pointer =
        CanUseGlobalPointerPosition() &&
        state.ReadGlobalPointer(&state.pointer_start_x, &state.pointer_start_y);
    if (state.use_global_pointer) {
#if defined(__APPLE__)
      // Cocoa reports global pointer positions in logical screen points,
      // while Slint/winit accepts physical window positions.
      state.global_to_physical_scale = window.scale_factor();
#else
      state.global_to_physical_scale = 1.0f;
#endif
    }
#if (defined(__linux__) && !defined(__OHOS__)) && !defined(__APPLE__)
    if (state.use_global_pointer && state.x11_display) {
      // Moving the window can leave consecutive pointer events at identical
      // local coordinates, so Slint need not emit another TouchArea::moved.
      // Follow the global pointer throughout the drag, including those moves.
      state.pointer_timer.start(
          slint::TimerMode::Repeated, std::chrono::milliseconds(16),
          [weak = slint::ComponentWeakHandle(component), &state] {
            if (auto window = weak.lock()) {
              DragWindow(*window, 2, 0, 0, state);
            } else {
              state.active = false;
              state.pointer_timer.stop();
            }
          });
    }
#endif
    return;
  }
  if (phase == 0) {
#if (defined(__linux__) && !defined(__OHOS__)) && !defined(__APPLE__)
    state.pointer_timer.stop();
    if (state.use_global_pointer && state.x11_display) {
      DragWindow(component, 2, mouse_x, mouse_y, state);
    }
#endif
    state.active = false;
    return;
  }
  if (!state.active || phase != 2) {
    return;
  }

  auto& window = component->window();
  if (state.use_global_pointer) {
    float pointer_x = 0;
    float pointer_y = 0;
    if (!state.ReadGlobalPointer(&pointer_x, &pointer_y)) {
      return;
    }
    const int delta_x = static_cast<int>(std::lround(
        (pointer_x - state.pointer_start_x) * state.global_to_physical_scale));
    const int delta_y = static_cast<int>(std::lround(
        (pointer_y - state.pointer_start_y) * state.global_to_physical_scale));
    const slint::PhysicalPosition target(slint::Point<int32_t>{
        state.window_start.x + delta_x, state.window_start.y + delta_y});
    if (target.x != state.last_target.x || target.y != state.last_target.y) {
      window.set_position(target);
      state.last_target = target;
    }
    return;
  }

  // Retain the previous behavior for backends without global pointer access.
  const float scale = window.scale_factor();
  const auto position = window.position();
  const int delta_x =
      static_cast<int>(std::lround((mouse_x - state.last_local_x) * scale));
  const int delta_y =
      static_cast<int>(std::lround((mouse_y - state.last_local_y) * scale));
  if (delta_x != 0 || delta_y != 0) {
    window.set_position(slint::PhysicalPosition(
        slint::Point<int32_t>{position.x + delta_x, position.y + delta_y}));
  }
  state.last_local_x = mouse_x;
  state.last_local_y = mouse_y;
}

}  // namespace

struct GuiApplication::StreamView {
  explicit StreamView(std::shared_ptr<RemoteSession> props)
      : session(std::move(props)), renderer(CreateVideoRenderer()),
        presenter(renderer, session->remote_id_) {}

  std::shared_ptr<RemoteSession> session;
  std::shared_ptr<VideoRenderer> renderer;
  SlintVideoPresenter presenter;
  std::shared_ptr<slint::VectorModel<slint::SharedString>> display_model =
      std::make_shared<slint::VectorModel<slint::SharedString>>();
  std::shared_ptr<slint::VectorModel<slint::SharedString>> resolution_model =
      std::make_shared<slint::VectorModel<slint::SharedString>>();
  DisplayResolutionInfo resolution_choices;
  std::shared_ptr<slint::VectorModel<ui::NetworkStatsRow>> stats_model =
      std::make_shared<slint::VectorModel<ui::NetworkStatsRow>>();
  std::shared_ptr<slint::VectorModel<ui::BitrateTierEntry>> bitrate_tier_model =
      std::make_shared<slint::VectorModel<ui::BitrateTierEntry>>();
  std::shared_ptr<slint::VectorModel<ui::VideoQualityOption>> quality_option_model =
      std::make_shared<slint::VectorModel<ui::VideoQualityOption>>();
  std::optional<bool> requested_gap_compensation;
  int64_t gap_connection_epoch_ns = -1;
  int cursor_preference = 0;
  int cursor_request = -1;
  int applied_cursor_ack = kCursorModeAckNone;
  int64_t cursor_connection_epoch = -1;
  uint64_t cursor_request_tick = 0;
  bool cursor_send_failed = false;
  bool cursor_save_failed = false;
  bool cursor_embedded = false;
  bool relative_input = false;
  bool align_next_absolute = false;
  PointerMotion pointer_motion;
  RelativePointerMotion relative_pointer;
  uint64_t last_relative_move_tick = 0;
  uint64_t last_relative_resync_tick = 0;
#if defined(_WIN32) || defined(__APPLE__)
  bool cursor_refresh_pending = false;
#endif
  int audio_volume_percent = 100;
  bool window_prefs_restored = false;
  bool window_scale_actual = false;
  bool actual_size_applied = false;
  bool pending_restore_fullscreen = false;
  bool last_observed_fullscreen = false;
#if defined(__APPLE__)
  MacCursorSync mac_cursor_sync;
  MacTrackpadBridge mac_trackpad_bridge;
  TrackpadPinchZoomState pinch_zoom_state;
  bool pinch_ctrl_held = false;
  bool mac_bridges_attached = false;
#endif
  WindowDragState drag;
  std::string endpoint;
  unsigned endpoint_window_number = 1;
  ConfigCenter::StreamWindowSize normal_size{1280, 720};
  int position_attempts = 2;
#if defined(__APPLE__)
  int chrome_attempts = 30;
#endif
  bool was_visible = false;
  int presented_video_width = 0;
  int presented_video_height = 0;
  std::chrono::steady_clock::time_point last_stats_ui_sync{};
  bool last_stats_visible = false;
  bool last_overlay_enabled = false;
  int last_stats_language = -1;
  MiniRtcConnectionStatus last_stats_status =
      MiniRtcConnectionStatus::MiniRtcConnectionDisconnected;
  // Cached refresh-rate constraint for the display this window is on. The
  // resulting max tier are only re-derived when the window moves to a different
  // display, since SDL cannot deliver a display-change event for a winit window.
  SDL_DisplayID stream_display = 0;
  double stream_refresh_hz = 0.0;
  int stream_display_max_frame_rate = 144;
  // The (capability, display-max) constraint pair the active tier was last
  // re-evaluated against. Either half can become available/change at a
  // different moment — the display is detectable on the first tick while peer
  // capability only arrives after negotiation — so the re-evaluation must
  // re-fire when EITHER input changes, not only when the display id does.
  // -1/-1 is the never-evaluated sentinel.
  int stream_constraint_capability = -1;
  int stream_constraint_max_frame_rate = -1;
  slint::ComponentHandle<ui::StreamWindow> window = ui::StreamWindow::create();
#if defined(__APPLE__) || defined(_WIN32)
  struct ExportGesture {
    VideoPoint origin;
    int display;
    bool secondary;
    bool requested = false;
    bool outside = false;
    uint32_t id = 0;
    enum class SecondaryPress { None, AwaitingSource, AwaitingRelease };
    SecondaryPress deferred = SecondaryPress::None;
    std::optional<VideoPoint> last_motion;
  };
  std::optional<ExportGesture> shell_export;
  std::unique_ptr<shell_drag::DropTarget> shell_drop;
  bool shell_install_attempted = false;
#endif

  bool Visible() const {
    return window->window().is_visible() && !window->window().is_minimized();
  }

  bool Connected() const {
    return session->peer_ && !session->closing_ &&
           session->connection_status_ == MiniRtcConnectionStatus::MiniRtcConnectionConnected;
  }

  bool SupportsCursorModes() const {
    return Connected() &&
           session->supports_cursor_modes_.load() &&
           session->supports_relative_mouse_.load() && session->supports_binary_input_.load();
  }

  void ResetPointerMotion() {
    pointer_motion.Reset();
    relative_pointer.Reset();
    last_relative_move_tick = 0;
    last_relative_resync_tick = 0;
    align_next_absolute = false;
    window->invoke_reset_pointer_handoff();
  }

#if defined(_WIN32)
  bool PointerReleaseAvailable() const {
    return Connected() && session->stream_window_open_ && session->control_mouse_ &&
           !session->watch_only_ && !session->view_only_locked_;
  }

  bool CanReleasePointer() const {
    const HWND hwnd = window->window().win32_hwnd();
    return hwnd && GetForegroundWindow() == hwnd && Visible() && PointerReleaseAvailable() &&
           !window->get_modal_visible() && !window->get_pointer_released();
  }

  std::optional<slint::LogicalPosition> NativePointerPosition() const {
    if (!Visible()) return std::nullopt;
    const auto& native = window->window();
    const HWND hwnd = native.win32_hwnd();
    POINT point{};
    RECT client{};
    if (!hwnd || !GetCursorPos(&point) ||
        GetAncestor(WindowFromPoint(point), GA_ROOT) != hwnd ||
        !GetClientRect(hwnd, &client) || !ScreenToClient(hwnd, &point) ||
        !PtInRect(&client, point)) return std::nullopt;
    const float scale = native.scale_factor();
    return slint::LogicalPosition({point.x / scale, point.y / scale});
  }

#elif defined(__APPLE__)
  std::optional<slint::LogicalPosition> NativePointerPosition() const {
    if (!Visible()) return std::nullopt;
    float x = 0.0f;
    float y = 0.0f;
    if (!MacNativePointerPosition(window->window().appkit_view(), &x, &y))
      return std::nullopt;
    return slint::LogicalPosition({x, y});
  }
#endif

#if defined(_WIN32) || defined(__APPLE__)
  void RefreshPointerCursor() {
    if (!std::exchange(cursor_refresh_pending, false)) return;
    const auto point = NativePointerPosition();
    if (!point) return;
    // Slint applies TouchArea.mouse-cursor only during pointer hit testing.
    // Re-evaluate the actual hover position without generating remote motion
    // or touching another window.
    window->set_refreshing_pointer_cursor(true);
    window->window().dispatch_pointer_move_event(*point);
    window->set_refreshing_pointer_cursor(false);
  }
#endif

  bool Fullscreen() const {
#if defined(__APPLE__)
    return IsStreamWindowFullscreen(window->window().appkit_view());
#else
    return window->window().is_fullscreen();
#endif
  }

  void ObserveWindowState() {
    const auto& native = window->window();
    const bool fullscreen = Fullscreen();
    const bool maximized = native.is_maximized();
    window->set_fullscreen_enabled(fullscreen);
    window->set_window_maximized(maximized);
    if (position_attempts > 0 || !Visible() || fullscreen || maximized ||
        window_scale_actual)
      return;
    const auto size = native.size();
    const float scale = native.scale_factor();
    if (!(scale > 0)) return;
    // Save logical client dimensions so moving between displays with different
    // backing scales does not change the apparent size on the next connection.
    const int width = std::lround(size.width / scale);
    const int height = std::lround(size.height / scale);
    if (width >= 640 && height >= 360) normal_size = {width, height};
  }

  void SaveSize(ConfigCenter& config) {
    if (position_attempts > 0) return;  // The window closed before its first show.
    ObserveWindowState();
    if (config.SetStreamWindowSize(session->device_preference_key_, normal_size) != 0)
      LOG_WARN("Could not save control window size");
  }

  ~StreamView() {
#if defined(__APPLE__) || defined(_WIN32)
    shell_drop.reset();
#endif
#if defined(__APPLE__)
    mac_trackpad_bridge.Detach();
    mac_cursor_sync.Detach();
#endif
    session->SetVideoRenderer(nullptr);
    presenter.Detach();
#if defined(_WIN32)
    if (NativePointerPosition()) window->window().dispatch_pointer_exit_event();
#endif
    window->hide();
  }
};

struct GuiApplication::SlintUi {
#if _WIN32
  SessionEndObserver session_end;
#endif
  gallery::Workspace gallery;
  bool lan_launch_pending = false;
  // The one-shot --view-only launch restriction is consumed by ConnectLan on
  // the first attempt. Keep it for retries of that same LAN attempt so a
  // failed connection cannot come back with control privileges.
  bool lan_attempt_view_only = false;
  std::vector<std::string> gallery_ids;
  std::set<std::string> gallery_hidden_active_ids;
  struct GroupEditor {
    std::string id;
    std::shared_ptr<slint::VectorModel<ui::DeviceGroupOption>> options =
        std::make_shared<slint::VectorModel<ui::DeviceGroupOption>>();
  };
  GroupEditor group_editors[2];
  // Snapshot while the import picker is open; never includes credentials.
  std::shared_ptr<slint::VectorModel<ui::GalleryRecentDevice>> gallery_recent_model =
      std::make_shared<slint::VectorModel<ui::GalleryRecentDevice>>();
  std::string gallery_focus, gallery_auth_id, gallery_requested_auth,
      gallery_control_id;
  std::chrono::steady_clock::time_point gallery_synced{};
  std::chrono::steady_clock::time_point gallery_network_synced{};
  std::shared_ptr<slint::VectorModel<ui::GalleryNetworkDevice>> gallery_network_model =
      std::make_shared<slint::VectorModel<ui::GalleryNetworkDevice>>();
  gallery::WindowState connection_window, gallery_window;
  gallery::FullscreenTransition gallery_transition;
  struct ServerCertInspectState {
    std::mutex mu;
    bool in_flight = false;
    bool has_result = false;
    uint64_t request_id = 0;
    std::string result_json;
    std::string host;
    int port = 9099;
    std::string sha256;
    std::string trust_pem;
  };
  std::shared_ptr<ServerCertInspectState> server_cert_inspect =
      std::make_shared<ServerCertInspectState>();
  int restore_ticks[2] = {};
#if !defined(_WIN32)
  float loaded_window_scale[2] = {};
#endif
  bool gallery_shown = false;
  std::optional<slint::PhysicalSize> observed_gallery_size;
  struct Preview {
    std::weak_ptr<RemoteSession> session;
    uint64_t sequence = 0;
    slint::Image image;
  };
  std::unordered_map<std::string, Preview> gallery_previews;
  struct PendingPreview {
    std::shared_ptr<RemoteSession> props;
    PreviewSubscription demand;
    bool needs_sync = false;
  };
  std::vector<PendingPreview> gallery_pending_previews;
  std::vector<gallery::PreviewBandwidthDemand> gallery_bandwidth_demands;
  gallery::PreviewBandwidthAllocator gallery_bandwidth_allocator;
  struct BatchOperation {
    std::string id, action, file;
    // Only explicit add-device requests carry credentials; never persisted.
    std::optional<std::string> password;
    bool remember_password = false;
    enum class State { Queued, Running, AwaitingPassword, Finished };
    State state = State::Queued;
    uint32_t file_id = 0;
    std::weak_ptr<RemoteSession> session;
    std::chrono::steady_clock::time_point started{};
  };
  // Transient concurrency control only; completed operations are discarded.
  std::vector<BatchOperation> batch_operations;
  std::string saved_window_signature;
  std::chrono::steady_clock::time_point window_saved{};
  std::shared_ptr<slint::VectorModel<ui::GalleryTile>> gallery_model =
      std::make_shared<slint::VectorModel<ui::GalleryTile>>();
  std::shared_ptr<slint::VectorModel<ui::GalleryActionDevice>> gallery_selected_model =
      std::make_shared<slint::VectorModel<ui::GalleryActionDevice>>();
  float pointer_x = 0, pointer_y = 0;
  std::set<int> pressed_mouse_buttons;
  PointerMotion pointer_motion;
  // Share the window shell and dialogs, but keep each component's UI state and
  // native window independent. Only the wall instance ever uses gallery mode.
  slint::ComponentHandle<ui::MainWindow> main = ui::MainWindow::create();
  slint::ComponentHandle<ui::MainWindow> wall = ui::MainWindow::create();
#ifndef __OHOS__
  std::optional<updates::UpdateCheckUi> update_check;
  struct PendingUpdateInstall {
    std::filesystem::path asset_path;
    updates::UpdateAssetKind kind = updates::UpdateAssetKind::none;
    std::string target_tag;
    std::chrono::steady_clock::time_point launch_at{};
  };
  std::optional<PendingUpdateInstall> pending_update_install;
  updates::HostReconnectScheduler host_reconnects;
  std::vector<updates::RecoverableSession> startup_recovery_sessions;
  std::chrono::steady_clock::time_point startup_recovery_deadline{};
#endif
  auto& Window(bool gallery) { return gallery ? wall : main; }
  std::map<std::string, StreamView> streams;
  bool releasing_input = false;
  bool gallery_previous_mouse_control = false;
  std::shared_ptr<slint::VectorModel<ui::RecentConnection>> recent_model =
      std::make_shared<slint::VectorModel<ui::RecentConnection>>();
  struct TransferNotification {
    std::optional<slint::ComponentHandle<ui::FileTransferNotification>> window;
    RemoteSession::FileTransferInfo info;
    transfer_notification::Presentation presentation;
  };
  std::map<uint32_t, TransferNotification> transfer_notifications;
  std::optional<slint::ComponentHandle<ui::ClipboardFileNotification>> clipboard_notification;
  uint64_t clipboard_notification_id = 0;
  SDL_DisplayID clipboard_notification_display = 0;
  std::map<std::string, std::unique_ptr<FileBrowserWindow>> file_browsers;
  SDL_DisplayID transfer_display = 0;
  std::shared_ptr<slint::VectorModel<ui::ControllerEntry>> controller_model =
      std::make_shared<slint::VectorModel<ui::ControllerEntry>>();
  std::vector<std::string> controller_ids;
  std::string trusted_device_signature;
  std::shared_ptr<slint::VectorModel<ui::TrustedDeviceEntry>> trusted_device_model =
      std::make_shared<slint::VectorModel<ui::TrustedDeviceEntry>>();
  std::shared_ptr<slint::VectorModel<ui::TrustedDeviceEntry>> trust_candidate_model =
      std::make_shared<slint::VectorModel<ui::TrustedDeviceEntry>>();
  std::string account_state_signature;
  std::shared_ptr<slint::VectorModel<ui::AccountDeviceEntry>> account_device_model =
      std::make_shared<slint::VectorModel<ui::AccountDeviceEntry>>();
  std::string connection_dialog_remote_id;
  bool connection_password_initialized = false;
  bool connection_dialog_gallery = false;
  bool portable_service_dialog_initialized = false;
  std::string recent_model_signature;
  gallery::PreviewResolutionDebouncer recent_preview_resolution;
  gallery::PreviewResolution recent_preview_size;
  std::unordered_map<std::string, slint::Image> recent_preview_images;
  std::optional<std::string> recent_group_filter;
  std::vector<std::string> recent_filter_groups;
  slint::Timer timer;
  std::shared_ptr<void> file_dialog_lifetime = std::make_shared<int>(0);
  bool file_dialog_open = false;
  bool portable_media_refresh_pending = false;
  std::future<feedback::ExportResult> diagnostic_export;
  std::string diagnostic_saved_path;
  WindowDragState main_drag, gallery_drag;
  int main_native_titlebar_attempts = 30;
  int gallery_native_titlebar_attempts = 0;
  int localized_language = -1;
  std::chrono::steady_clock::time_point last_clipboard_poll{};
  std::chrono::steady_clock::time_point last_main_window_sync{};
  std::chrono::steady_clock::time_point last_recent_list_sync{};
  std::chrono::milliseconds ui_timer_interval{16};
  slint::Timer video_timer;
#if defined(__APPLE__)
  MacVideoFrameScheduler video_scheduler;
#endif
#ifndef __OHOS__
  std::unique_ptr<platform::InstanceActivationReceiver> activation_receiver;
#endif
#if _WIN32
  std::unique_ptr<WinTray> tray;
#elif defined(__APPLE__)
  std::unique_ptr<MacTray> tray;
#elif defined(__OHOS__)
  std::unique_ptr<HarmonyTray> tray;
#elif (defined(__linux__) && !defined(__OHOS__))
  std::unique_ptr<LinuxTray> tray;
  Display* x11_focus_display = nullptr;
  int main_activation_attempts = 0;
  std::string main_activation_token;
  std::chrono::steady_clock::time_point last_x11_activation_poll{};
#endif

  ~SlintUi() {
#if (defined(__linux__) && !defined(__OHOS__)) && !defined(__APPLE__)
    if (x11_focus_display) {
      XCloseDisplay(x11_focus_display);
    }
#endif
  }
};

GuiApplication::GuiApplication() = default;
GuiApplication::~GuiApplication() = default;

int GuiApplication::Run(bool login_launch) {
#ifndef __OHOS__
  // Publish the GUI endpoint before configuration/media initialization, so a
  // second launch can queue activation even while this window is starting.
  auto activation_receiver =
      std::make_unique<platform::InstanceActivationReceiver>();
  std::string activation_error;
  activation_receiver->Start(activation_error);
#endif
  path_manager_ = std::make_unique<PathManager>(platform::kMachineAppName);
  if (!path_manager_) {
    return -1;
  }
  exec_log_path_ = path_manager_->GetLogPath().string();
  dll_log_path_ = exec_log_path_;
  InitializeLogger();
#ifndef __OHOS__
  if (!activation_error.empty()) LOG_WARN("{}", activation_error);
#endif
  cache_path_ = path_manager_->GetCachePath().string();
  config_center_ = std::make_unique<ConfigCenter>(cache_path_ + "/config.ini");
#ifdef __APPLE__
  mac_permission_dialog_dismissed_ = config_center_->IsMacPermissionPromptDismissed();
#endif
#ifdef _WIN32
  if (SupportsServiceAutostart() && SharedHostIdentity::Configured()) {
    // User-session features attach after unlock; the persistent host keeps
    // its transport, capture and input across this transition.
    if (IsUnattendedEnabled() && !IsCurrentSessionUserDesktopActive()) {
      LOG_INFO("Waiting for the unlocked user desktop before attaching GUI features");
      do {
        Sleep(250);
      } while (IsUnattendedEnabled() && !IsCurrentSessionUserDesktopActive());
    }
    if (!PrepareSharedGuiIdentity(true)) return -1;
  }
#endif
  InitializeTrustedDevices(path_manager_->GetConfigPath() / "trusted-devices");
  LoadAccountSession();
#ifdef __APPLE__
  StartMacPermissionMigration(false);
#endif

  LOG_INFO("Farlink version: {} (Slint UI)", CROSSDESK_VERSION);

  strncpy(signal_server_ip_self_, config_center_->GetSignalServerHost().c_str(),
          sizeof(signal_server_ip_self_) - 1);
  const int signal_port = config_center_->GetSignalServerPort();
  if (signal_port > 0 && signal_port <= 65535) {
    std::snprintf(signal_server_port_self_, sizeof(signal_server_port_self_),
                  "%d", signal_port);
  }

#if defined(__linux__) && !defined(__OHOS__)
  try {
    InitializeSettings();
  } catch (const std::system_error&) {
    // Credential I/O errors are logged by SettingsManager. Exit cleanly rather
    // than initializing a new identity or crashing with an uncaught exception.
    return -1;
  }
#else
  InitializeSettings();
#endif
#ifdef _WIN32
  // Older credential caches and trust stores are available after settings initialization.
  MigrateServiceAutostart(true);
  // Upgrade an already-enabled standalone host before the GUI opens its peer.
  // Until an identity is attached the GUI can still run on its own identity,
  // e.g. before its first connection has obtained a device ID.
  if (SupportsServiceAutostart() && IsUnattendedEnabled() && !shared_identity_) {
    if (!PrepareSharedGuiIdentity(false))
      LOG_WARN("Could not upgrade the unattended host; boot startup stays off");
    else if (config_center_->SetAutostart(true) != 0)
      return -1;  // Attached to a host that could not be configured.
  }
#endif
#if defined(__linux__) && !defined(__OHOS__)
  HeadlessConsole::Instance().BindSettings(
      config_center_.get(), [this] {
        std::lock_guard<std::mutex> lock(password_change_mutex_);
        return HasActiveSession() || password_change_pending_ || credential_recovery_in_progress_;
      }, [this](SettingEffect effect) {
        ApplySettingsFromConfig(effect == SettingEffect::reconnect);
      });
#endif
  // Only a login launch that the user asked to keep in the tray may start
  // without a window. Every manual launch, and every preference to show the
  // window at login, stays visible. The tray's MinimizeToTray() below still
  // reports failure when no tray can be created, so a hidden start never
  // strands the process without a way back.
  const bool start_hidden = login_launch && config_center_->SilentAutostart();
#ifdef __APPLE__
  // A background app cannot bounce a Dock icon or steal focus while the login
  // shell is still starting. Apply it only when the window will be hidden:
  // an accessory app with a visible window would be missing from the Dock and
  // the application switcher.
  if (start_hidden) SDL_SetHint(SDL_HINT_MAC_BACKGROUND_APP, "1");
#endif
  if (!InitializeSDL()) {
    return -1;
  }
  InstallTerminationSignalHandlers();
#if _WIN32
  const auto backend = ConfigureWindowsSlintBackend();
  if (!backend.success) {
    LOG_ERROR("{}", backend.diagnostic);
    SDL_Quit();
    return -1;
  }
  LOG_INFO("Slint backend: {}; {}", backend.backend, backend.diagnostic);
#endif
  InitializeModules();
  InitializeUi();
  InitializeLan();
#ifndef __OHOS__
  ui_->activation_receiver = std::move(activation_receiver);
#endif
  // Configure the initial geometry before the native window becomes visible.
  // Subsequent ticks only acknowledge that placement and its resolved DPI.
  RestoreWindowGeometry(true);

  lan_view_only_pending_ = GetLaunchOptions().view_only;
  ui_->timer.start(slint::TimerMode::Repeated, 16ms, [this] { Tick(); });
  ScheduleNextVideoFrame();
  // The native tray icon is managed outside Slint, so Slint cannot count it
  // when deciding whether the last hidden window should stop the event loop.
  // Keep the loop alive until the tray's explicit Exit action requests quit.
  const bool hidden_to_tray = start_hidden && MinimizeMainWindowToTray();
  if (!hidden_to_tray) {
    ui_->main->show();
#if _WIN32
    ConfigureWindowsWindowIcons(ui_->main->window().win32_hwnd());
#elif defined(__APPLE__)
    ConfigureMainWindowChrome(ui_->main->window().appkit_view());
    if (start_hidden) {
      // The status item needed for a hidden start is unavailable, so the
      // window fell back to visible. Undo the background-app policy that only
      // makes sense with a tray, otherwise the window would be absent from the
      // Dock and the application switcher.
      MacActivateWindow(ui_->main->window().appkit_view());
      ui_->main_native_titlebar_attempts = 30;
    }
    PrepareNativeFileDialog();
#endif
  }
  if (login_launch) {
    // The distinction matters when diagnosing an unexpected window at login:
    // either the preference asked for it, or no tray could accept the hide.
    LOG_INFO("Autostart launch: hide_requested={}, hidden_to_tray={}",
             start_hidden, hidden_to_tray);
  }
  // The first history refresh makes remembered credentials available to the
  // ordinary LAN connection dialog for a command-line launch as well.
  ui_->lan_launch_pending = GetLaunchOptions().lan_connect;
#ifndef __OHOS__
  LoadStartupUpdateRecovery();
  if (!login_launch && !ui_->lan_launch_pending
#if defined(__linux__)
      && !HeadlessConsole::Instance().active() && !std::getenv("CROSSDESK_HEADLESS_ACTIVE")
#endif
  ) ui_->update_check->StartAutomatic();
#endif
  slint::run_event_loop(slint::EventLoopMode::RunUntilQuit);
  Cleanup();
  return 0;
}

void GuiApplication::InitializeLogger() { InitLogger(exec_log_path_); }

void GuiApplication::InitializeSettings() {
  settings_.Load();
  if (thumbnail_->SetSavePreviews(config_center_->IsSaveRemotePreviews()) != 0) {
    LOG_ERROR("Failed to clear saved remote previews");
  }
  localization_language_index_ =
      localization::detail::ClampLanguageIndex(language_button_value_);
  localization_language_ =
      static_cast<ConfigCenter::LANGUAGE>(language_button_value_);
  SyncPrivacyScreenSettings();
}

bool GuiApplication::InitializeSDL() {
#if (defined(__linux__) && !defined(__OHOS__)) && !defined(__APPLE__)
  ConfigureLinuxCudaGraphics();
  // Standard Wayland top-level windows cannot choose an absolute screen
  // position. Use the session's XWayland compatibility server for the GUI so
  // auxiliary windows such as the controlled-side status window can be
  // placed deterministically. Capture and input still detect the surrounding
  // Wayland session through XDG_SESSION_TYPE and continue to use the portal.
  const char* requested_video_driver = std::getenv("SDL_VIDEODRIVER");
  const bool video_driver_allows_x11 =
      requested_video_driver == nullptr || requested_video_driver[0] == '\0' ||
      std::strcmp(requested_video_driver, "x11") == 0;
  use_xwayland_gui_ = IsWaylandSession() &&
                      HasNonEmptyEnvironmentVariable("DISPLAY") &&
                      video_driver_allows_x11;
  if (use_xwayland_gui_) {
    setenv("SDL_VIDEODRIVER", "x11", 1);
    LOG_INFO(
        "Wayland session detected; using XWayland for positioned GUI "
        "windows while retaining Wayland portal capture and input");
  }
#endif
  // SDL disables the screensaver by default. A background remote desktop app
  // should leave automatic display sleep under the user's system settings.
#ifndef __OHOS__
  SDL_SetHint(SDL_HINT_VIDEO_ALLOW_SCREENSAVER, "1");
#endif
  if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO)) {
    LOG_ERROR("SDL initialization failed: {}", SDL_GetError());
    return false;
  }
#if (defined(__linux__) && !defined(__OHOS__)) && !defined(__APPLE__)
  const char* active_video_driver = SDL_GetCurrentVideoDriver();
  // X11 permits the manual move/position operations used by the frameless
  // main window. Keep native Wayland decorations as a compatibility fallback.
  use_x11_custom_titlebar_ =
      active_video_driver != nullptr &&
      std::strcmp(active_video_driver, "x11") == 0;
#endif

  if (const SDL_DisplayMode* mode = SDL_GetCurrentDisplayMode(0)) {
    screen_width_ = mode->w;
    screen_height_ = mode->h;
  }
  clipboard_.Initialize();
  return true;
}

void GuiApplication::InitializeModules() {
  if (modules_inited_) {
    return;
  }
  devices_.Initialize();
  CreateConnectionPeer();
  modules_inited_ = true;
}

void GuiApplication::InitializeUi() {
#if defined(__APPLE__)
  // Slint's renderer must be selected before the first component creates the
  // process-wide backend. The macOS package contains Skia (Metal) and the
  // software fallback, but no OpenGL window renderer.
  const char* requested_slint_backend = std::getenv("SLINT_BACKEND");
  if (requested_slint_backend == nullptr ||
      requested_slint_backend[0] == '\0') {
    if (setenv("SLINT_BACKEND", "winit-skia", 1) == 0) {
      LOG_INFO("Using Slint winit-skia renderer with the macOS Metal backend");
    } else {
      LOG_WARN("Unable to select the Slint Metal backend through SLINT_BACKEND");
    }
  } else {
    LOG_INFO("Using requested Slint backend: {}", requested_slint_backend);
  }
#endif
#if (defined(__linux__) && !defined(__OHOS__)) && !defined(__APPLE__)
  // Detect the desktop session before temporarily hiding Wayland variables
  // for the XWayland GUI backend below.
  const bool is_wayland_session = IsWaylandSession();
  // Winit prefers Wayland whenever WAYLAND_DISPLAY/WAYLAND_SOCKET is present.
  // Hide them only while Slint selects its process-wide window backend, then
  // restore the environment before the rest of the application starts.
  std::optional<ScopedUnsetEnvironmentVariable> wayland_display_guard;
  std::optional<ScopedUnsetEnvironmentVariable> wayland_socket_guard;
  if (use_xwayland_gui_) {
    wayland_display_guard.emplace("WAYLAND_DISPLAY");
    wayland_socket_guard.emplace("WAYLAND_SOCKET");
  }
  // Match crossdesk.desktop even when the Debian launcher runs crossdesk-bin.
  // Set this before creating any windows so X11 and Wayland share the same id.
  slint::set_xdg_app_id("farlink");
#endif
  ui_ = std::make_unique<SlintUi>();
  for (const auto& window : {ui_->main, ui_->wall})
    window->set_ip_direct_enabled(config_center_->IsIpDirectEnabled());
  ui_->main->set_lan_mode(config_center_->GetConnectionMode() ==
                          ConfigCenter::CONNECTION_MODE::DIRECT_IP);
#if _WIN32
  ui_->session_end.Start();
#endif
#if defined(__APPLE__)
  ui_->video_scheduler.Start([this](double queued_ms) {
    for (auto& [_, view] : ui_->streams)
      if (view.Visible() && view.session->frame_dirty_)
        view.session->video_latency_->RecordFrameWake(queued_ms);
    PresentPendingVideoFrame();
  });
  std::atomic_store_explicit(&video_frame_wakeup_,
      std::make_shared<const std::function<void()>>(
          ui_->video_scheduler.Notifier()), std::memory_order_release);
#elif !defined(__OHOS__)
  // Windows/Linux have no display-link equivalent, so a decoded frame used to
  // wait for the next fallback timer tick (up to a full 60 Hz interval) before
  // it was submitted. Wake the event loop directly and keep the timer only as
  // a safety net.
  std::atomic_store_explicit(&video_frame_wakeup_,
      std::make_shared<const std::function<void()>>(
          [this] { RequestVideoPresent(); }), std::memory_order_release);
#endif
#if _WIN32
  ui_->main->set_custom_titlebar(true);
#elif (defined(__linux__) && !defined(__OHOS__))
  ui_->main->set_custom_titlebar(use_x11_custom_titlebar_);
  ui_->main->set_wayland_titlebar(use_xwayland_gui_);
  // Set this only at startup so dismissing the notice lasts until exit.
  ui_->main->set_wayland_notice_open(is_wayland_session);
#endif
  ui_->main->set_recent_connections(ui_->recent_model);
  if (!ui_->gallery.Load(config_center_->GetDeskHubWorkspace()))
    LOG_WARN("Could not load DeskHub workspace");
  ui_->gallery.stream_settings = config_center_->GetDeskHubStreamSettings();
  ui_->wall->set_gallery_tiles(ui_->gallery_model);
  ui_->wall->set_gallery_selected_devices(ui_->gallery_selected_model);
  ui_->wall->set_gallery_network_devices(ui_->gallery_network_model);
  ui_->wall->set_gallery_mode(true);
  ui_->wall->set_custom_titlebar(ui_->main->get_custom_titlebar());
  ui_->wall->set_wayland_titlebar(ui_->main->get_wayland_titlebar());
  // The first DeskHub window is 960 x 720 logical pixels including its titlebar.
  // Custom titlebars are part of the Slint client; AppKit's titlebar is not.
  auto default_gallery_size =
      slint::LogicalSize(slint::Size<float>{960.0f, 720.0f});
#if defined(__APPLE__)
  default_gallery_size.height -= MainWindowInitialPositionYOffset();
#endif
  ui_->gallery_window.wall_size = default_gallery_size;
  try {
    const auto saved = nlohmann::json::parse(config_center_->GetWindowLayout());
    if (saved.is_object()) {
#if !defined(_WIN32)
      const float scale = std::max(ui_->main->window().scale_factor(), 1.0f);
      ui_->loaded_window_scale[0] = ui_->loaded_window_scale[1] = scale;
#endif
      const int width = std::clamp(
          saved.value("width", int(default_gallery_size.width)),
          int(ui_->wall->get_minimum_window_width()), 7680);
      const int height = std::clamp(
          saved.value("height", int(default_gallery_size.height)),
          int(ui_->wall->get_minimum_window_height()), 4320);
      ui_->gallery_window.wall_size =
          slint::LogicalSize(slint::Size<float>{float(width), float(height)});
      ui_->gallery_window.wall_fullscreen = saved.value("fullscreen", false);
      ui_->gallery_window.wall_maximized = saved.value("maximized", false);
#if defined(__APPLE__)
      // Older state used Slint's cached zoom flag, which could misclassify the
      // fixed-size connection window as maximized. Keep its geometry/fullscreen
      // state, but only trust the maximized flag written by the native check.
      if (saved.value("version", 1) < 2)
        ui_->gallery_window.wall_maximized = false;
#endif
#if defined(_WIN32)
      ui_->gallery_window.wall_position =
          LoadWindowsWindowPosition(saved, "wall_x", "wall_y");
      ui_->connection_window.connection_position =
          LoadWindowsWindowPosition(saved, "connection_x", "connection_y");
#else
      if (saved.contains("wall_x"))
        ui_->gallery_window.wall_position =
            slint::PhysicalPosition(slint::Point<int32_t>{
                int(saved.at("wall_x").get<float>() * scale),
                int(saved.at("wall_y").get<float>() * scale)});
      if (saved.contains("connection_x"))
        ui_->connection_window.connection_position =
            slint::PhysicalPosition(slint::Point<int32_t>{
                int(saved.at("connection_x").get<float>() * scale),
                int(saved.at("connection_y").get<float>() * scale)});
#endif
      const float tile_width = saved.value("tile_width", 216.0f);
      if (std::isfinite(tile_width))
        // The rendered grid constrains the restored width to available space.
        ui_->wall->set_gallery_tile_width(std::max(tile_width, 184.0f));
      const float focus_rail_height = saved.value("focus_rail_height", 70.875f);
      if (std::isfinite(focus_rail_height))
        ui_->wall->set_gallery_focus_rail_height(std::max(focus_rail_height, 54.0f));
      ui_->connection_window.BeginRestore();
    }
  } catch (...) {
    LOG_WARN("Could not restore DeskHub window state");
  }
  ResetSettingsUi();
  ResetSettingsUi(true);
  ui_->main->set_controllers(ui_->controller_model);
  ui_->main->on_controller_selected([this](int index) {
    if (index >= 0 && index < static_cast<int>(ui_->controller_ids.size()))
      selected_server_remote_id_ = ui_->controller_ids[index];
  });
  ui_->main->on_send_controller_file([this](slint::SharedString id) {
    OpenFileManager(std::string(id));
  });
  ui_->main->on_disconnect_controller([this](slint::SharedString id) {
    CloseServerController(std::string(id));
  });
  ui_->main->on_disconnect_all_controllers([this] {
    const auto ids = ui_->controller_ids;
    for (const auto& id : ids) CloseServerController(id);
  });
  ui_->main->on_decide_settings_sync([this](bool allow) { DecideSettingsSync(allow); });
  BindMainCallbacks();
  BindMainCallbacks(true);
#ifndef __OHOS__
  ui_->update_check.emplace(
      CROSSDESK_VERSION, *config_center_, path_manager_->GetCachePath(),
      ui_->main, ui_->wall,
      [this](const std::string& url) { return OpenUrl(url); },
      [this](const std::filesystem::path& asset_path,
             updates::UpdateAssetKind kind, const std::string& target_tag,
             std::string* error_out) {
        return BeginUpdateInstallRestart(asset_path, static_cast<int>(kind),
                                         target_tag, error_out);
      });
#endif
  InitializeSystemTray();
  UpdateLocalization();
  SyncMainWindow();
}

void GuiApplication::ShowMainWindow(const std::string& activation_token) {
#if !defined(__linux__) || defined(__OHOS__)
  (void)activation_token;
#endif
  if (!ui_) {
    return;
  }
  ui_->main->show();
  ui_->main->window().set_minimized(false);
#if _WIN32
  const HWND window = ui_->main->window().win32_hwnd();
  ConfigureWindowsWindowIcons(window);
  ShowWindow(window, IsIconic(window) ? SW_RESTORE : SW_SHOW);
  SetForegroundWindow(window);
#endif
#if defined(__APPLE__)
  ConfigureMainWindowChrome(ui_->main->window().appkit_view());
  MacActivateWindow(ui_->main->window().appkit_view());
  // A window restored from the tray may only obtain its NSWindow after the
  // callback returns, so let the regular UI tick configure it.
  ui_->main_native_titlebar_attempts = 30;
#elif defined(__linux__) && !defined(__OHOS__)
  // Mapping/unminimizing through Slint is asynchronous. Retry native lookup
  // after the window manager has updated its client list and geometry.
  ui_->main_activation_attempts = 30;
  ui_->main_activation_token = activation_token;
#endif
}

void GuiApplication::InitializeSystemTray() {
#if defined(_WIN32) || defined(__APPLE__) || defined(__linux__)
  if (!ui_) {
    return;
  }
  auto show_window = [this] { ShowMainWindow(); };
  auto hide_window = [this] {
    if (ui_) {
      ui_->main->hide();
    }
  };
  auto open_settings = [this, show_window] {
    if (!ui_) {
      return;
    }
    show_window();
    ui_->main->set_settings_open(true);
  };
  auto exit_app = [this] {
    exit_ = true;
  };
#if _WIN32
  ui_->tray = std::make_unique<WinTray>(
      std::move(show_window), std::move(hide_window),
      std::move(open_settings), std::move(exit_app), LoadSlintTrayIcon(),
      platform::kMachineAppNameWide, localization_language_index_);
#elif defined(__APPLE__)
  ui_->tray = std::make_unique<MacTray>(
      std::move(show_window), std::move(hide_window), std::move(open_settings),
      std::move(exit_app), platform::kMachineAppName, localization_language_index_);
#elif defined(__OHOS__)
  ui_->tray = std::make_unique<HarmonyTray>(
      std::move(show_window), std::move(hide_window), std::move(open_settings),
      std::move(exit_app), platform::kMachineAppName, localization_language_index_);
#elif (defined(__linux__) && !defined(__OHOS__))
  ui_->tray = std::make_unique<LinuxTray>(
      std::move(show_window), std::move(hide_window),
      std::move(open_settings), std::move(exit_app), platform::kMachineAppName,
      localization_language_index_);
#endif
#endif
}

bool GuiApplication::MinimizeMainWindowToTray() {
  if (!ui_) {
    return false;
  }
#if defined(_WIN32) || defined(__APPLE__) || defined(__linux__)
  return ui_->tray && ui_->tray->MinimizeToTray();
#else
  return false;
#endif
}

void GuiApplication::ResetSettingsUi(bool gallery_window) {
  if (!ui_) {
    return;
  }
  auto& main = ui_->Window(gallery_window);
  main->set_language_index(language_button_value_);
  main->set_codec_index(video_encode_format_button_value_);
  main->set_ip_direct_enabled_draft(config_center_->IsIpDirectEnabled());
  main->set_settings_save_error("");
  try {
    bool listen_all = true;
    if (lan_) {
      listen_all = lan_->identity().listen_all();
    } else {
      const auto directory = path_manager_->GetConfigPath() / "lan";
      if (std::filesystem::exists(directory / "identity.json")) {
        lan::Identity identity(directory);
        identity.Load();
        listen_all = identity.listen_all();
      }
    }
    main->set_lan_listen_all(listen_all);
    main->set_lan_listen_all_draft(listen_all);
  } catch (const std::exception& error) {
    main->set_settings_save_error(
        main->global<ui::LanStrings>().invoke_error_message(UiText(error.what())));
  }
  const auto preferences = config_center_->GetDesktopPreferences();
  main->set_prefer_fast_lan(preferences.prefer_fast_lan_route);
  main->set_discover_paired_shortcuts(preferences.discover_paired_shortcuts);
  main->set_show_network_overlay(preferences.show_network_overlay);
  main->set_silent_autostart(preferences.silent_autostart);
  main->set_automatic_update_checks(config_center_->AutomaticUpdateChecks());
#ifndef __OHOS__
  const auto configured_update_channel = config_center_->GetUpdateChannel();
  const int update_channel_index = configured_update_channel
      ? (*configured_update_channel == ConfigCenter::UPDATE_CHANNEL::BETA ? 1 : 0)
      : (updates::DefaultUpdateChannel(CROSSDESK_VERSION) ==
                 updates::UpdateChannel::beta
             ? 1
             : 0);
  main->set_update_channel_index(update_channel_index);
#endif
#if defined(__OHOS__)
  main->set_silent_autostart_available(false);
#endif
  main->set_auto_gap(preferences.gap_compensation);
  main->set_turn_mode_index(static_cast<int>(preferences.turn_mode));
  main->set_default_cursor_index(preferences.default_cursor_mode);
  std::vector<int> caps{0};
  for (const auto& tier : config_center_->GetBitrateTiers()) {
    if (std::find(caps.begin(), caps.end(), tier.mbps) == caps.end()) caps.push_back(tier.mbps);
  }
  auto selected = std::find(caps.begin(), caps.end(), preferences.default_bitrate_mbps);
  const auto cap_index = static_cast<int>(selected - caps.begin());
  if (selected == caps.end()) caps.push_back(preferences.default_bitrate_mbps);
  std::vector<slint::SharedString> cap_labels;
  cap_labels.reserve(caps.size());
  for (int cap : caps) {
    cap_labels.emplace_back(cap ? std::to_string(cap) + " Mbps" : localization::Literal("自动", localization_language_index_));
  }
  main->set_default_bitrate_values(std::make_shared<slint::VectorModel<int>>(std::move(caps)));
  main->set_default_bitrate_options(std::make_shared<slint::VectorModel<slint::SharedString>>(std::move(cap_labels)));
  main->set_default_bitrate_index(cap_index);
  main->set_self_hosted_enabled(enable_self_hosted_);
#ifdef _WIN32
  // The machine setting can also be changed by the CLI or another admin.
  enable_autostart_ = config_center_->IsEnableAutostart();
#endif
  main->set_autostart_enabled(enable_autostart_);
#if defined(__OHOS__)
  main->set_autostart_system_managed(true);
#endif
  main->set_daemon_enabled(enable_daemon_);
  main->set_save_remote_previews(config_center_->IsSaveRemotePreviews());
  main->set_desktop_realtime_rate_control(config_center_->IsDesktopRealtimeRateControlEnabled());
  main->set_pause_video_when_minimized(config_center_->IsPauseVideoWhenMinimized());
  main->set_privacy_on_connect_enabled(
      config_center_->IsEnablePrivacyScreen());
  main->set_privacy_local_unlock_allowed(config_center_->IsPrivacyLocalUnlockAllowed());
  main->set_host_file_transfer_allowed(config_center_->HostFileTransferAllowed());
  std::array<char, 7> cover_color_text{};
  std::snprintf(cover_color_text.data(), cover_color_text.size(), "%06X",
                static_cast<unsigned>(config_center_->GetPrivacyCoverColorRgb()));
  main->set_privacy_cover_color_rgb(UiText(cover_color_text.data()));
  main->set_privacy_cover_image_path(
      UiText(config_center_->GetPrivacyCoverImagePath()));
#if defined(_WIN32) || defined(__APPLE__)
  main->set_privacy_black_screen_available(true);
  main->set_privacy_black_screen(config_center_->IsPrivacyBlackScreen());
  // The selector mirrors the resolved cover — the style enum is authoritative
  // once non-default, the legacy black-screen boolean otherwise.
  main->set_privacy_cover_index(static_cast<int>(ResolvePrivacyCoverStyle(
      config_center_->GetPrivacyCoverStyle(), config_center_->IsPrivacyBlackScreen())));
#endif
  main->set_trusted_devices_only(config_center_->IsTrustedDevicesOnly());
  std::optional<bool> assistance = config_center_->IsRemoteAssistAllowed();
#ifdef _WIN32
  if (managed_host_frontend_) assistance = mirrored_assistance_.load();
#endif
  main->set_remote_assist_available(assistance.has_value());
  main->set_allow_remote_assist(assistance.value_or(false));
  main->set_same_account_control_available(CanConfigureSameAccountControl());
  main->set_allow_same_account_control(config_center_->AllowSameAccountControl());
#if defined(_WIN32) || defined(__APPLE__) || (defined(__linux__) && !defined(__OHOS__))
  main->set_privacy_setting_available(true);
#else
  main->set_privacy_setting_available(false);
#endif
#if defined(__OHOS__)
  // The sandbox default is not the system desktop. Show the actual receive
  // location until a public directory has been selected and authorized.
  main->set_file_save_path(UiText(file_transfer_save_path_buf_[0]
      ? std::string(file_transfer_save_path_buf_)
      : FileReceiver().OutputDir().string()));
#else
  main->set_file_save_path(file_transfer_save_path_buf_);
#endif
  main->set_server_host(signal_server_ip_self_);
  main->set_server_port(signal_server_port_self_);
  main->set_self_host_settings_error("");
  const auto wall_settings = config_center_->GetDeskHubStreamSettings();
  main->set_gallery_resolution_index(wall_settings.resolution);
  main->set_gallery_frame_rate_index(wall_settings.FrameRateIndex());
  main->set_gallery_resolution_draft(wall_settings.resolution);
  main->set_gallery_frame_rate_draft(wall_settings.FrameRateIndex());
  main->set_gallery_bandwidth_index(wall_settings.BandwidthIndex());
  main->set_gallery_bandwidth_draft(wall_settings.BandwidthIndex());
  main->set_gallery_settings_error("");
  SyncNetworkOverlayPresetsUi(gallery_window);
}

void GuiApplication::BindMainCallbacks(bool gallery_window) {
  auto* main = ui_->Window(gallery_window).operator->();
  main->set_access_password_min_length(static_cast<int>(access_password::kMinLength));
  main->set_access_password_max_length(static_cast<int>(access_password::kMaxLength));
  main->on_gallery_pointer([this](slint::PointerEventButton button,
                                 slint::PointerEventKind kind, float x,
                                 float y) {
    if (!ui_->gallery_control_id.empty() && !ui_->gallery_transition.Active())
      SendPointerInput(static_cast<int>(button), static_cast<int>(kind), x, y);
  });
  main->on_gallery_scroll([this](float dx, float dy, float x, float y) {
    if (!ui_->gallery_control_id.empty() && !ui_->gallery_transition.Active())
      SendScrollInput(dx, dy, x, y);
  });
  main->on_gallery_key([this](slint::SharedString text, bool pressed,
                             bool ctrl, bool alt, bool shift, bool meta) {
    if (!ui_->gallery_control_id.empty() && !ui_->gallery_transition.Active())
      SendKeyInput(std::string(text), pressed, ctrl, alt, shift, meta);
  });
  main->on_open_gallery([this] { ShowGalleryWindow(); });
  main->on_connection_mode_changed([this, main](bool lan_mode) {
    const auto mode = lan_mode ? ConfigCenter::CONNECTION_MODE::DIRECT_IP
                               : ConfigCenter::CONNECTION_MODE::DEVICE_ID;
    if (config_center_->SetConnectionMode(mode) != 0) {
      LOG_WARN("Could not save connection mode preference");
      main->set_offline_warning(UiText(
          localization::Literal("无法保存连接模式，下次启动可能不会恢复当前模式。", localization_language_index_)));
    }
  });
  main->on_toggle_gallery_fullscreen(
      [this] { ToggleGalleryFullscreen(); });
  main->on_gallery_action(
      [this, main](slint::SharedString action, slint::SharedString value) {
        GalleryAction(std::string(action), std::string(value),
                      main->get_gallery_mode());
      });
  main->on_gallery_swap([this, main](slint::SharedString source,
                                     slint::SharedString target) {
    if (!main->get_gallery_mode()) return true;
    auto updated = ui_->gallery;
    if (!updated.SwapPositions(std::string(source), std::string(target),
                               ui_->gallery_ids))
      return true;
    if (!updated.Save(*config_center_)) return false;
    ui_->gallery = std::move(updated);
    ui_->gallery_synced = {};
    SyncGallery();
    return true;
  });
  main->on_gallery_add_device(
      [this](slint::SharedString id, slint::SharedString password,
             slint::SharedString group, bool remember) {
        return AddGalleryDevice(std::string(id), std::string(password),
                                std::string(group), remember);
      });
  main->on_gallery_import_recent([this](slint::SharedString group) {
    return ImportGalleryRecent(std::string(group));
  });
  main->on_device_group_action(
      [this, main](slint::SharedString action, slint::SharedString value) {
        DeviceGroupAction(std::string(action), std::string(value),
                          main->get_gallery_mode());
      });
  main->on_device_group_save([this, main](slint::SharedString group) {
    return SaveDeviceGroups(std::string(group), main->get_gallery_mode());
  });
  main->on_recent_group_selected([this](int index) {
    if (index == 1) ui_->recent_group_filter = "";
    else if (index >= 2 && index - 2 < int(ui_->recent_filter_groups.size()))
      ui_->recent_group_filter = ui_->recent_filter_groups[index - 2];
    else ui_->recent_group_filter.reset();
    SyncMainWindow();
  });
  main->window().on_close_requested([this, main] {
    // Closing DeskHub disconnects its remote sessions. The connection window
    // still minimizes to the tray without terminating the application.
    if (main->get_gallery_mode()) CloseGalleryWindow();
    else MinimizeMainWindowToTray();
    return slint::CloseRequestResponse::HideWindow;
  });
  main->on_main_title_drag([this, main](int phase, float x, float y) {
    if (ui_) {
      DragWindow(ui_->Window(main->get_gallery_mode()), phase, x, y,
                 main->get_gallery_mode() ? ui_->gallery_drag : ui_->main_drag);
    }
  });
  main->on_minimize_main_window([this, main] {
    if (ui_) {
      main->window().set_minimized(true);
    }
  });
  main->on_close_main_window([this, main] {
    if (!ui_) {
      return;
    }
    if (main->get_gallery_mode()) CloseGalleryWindow();
    else MinimizeMainWindowToTray();
    main->hide();
  });
  main->on_copy_local_id([this] {
    if (!SDL_SetClipboardText(client_id_)) {
      LOG_WARN("Copy local id failed: {}", SDL_GetError());
      return false;
    }
    return true;
  });
  main->on_copy_local_password([this, main](bool lan) {
    void* window = nullptr;
#ifdef _WIN32
    window = main->window().win32_hwnd();
#endif
    if (lan) {
      return LanAvailable() && !lan_->password_pending() &&
          clipboard_.CopyPrivateText(lan_->access_password().c_str(), window);
    }
    {
      std::lock_guard lock(password_change_mutex_);
      if (password_change_pending_ || credential_recovery_in_progress_) return false;
    }
    const auto identity = settings_.ActiveIdentity();
    const auto password = credential_cache::PasswordPart(identity);
    return !password.empty() && clipboard_.CopyPrivateText(password.data(), window);
  });
  main->on_signal_reconnect_requested([this] {
    LOG_INFO("Signal reconnect requested from the status bar");
    if (ForceSignalReconnect() != 0) {
      LOG_WARN("Signal reconnect could not be started");
    }
  });
  main->on_toggle_password_visibility([this, main] {
    show_password_ = !show_password_;
    main->set_password_visible(show_password_);
  });
  main->on_reset_password([this, main](slint::SharedString value) {
    const std::string password(value);
    if (!main->get_lan_mode()) return RequestPasswordChange(password);
    if (!lan::ValidPassword(password)) return false;
    if (!LanAvailable()) return true;  // The initialization error is shown on the main view.
    try {
      lan_error_.clear();
      lan_->SetPassword(password);
      main->set_lan_password_pending(lan_->password_pending());
    } catch (const std::exception& error) {
      lan_error_ = error.what();
    }
    return true;
  });
  main->on_refresh_password([this] {
    const auto password = GenerateRandomPassword(credential_cache::PasswordPart(settings_.ActiveIdentity()));
    if (!password) {
      LOG_ERROR("Could not generate a random password");
      offline_warning_text_ = localization::failed[localization_language_index_];
      show_offline_warning_window_ = true;
      return;
    }
    RequestPasswordChange(*password);
  });
  main->on_lan_select_address([this, main](slint::SharedString address) {
    if (!LanAvailable()) {
      main->set_lan_endpoint_error(UiText(lan_error_.empty() ? "Busy" : lan_error_));
      return false;
    }
    try {
      lan_->identity().SelectAddress(std::string(address));
      const auto port =
          UiText(std::to_string(lan_->PortFor(std::string(address))));
      main->set_lan_listener_ip(address);
      main->set_lan_listener_ipv6(std::string(address).find(':') !=
                                  std::string::npos);
      main->set_lan_listener_port(port);
      main->set_lan_local_port(port);
      main->set_lan_port_dirty(false);
      main->set_lan_endpoint_error("");
      return true;
    } catch (const std::exception& error) {
      main->set_lan_endpoint_error(UiText(error.what()));
      return false;
    }
  });
  main->on_lan_configure([this, main](slint::SharedString address,
                                      slint::SharedString port) {
    if (!LanAvailable()) {
      main->set_lan_endpoint_error(UiText(lan_error_.empty() ? "Busy" : lan_error_));
      return false;
    }
    try {
      const auto port_number = lan::ParsePort(std::string(port));
      lan_->Configure(std::string(address), port_number);
      const auto normalized_port = UiText(std::to_string(port_number));
      main->set_lan_listener_ip(address);
      main->set_lan_listener_ipv6(std::string(address).find(':') !=
                                  std::string::npos);
      main->set_lan_listener_port(normalized_port);
      main->set_lan_local_port(normalized_port);
      main->set_lan_port_dirty(false);
      lan_error_.clear();
      main->set_lan_endpoint_error("");
      return true;
    } catch (const std::exception& error) {
      main->set_lan_endpoint_error(UiText(error.what()));
      return false;
    }
  });
  main->on_lan_reset_password([this] {
    if (LanAvailable()) {
      lan_error_.clear();
      lan_->ResetPassword();
    }
  });
  main->on_lan_copy_text([this](slint::SharedString value) {
    if (!SDL_SetClipboardText(std::string(value).c_str())) {
      lan_error_ = "Cannot copy text";
      return false;
    }
    return true;
  });
  main->on_lan_prepare_connect([this, main](slint::SharedString endpoint,
                                           slint::SharedString saved_device_id,
                                           bool use_saved_password) {
    // The dialog is being reopened: it owns no previous attempt until submit.
    connection_dialog_target_.clear();
    try {
      const auto [address, port] = lan::ParseEndpoint(Trim(std::string(endpoint)), 52888);
      if (!LanAvailable()) return UiText(lan_error_.empty() ? "Busy" : lan_error_);
      main->set_lan_remote_address(UiText(address));
      main->set_lan_remote_port(UiText(std::to_string(port)));
      main->set_lan_retry_after(lan_->RetryAfter(address, port));
      // History is newest first. Match both address and port, and only use
      // the latest matching record when an endpoint has been reused.
      if (use_saved_password) {
        for (const auto& [_, recent] : recent_connections_) {
          if (recent.auto_paired || recent.lan.device_id.empty() || recent.lan.address != address ||
              recent.lan.port != port || (!saved_device_id.empty() &&
              recent.lan.device_id != std::string_view(saved_device_id))) continue;
          if (recent.remember_password && lan::ValidPassword(recent.password)) {
            main->set_lan_access_password(UiText(recent.password));
            main->set_lan_remember_password(true);
          }
          break;
        }
      }
      lan_error_.clear();
      main->set_lan_message("");
      return slint::SharedString{};
    } catch (const std::exception& error) {
      return UiText(error.what());
    }
  });
  main->on_lan_cancel_connect([this, main] {
    if (lan_ && lan_connecting_) lan_->Close(lan_connecting_);
    lan_connecting_.reset();
    // A failed attempt is already closing, so close only what the manager
    // still tracks, then erase the session record and any deferred reconnect.
    // Before the first submit there is no attempt to tear down.
    const bool attempt_active =
        !lan_error_.empty() || !connection_dialog_target_.empty();
    const std::string target =
        attempt_active ? connection_dialog_target_ : std::string{};
    if (target.rfind("lan/", 0) == 0 && FindRemoteSession(target))
      DisconnectSession(target);
    else
      CancelPendingConnection(target);
    connection_dialog_target_.clear();
    ui_->lan_attempt_view_only = false;
    lan_view_only_pending_ = false;
    lan_error_.clear();
    main->set_lan_connecting(false);
    main->set_lan_retry_after(0);
    main->set_lan_message("");
  });
  main->on_lan_connect([this, main](slint::SharedString address,
                              slint::SharedString port,
                              slint::SharedString password, bool remember,
                              slint::SharedString saved_device_id) {
    // A retry starts from the failed session's record. Tear it down before
    // creating the replacement so repeated clicks cannot stack sessions.
    bool view_only = lan_view_only_pending_ || ui_->lan_attempt_view_only;
    if (!lan_connecting_ && connection_dialog_target_.rfind("lan/", 0) == 0) {
      const auto previous = FindRemoteSession(connection_dialog_target_);
      if (previous && previous->lan_session_ &&
          previous->connection_status_ !=
              MiniRtcConnectionStatus::MiniRtcConnectionConnected) {
        view_only = view_only || previous->view_only_locked_.load();
        DisconnectSession(previous->remote_id_);
      }
    }
    ui_->lan_attempt_view_only = view_only;
    // ConnectLan consumes this one-shot flag; re-arm it for the retry so the
    // replacement session keeps the launch-time view-only lock.
    if (view_only) lan_view_only_pending_ = true;
    try {
      ConnectLan(std::string(address), lan::ParsePort(std::string(port)),
                 std::string(password), remember, std::string_view(saved_device_id));
    } catch (const std::exception& error) {
      lan_error_ = error.what();
    }
    if (lan_connecting_) SampleSessionDisplayRefresh(lan_connecting_->key);
    main->set_lan_connecting(lan_connecting_ != nullptr);
    main->set_lan_message(UiText(lan_error_));
  });
  main->on_connect_requested(
      [this](slint::SharedString id) { ConnectFromUi(std::string(id)); });
  main->on_format_remote_id([](slint::SharedString value) {
    return UiText(FormatRemotePeerIdInput(std::string_view(value)));
  });
  main->on_recent_connect(
      [this](slint::SharedString id) { ConnectFromUi(std::string(id)); });
  main->on_recent_disconnect([this](slint::SharedString id) {
    const std::string remote_id(id);
    if (auto props = FindRemoteSession(remote_id);
        props && props->connection_status_ == MiniRtcConnectionStatus::MiniRtcConnectionConnected &&
        !props->closing_) {
      DisconnectSession(props->remote_id_);
      SyncMainWindow();
    }
  });
  main->on_recent_edit_alias(
      [this](slint::SharedString id, slint::SharedString alias) {
        const std::string remote_id(id);
        const std::string trimmed = Trim(std::string(alias));
        if (config_center_->SetRecentConnectionAlias(remote_id, trimmed) != 0) {
          LOG_WARN("Could not save recent device alias");
          return;
        }
        reload_recent_connections_ = true;
        ui_->gallery_synced = {};
      });
  main->on_recent_delete([this](slint::SharedString id) {
    const std::string remote_id(id);
    const auto connection = std::find_if(
        recent_connections_.begin(), recent_connections_.end(),
        [&](const auto& entry) { return entry.second.remote_id == remote_id; });
    if (connection != recent_connections_.end()) {
      NotePairedContactRemoved(remote_id);
      thumbnail_->DeleteThumbnail(connection->first);
      if (config_center_->SetRecentConnectionAlias(remote_id, {}) != 0)
        LOG_WARN("Could not remove recent device alias");
      reload_recent_connections_ = true;
    }
  });
  main->on_wake_device([this, main](slint::SharedString id) {
    const std::string remote_id(id);
    const int language = localization::detail::ClampLanguageIndex(
        localization_language_index_);
    const auto connection = std::find_if(
        recent_connections_.begin(), recent_connections_.end(),
        [&](const auto& entry) { return entry.second.remote_id == remote_id; });
    const auto fail = [&](const char* key) {
      main->set_wake_notice(UiText(localization::Literal(key, language)));
      main->set_wake_notice_error(true);
    };
    if (connection == recent_connections_.end() ||
        connection->second.wake_mac_address.empty()) {
      fail("唤醒包发送失败");
      return;
    }
    const auto mac =
        lan::ParseMacAddress(connection->second.wake_mac_address);
    if (!mac) {
      fail("MAC 地址无效");
      return;
    }
    std::string error;
    // A directed broadcast needs the target subnet, which a sleeping host
    // cannot advertise; the default fan-out reaches every local segment.
    if (!lan::SendMagicPacket(*mac, {}, 9, &error)) {
      fail("唤醒包发送失败");
      return;
    }
    // Delivery is link-local: sent means on the wire, never already awake.
    main->set_wake_notice(UiText(localization::Literal(
        "唤醒包已发送；设备上线后即可连接", language)));
    main->set_wake_notice_error(false);
  });
  main->on_browse_save_path([this, main] {
    const char* folder = tinyfd_selectFolderDialog(
        localization::file_transfer_save_path[localization_language_index_]
            .c_str(),
        file_transfer_save_path_buf_[0] ? file_transfer_save_path_buf_
                                        : nullptr);
    if (folder) {
      main->set_file_save_path(folder);
    }
  });
  main->on_browse_privacy_cover_image([this, main] {
    OpenFileDialog(
        std::string(localization::privacy_cover_image[localization_language_index_]),
        [main](std::string path) {
          if (!path.empty()) main->set_privacy_cover_image_path(UiText(path));
        });
  });
  main->on_import_preferences([this, gallery_window] { TransferPortablePreferences(true, gallery_window); });
  main->on_export_preferences([this, gallery_window] { TransferPortablePreferences(false, gallery_window); });
  BindTrustedDeviceCallbacks(gallery_window);
  BindAccountCallbacks(gallery_window);
  main->on_save_settings([this, main] {
    return SaveSettingsFromUi(main->get_gallery_mode());
  });
  main->on_cancel_settings([this, main] {
    ResetSettingsUi(main->get_gallery_mode());
  });
  main->on_select_update_channel([main](int index) {
    if (index >= 0 && index <= 1) main->set_update_channel_index(index);
  });
#if defined(__OHOS__)
  main->on_refresh_autostart_status([] { RefreshHarmonyAutostartStatus(); });
#endif
  main->on_save_self_hosted_settings([this, main] {
    // Stage the endpoint until the surrounding settings dialog is confirmed.
    return ValidateSelfHostedSettingsFromUi(main->get_gallery_mode());
  });
  main->on_cancel_self_hosted_settings([this, main] {
    main->set_self_host_settings_error("");
    const std::string host = config_center_->GetSignalServerHost();
    main->set_server_host(UiText(host));
    const int signal_port = config_center_->GetSignalServerPort();
    main->set_server_port(signal_port > 0
                                   ? UiText(std::to_string(signal_port))
                                   : slint::SharedString{});
  });
  about::Populate(ui_->Window(gallery_window));
  main->on_open_about_link([this](slint::SharedString url) {
    const std::string link(url);
    if (link.starts_with("https://")) OpenUrl(link);
  });
  main->on_export_diagnostic_logs([this] { ExportDiagnosticLogs(); });
  main->on_connection_cancel([this] {
    // Cancel owns both the live attempt and any deferred reconnect queued for
    // the same target. DisconnectSession also clears the gallery batch op.
    const std::string target = !ui_->connection_dialog_remote_id.empty()
        ? ui_->connection_dialog_remote_id
        : connection_dialog_target_;
    if (!target.empty()) DisconnectSession(target);
    CancelPendingConnection(target);
    connection_dialog_target_.clear();
    ui_->connection_dialog_remote_id.clear();
    ui_->gallery_auth_id.clear();
    ui_->connection_password_initialized = false;
    re_enter_remote_id_ = true;
    show_connection_status_window_ = false;
    for (const auto& window : {ui_->main, ui_->wall}) {
      window->set_connection_pending(false);
      window->set_connection_dialog_open(false);
      window->set_connection_status_text("");
      window->set_connection_password_required(false);
      window->set_connection_validating(false);
      window->set_connection_retrying(false);
      window->set_connection_retry_after(0);
      window->set_connection_password("");
      window->set_connection_remember_password(false);
    }
  });
  main->on_connection_retry([this] {
    const std::string target = !ui_->connection_dialog_remote_id.empty()
        ? ui_->connection_dialog_remote_id
        : connection_dialog_target_;
    auto props = FindRemoteSession(target);
    if (!props) return;
    // LAN mode retries through the endpoint dialog, which owns its validated
    // address, port and saved device id.
    if (props->lan_session_) return;
    const std::string password = props->remote_password_;
    const bool remember = props->remember_password_;
    const bool background = props->wall_managed_.load();
    if (props->closing_) {
      bool attempt_active =
          session_cleanup_tasks_.count(target) != 0 ||
          pending_reconnects_.count(target) != 0;
      if (!attempt_active) {
        std::lock_guard lock(pending_presence_probe_mutex_);
        attempt_active = pending_presence_probe_ &&
            pending_presence_remote_id_ == target;
      }
      // The first Retry already queued teardown or a probe; ignore duplicates
      // instead of attaching a second attempt to the closing record.
      if (attempt_active) return;
      // A probe that ended offline leaves the closed record behind without
      // owning an attempt. Drop it so this retry can start a fresh session.
      CancelPendingConnection(target);
      ResetRemoteSessionResources(props);
      {
        std::unique_lock lock(remote_sessions_mutex_);
        if (const auto found = remote_sessions_.find(target);
            found != remote_sessions_.end() && found->second == props)
          remote_sessions_.erase(found);
      }
    }
    // A record with no peer never reached the transport (presence offline,
    // timeout, send failure, create-peer failure). Retry it through a fresh
    // presence check so an offline host still reports offline instead of
    // opening a doomed transport session. Live peers retry directly.
    const bool bypass_presence_check = props->peer_ != nullptr;
    if (!bypass_presence_check) {
      std::lock_guard lock(pending_presence_probe_mutex_);
      if (pending_presence_probe_ && pending_presence_remote_id_ == target)
        return;
    }
    show_connection_status_window_ = true;
    ConnectTo(props->remote_id_, password.c_str(), remember,
              bypass_presence_check, background);
    if (!background) SampleSessionDisplayRefresh(props->remote_id_);
  });
  main->on_connection_submit_password([this](slint::SharedString value,
                                             bool remember) {
    const auto props = FindRemoteSession(ui_->connection_dialog_remote_id);
    const std::string_view password(value);
    if (!props || password.empty() || password.size() > access_password::kMaxLength ||
        password.find('\0') != std::string_view::npos) return;
    if (!props->connection_auth_.Begin(password)) return;
    std::memset(props->remote_password_, 0, sizeof(props->remote_password_));
    std::memcpy(props->remote_password_, password.data(), password.size());
    props->remember_password_ = remember;
    props->rejoin_ = true;
    need_to_rejoin_ = true;
  });
  main->on_open_permissions([this, main] {
#ifdef __APPLE__
    mac_permission_dialog_dismissed_ = false;
    mac_permission_dialog_requested_ = true;
    if (config_center_->SetMacPermissionPromptDismissed(false) != 0)
      LOG_WARN("Could not persist macOS permission prompt state");
    show_request_permission_window_ = true;
    if (main->get_gallery_mode()) ShowMainWindow();
#endif
  });
  main->on_dismiss_permissions([this] {
#ifdef __APPLE__
    mac_permission_dialog_dismissed_ = true;
    mac_permission_dialog_requested_ = false;
    if (config_center_->SetMacPermissionPromptDismissed(true) != 0)
      LOG_WARN("Could not persist macOS permission prompt dismissal");
    show_request_permission_window_ = false;
#endif
  });
  main->on_retry_permission_migration([this] {
#ifdef __APPLE__
    StartMacPermissionMigration(true);
#endif
  });
  main->on_request_screen_recording_permission([this] {
#ifdef __APPLE__
    OpenScreenRecordingPreferences();
    mac_screen_recording_permission_requested_ = true;
    RefreshMacPermissionStatus(true);
#endif
  });
  main->on_request_accessibility_permission([this] {
#ifdef __APPLE__
    OpenAccessibilityPreferences();
    mac_accessibility_permission_requested_ = true;
    RefreshMacPermissionStatus(true);
#endif
  });
  main->on_open_portable_service([this] {
#if _WIN32 && CROSSDESK_PORTABLE
    if (portable_service_install_state_.load(std::memory_order_acquire) ==
        PortableServiceInstallState::installing) return;
    JoinPortableWindowsServiceInstallThread();
    portable_service_prompt_checked_ = false;
    CheckPortableWindowsService();
    portable_service_install_state_.store(PortableServiceInstallState::idle,
                                          std::memory_order_release);
    // CheckPortableWindowsService leaves the dialog closed when the service
    // is already current. Keep the settings action useful for suppressed or
    // repair-required states without reopening a completed installation.
    if (!portable_service_installed_ && !portable_service_query_failed_) {
      show_portable_service_install_window_ = true;
      ShowMainWindow();
    }
#endif
  });
  main->on_install_portable_service([this, main] {
#if _WIN32 && CROSSDESK_PORTABLE
    portable_service_do_not_remind_ = false;
    main->set_portable_service_do_not_remind(false);
    if (main->get_gallery_mode()) ui_->main->show();
    StartPortableWindowsServiceInstall();
#endif
  });
  main->on_cancel_portable_service([this, main] {
#if _WIN32 && CROSSDESK_PORTABLE
    if (portable_service_install_state_.load(std::memory_order_acquire) ==
        PortableServiceInstallState::installing) {
      return;
    }
    portable_service_do_not_remind_ =
        main->get_portable_service_do_not_remind();
    if (portable_service_do_not_remind_ && !portable_service_needs_repair_) {
      if (config_center_->SetPortableServicePromptSuppressed(true) == 0) {
        portable_service_prompt_suppressed_ = true;
        show_portable_service_prompt_suppressed_window_ = true;
      } else {
        LOG_WARN("Could not persist portable service prompt suppression");
      }
    }
    show_portable_service_install_window_ = false;
#endif
  });
  main->on_acknowledge_portable_service([this] {
#if _WIN32 && CROSSDESK_PORTABLE
    show_portable_service_install_window_ = false;
    if (portable_service_install_state_.load(std::memory_order_acquire) ==
        PortableServiceInstallState::succeeded) {
      portable_service_installed_ = true;
    }
    JoinPortableWindowsServiceInstallThread();
#endif
  });
  main->on_acknowledge_portable_service_suppressed([this] {
#if _WIN32 && CROSSDESK_PORTABLE
    show_portable_service_prompt_suppressed_window_ = false;
#endif
  });
}

namespace {

// Send a video-settings change request to the host over the reliable control
// channel. frame_rate must already be the tier to negotiate (capability/display
// clamping is the caller's job). Returns true if the request was queued; the
// session state is updated to the requested value and marked pending. Shared by
// the user-initiated settings callback and the display-driven re-evaluation that
// drops an unavailable tier.
bool SendVideoSettingsRequest(gui_detail::RemoteSession& props, int quality,
                              int frame_rate, int preference,
                              bool adaptive_resolution) {
  if (!props.peer_ ||
      props.connection_status_.load() != MiniRtcConnectionStatus::MiniRtcConnectionConnected)
    return false;
  const uint8_t adaptive_wire = static_cast<uint8_t>(
      adaptive_resolution ? VideoAdaptiveResolutionMode::kEnabled
                          : VideoAdaptiveResolutionMode::kDisabled);
  const int effective_preference =
      EffectiveDegradationPreference(frame_rate, adaptive_wire);
  RemoteAction action{};
  action.type = ControlType::video_settings;
  action.vs = {quality, frame_rate, effective_preference, 0, false, adaptive_wire};
  if (!ValidVideoSettings(action.vs)) return false;
  std::lock_guard lock(props.video_settings_mutex_);
  if (!props.video_settings_supported_) return false;
  action.vs.request_id = props.video_settings_.request_id + 1;
  const auto message = action.to_json();
  if (MiniRtcSendReliableDataFrame(props.peer_, message.data(), message.size(),
                                   props.control_data_label_.c_str()) != 0)
    return false;
  props.video_settings_ = action.vs;
  props.video_settings_pending_ = true;
  props.video_settings_failed_ = false;
  props.video_settings_request_tick_ = SDL_GetTicks();
  return true;
}
}  // namespace

void GuiApplication::BindStreamCallbacks(StreamView& view) {
  view.window->on_begin_settings_sync([this, &view](bool push) {
    BeginStreamSettingsSync(view, push);
  });
  auto& stream = view.window;
  static const auto frame_rate_tiers = std::make_shared<slint::VectorModel<int>>(
      std::vector<int>(std::rbegin(kVideoFrameRateTiers), std::rend(kVideoFrameRateTiers)));
  stream->set_frame_rate_tiers(frame_rate_tiers);
#if defined(__APPLE__)
  stream->on_fullscreen_video_inset([&view](float width, float height) {
    return StreamWindowVideoTransitionInset(view.window->window().appkit_view(), width, height);
  });
#endif
  stream->on_place_control_pointer([&view](float x, float y) {
    return PlaceStreamControlPointer(view.window->window(), x, y);
  });
  stream->on_viewing_transform_changed([&view] { view.presenter.UpdateViewingTransform(); });
  view.cursor_preference = config_center_->GetDeviceCursorMode(view.session->device_preference_key_);
  stream->on_pointer_left_video([&view] {
    view.relative_pointer.Reset();
    // A leave ends the current relative-pointer anchor. Clear the timing
    // gates too, so a later re-entry starts a fresh resync window instead of
    // inheriting suppression from the previous hover session.
    view.last_relative_move_tick = 0;
    view.last_relative_resync_tick = 0;
  });
  stream->on_choose_cursor_mode([this, &view](int mode) {
    const auto& session = *view.session;
    if (!session.control_mouse_ || !view.window->get_cursor_mode_supported() || mode < 0 || mode > 2)
      return;
    const auto& key = session.device_preference_key_;
    view.cursor_save_failed = config_center_->SetDeviceCursorMode(key, mode) != 0;
    if (view.cursor_save_failed) return;
    for (auto& [_, other] : ui_->streams) {
      if (other.session->device_preference_key_ != key) continue;
      other.cursor_preference = mode;
      other.cursor_request = -1;
      other.cursor_save_failed = false;
    }
  });
  stream->on_toggle_gap_compensation([this, &view](bool enabled) {
    const bool saved = config_center_->SetVideoGapCompensation(enabled) == 0;
    view.window->set_gap_compensation_error(saved ? "" : "保存失败，请重试");
    if (saved) view.window->set_gap_compensation_enabled(enabled);
  });
  stream->set_mouse_sensitivity_percent(config_center_->GetMouseSensitivityPercent());
  stream->set_wheel_sensitivity_percent(
      config_center_->GetWheelSensitivityPercent(view.session->device_preference_key_));
  stream->on_copy_stats([&view] {
    auto& window = view.window;
    const auto text_of = [](const slint::SharedString& value) {
      return std::string(value);
    };
    std::string text = "Farlink 网络状态\n";
    text += "模式: " + text_of(window->get_stats_connection_mode()) + "\n";
    text += "连接 RTT: " + text_of(window->get_stats_connection_latency()) + "\n";
    text += "视频延时: " + text_of(window->get_stats_video_latency()) + "\n";
    text += "分辨率: " + text_of(window->get_stats_resolution()) + "\n";
    text += "帧率: " + text_of(window->get_stats_fps()) + "\n";
    text += "编码器: " + text_of(window->get_stats_encoder()) +
            " / 解码器: " + text_of(window->get_stats_decoder()) + "\n";
    text += std::string("加密: ") +
            (window->get_stats_encryption_enabled() ? "已启用" : "未启用") + "\n";
    text += "本端地址: " + text_of(window->get_stats_local_endpoint()) + "\n";
    text += "对端地址: " + text_of(window->get_stats_remote_endpoint()) + "\n";
    text += "卡顿次数: " + text_of(window->get_stats_freeze_count()) +
            " / 每分钟: " + text_of(window->get_stats_freezes_per_min()) + "\n";
    text += "最大间隔: " + text_of(window->get_stats_freeze_max()) +
            " / p95: " + text_of(window->get_stats_interval_p95()) + "\n";
    text += "视频抖动: " + text_of(window->get_stats_video_jitter()) +
            " / 音频抖动: " + text_of(window->get_stats_audio_jitter()) + "\n";
    text += "解码: " + text_of(window->get_stats_decode_ms()) +
            " / 渲染: " + text_of(window->get_stats_render_ms()) + "\n";
    SDL_SetClipboardText(text.c_str());
  });
  stream->on_save_input_sensitivity([this, &view](int mouse, int wheel) {
    auto& window = view.window;
    const int old_mouse = config_center_->GetMouseSensitivityPercent();
    const auto& device = view.session->device_preference_key_;
    const int old_wheel = config_center_->GetWheelSensitivityPercent(device);
    if (mouse == old_mouse && wheel == old_wheel) return;
    if (config_center_->SetInputSensitivity(device, mouse, wheel) != 0) {
      window->set_mouse_sensitivity_percent(old_mouse);
      window->set_wheel_sensitivity_percent(old_wheel);
      window->set_sensitivity_error(UiText(localization::Literal(
          "保存失败，请重试", localization_language_index_)));
      return;
    }
    for (auto& [_, other] : ui_->streams) {
      if (mouse != old_mouse) other.window->set_mouse_sensitivity_percent(mouse);
      if (other.session->device_preference_key_ == device) {
        other.window->set_wheel_sensitivity_percent(wheel);
        other.window->set_sensitivity_error("");
      }
    }
    if (mouse != old_mouse) ResetPointerMotion();
  });
  stream->on_choose_keyboard_shortcut([this, &view](int index) {
    const auto& device = view.session->device_preference_key_;
    if (index != 0 && index != 1) return;
    // Viewing mode has no keyboard capture to reconfigure. Keep the guard next
    // to the preference write so a stale UI invocation cannot change the mode
    // while the session is read-only.
    if (!view.session->control_mouse_ ||
        !view.window->get_mouse_control_enabled())
      return;
    if (config_center_->SetKeyboardShortcutMode(device, index) != 0) {
      view.window->set_keyboard_shortcut_index(
          config_center_->GetKeyboardShortcutMode(device));
      return;
    }
    // Same-device streams share the preference; the capture mode itself
    // follows the device actually controlled, applied on focus — and here
    // immediately when the changed stream is the controlled one.
    for (auto& [_, other] : ui_->streams) {
      if (other.session->device_preference_key_ == device)
        other.window->set_keyboard_shortcut_index(index);
    }
    if (controlled_remote_id_ == view.session->remote_id_ &&
        focus_on_stream_window_)
      devices_.SetKeyboardShortcutMode(index);
  });
  stream->on_choose_keyboard_ctrl_cmd_swap([this, &view](bool enabled) {
    const auto& props = view.session;
    if (!props->peer_ || !props->control_mouse_ ||
        !view.window->get_mouse_control_enabled() ||
        props->connection_status_.load() !=
            MiniRtcConnectionStatus::MiniRtcConnectionConnected)
      return;
    HostPlatform remote_platform = HostPlatform::Unknown;
    {
      std::lock_guard lock(props->remote_version_mutex_);
      remote_platform = props->remote_platform_;
    }
    if (!CrossPlatformKeyboardSupported(LocalHostPlatform(), remote_platform))
      return;
    const auto& device = props->device_preference_key_;
    // Release what the peer currently holds under the old mapping before the
    // switch, so no Ctrl/Command key can stick on either side.
    if (controlled_remote_id_ == props->remote_id_ && focus_on_stream_window_)
      keyboard_.ForceReleasePressedKeys();
    if (config_center_->SetCtrlCommandSwapEnabled(device, enabled) != 0) {
      view.window->set_keyboard_ctrl_cmd_swap(
          config_center_->IsCtrlCommandSwapEnabled(device));
      return;
    }
    // Preference is per device. Apply it only to sessions whose own negotiated
    // platform supports the swap; a group follower on the same OS must not
    // inherit the leader's mapping.
    for (auto& [_, other] : ui_->streams) {
      if (other.session->device_preference_key_ != device) continue;
      other.window->set_keyboard_ctrl_cmd_swap(enabled);
      HostPlatform other_platform = HostPlatform::Unknown;
      {
        std::lock_guard lock(other.session->remote_version_mutex_);
        other_platform = other.session->remote_platform_;
      }
      other.session->ctrl_cmd_swap_active_.store(
          CtrlCommandSwapActive(enabled, LocalHostPlatform(), other_platform),
          std::memory_order_relaxed);
    }
  });
  const auto close_window = [this, &view] {
    CancelSettingsSync(*view.session);
    const auto& props = view.session;
    if (props->wall_managed_) {
      if (ui_->gallery_control_id.empty() && controlled_remote_id_ == props->remote_id_)
        ReleaseControl();
      props->stream_window_open_ = false;
    } else if (FindRemoteSession(props->remote_id_) == props) {
      DisconnectSession(props->remote_id_);
    }
  };
  stream->window().on_close_requested([close_window] {
    close_window();
    // The next UI tick detaches the renderer and native chrome before hiding.
    return slint::CloseRequestResponse::KeepWindowShown;
  });
  stream->on_close_stream_window(close_window);
  stream->on_stream_title_drag([&view](int phase, float x, float y) {
    DragWindow(view.window, phase, x, y, view.drag);
  });
  stream->on_minimize_stream_window([&view] {
    view.ObserveWindowState();
#if defined(__APPLE__)
    MinimizeMacStreamWindow(view.window->window().appkit_view());
#else
    view.window->window().set_minimized(true);
#endif
  });
  stream->on_toggle_maximize_stream_window([&view] {
    view.ObserveWindowState();
    auto& window = view.window->window();
    const bool maximize = !window.is_maximized();
    view.window->set_window_maximized(maximize);
    window.set_maximized(maximize);
  });
  stream->on_switch_display([this, &view](int index) {
    SwitchStreamDisplay(view, index);
  });
  stream->on_send_shortcut([&view](slint::SharedString shortcut) {
    const auto& props = view.session;
    // Control-center rows are hidden in viewing mode; keep the handler guard
    // as well so a stale row or programmatic invocation cannot send.
    if (!props->peer_ || !props->control_mouse_ ||
        !view.window->get_mouse_control_enabled() ||
        props->connection_status_.load() != MiniRtcConnectionStatus::MiniRtcConnectionConnected) {
      return;
    }
    const std::string name(shortcut);
    if (name != "Ctrl+Alt+Del" && name != "Win+L") return;
    {
      std::lock_guard lock(props->remote_version_mutex_);
      if (props->remote_platform_ != HostPlatform::Windows) return;
    }
    RemoteAction action{};
    action.type = ControlType::service_command;
    action.c.flag = name == "Ctrl+Alt+Del"
                        ? ServiceCommandFlag::send_sas
                        : ServiceCommandFlag::lock_workstation;
    const std::string message = action.to_json();
    MiniRtcSendReliableDataFrame(props->peer_, message.c_str(), message.size(),
                          props->control_data_label_.c_str());
  });
  const auto send_privacy = [this, &view](bool relock) {
    const auto& props = view.session;
    if (!props->peer_ || !props->control_mouse_ ||
        props->connection_status_.load() != MiniRtcConnectionStatus::MiniRtcConnectionConnected) return;
    RemoteAction action{};
    action.type = ControlType::privacy_command;
    {
      std::lock_guard lock(props->privacy_status_mutex_);
      const auto& status = props->privacy_status_;
      const uint64_t now = SDL_GetTicks();
      const auto controls = GetPrivacyControlState(
          status, props->privacy_status_received_, props->privacy_command_pending_,
          now - props->privacy_status_tick_, now - props->privacy_command_tick_);
      const bool can_lock = props->privacy_status_received_ && status.supported &&
          now - props->privacy_status_tick_ <= 5000 &&
          (!props->privacy_command_pending_ || now - props->privacy_command_tick_ >= 15000);
      if (!props->privacy_desktop_available_ || !(relock ? can_lock : controls.can_toggle)) return;
      action.pc.flag = relock ? PrivacyCommandFlag::lock
          : controls.active ? PrivacyCommandFlag::disable : PrivacyCommandFlag::enable;
      action.pc.block_local_input = true;
      props->privacy_command_pending_ = true;
      props->privacy_command_tick_ = now;
      props->privacy_request_revision_ = status.revision;
    }
    const auto message = action.to_json();
    if (MiniRtcSendReliableDataFrame(props->peer_, message.data(), message.size(),
                              props->control_data_label_.c_str()) != 0) {
      std::lock_guard lock(props->privacy_status_mutex_);
      props->privacy_command_pending_ = false;
      if (!relock) props->privacy_status_received_ = false;
      LOG_WARN("Privacy command send failed");
    } else if (!relock && !props->device_preference_key_.empty()) {
      config_center_->SetDevicePrivacyMode(
          props->device_preference_key_,
          action.pc.flag == PrivacyCommandFlag::enable);
    }
  };
  stream->on_toggle_privacy([send_privacy] { send_privacy(false); });
  stream->on_lock_privacy([send_privacy] { send_privacy(true); });
  stream->on_dismiss_privacy_unlock([&view] {
    std::lock_guard lock(view.session->privacy_status_mutex_);
    view.session->privacy_unlock_notice_ = false;
  });
  stream->on_toggle_mouse_control([this, &view] {
    const auto& props = view.session;
    if (!props->connection_established_ || props->view_only_locked_ ||
        ui_->releasing_input) {
      return;
    }
    const bool enter_watch = props->control_mouse_;
    // Admission ordering is the whole safety contract here. Returning from
    // watch opens the gate first so the flush below can actually leave the
    // machine; entering watch keeps it open until every held key/button has
    // been released. watch_only_ is the last thing closed, never the first.
    if (!enter_watch)
      props->watch_only_.store(false, std::memory_order_release);
    // ReleaseControl stops native capture and joins its sender before reading
    // the held state, so queued, relative and group input cannot land after
    // the final release. It stays conditional so toggling a background stream
    // never steals the active window's input session.
    if (controlled_remote_id_ == props->remote_id_ ||
        !gallery_group_control_id_.empty()) {
      ReleaseControl(true);
    }
    props->watch_only_.store(enter_watch, std::memory_order_release);
    props->control_mouse_ = !enter_watch;
    props->enable_mouse_control_ = !enter_watch;
    if (enter_watch) {
      CancelSettingsSync(*props);
      view.window->set_settings_sync_open(false);
      props->clipboard_allowed_ = false;
      ui_->file_browsers.erase(props->remote_id_);
    }
    if (!props->view_only_locked_ && !props->device_preference_key_.empty()) {
      config_center_->SetWatchModeEnabled(props->device_preference_key_,
                                          enter_watch);
    }
#if defined(__APPLE__)
    view.mac_trackpad_bridge.SuppressMomentumScroll();
    view.mac_trackpad_bridge.CancelActivePinch();
    if (enter_watch) view.mac_cursor_sync.RestoreDefault();
#endif
    view.window->set_mouse_control_enabled(!enter_watch);
    view.presenter.SetTitlebarWatchState(enter_watch,
                                         !props->view_only_locked_);
    // The control center and fullscreen flyouts close before invoking the
    // toggle, so a return to control re-arms this stream immediately instead
    // of waiting for the next focus tick.
    SetStreamKeyboardFocus(view, !enter_watch);
  });
#if defined(_WIN32)
  stream->on_release_pointer([this, &view] { ReleaseWindowsPointer(view); });
  stream->on_pointer_cursor_changed([&view] { view.cursor_refresh_pending = true; });
#elif defined(__APPLE__)
  stream->on_release_pointer([this] {
    RequestGameModeExit();
  });
  stream->on_pointer_cursor_changed([&view] { view.cursor_refresh_pending = true; });
  stream->on_toggle_game_mouse([this, &view] {
    if (game_mode_active_) {
      ExitGameMode();
    } else {
      SetStreamKeyboardFocus(view, true);
      EnterGameMode(view);
    }
  });
#endif
  stream->on_toggle_true_color([this](bool enabled) {
    if (config_center_->SetVideoTrueColor444(enabled) != 0) return;
    std::shared_lock lock(remote_sessions_mutex_);
    for (const auto& [_, props] : remote_sessions_) {
      if (!props->closing_) ApplyTrueColorToSession(*props, enabled);
    }
  });
  stream->on_change_video_settings([this, &view](int /*quality*/, int frame_rate_index,
                                          int /*preference*/) {
    const auto& props = view.session;
    const int requested = VideoFrameRateForIndex(frame_rate_index);
    if (IsValidVideoFrameRate(requested))
      config_center_->SetDeviceVideoFrameRatePreference(
          props->device_preference_key_, requested);
    if (IsValidVideoFrameRate(requested)) {
      std::lock_guard settings_lock(props->video_settings_mutex_);
      props->requested_video_frame_rate_ = requested;
    }
    const int frame_rate = EffectiveVideoFrameRate(
        requested, props->high_fps_supported_.load(), view.stream_refresh_hz);
    const auto preset = ClampVideoQualityPreset(props->video_quality_preset_.load());
    const int quality = VideoQualityPresetWireQuality(preset);
    const bool adaptive = props->adaptive_resolution_.load();
    const int preference = EffectiveDegradationPreference(
        frame_rate, std::optional<bool>(adaptive));
    SendVideoSettingsRequest(*props, quality, frame_rate, preference, adaptive);
    props->preview_needs_sync_ = true;
  });
  stream->on_choose_video_quality_preset([this, &view](int index) {
    const auto& props = view.session;
    const auto preset = ClampVideoQualityPreset(index);
    const int preset_value = static_cast<int>(preset);
    if (!props->device_preference_key_.empty()) {
      config_center_->SetVideoQualityPreset(props->device_preference_key_,
                                            preset_value);
    }
    props->video_quality_preset_.store(preset_value);
    view.window->set_video_quality_preset_index(preset_value);
    const int quality = VideoQualityPresetWireQuality(preset);
    const bool adaptive = props->adaptive_resolution_.load();
    int frame_rate = 60;
    {
      std::lock_guard settings_lock(props->video_settings_mutex_);
      frame_rate = props->video_settings_.frame_rate;
    }
    const int preference = EffectiveDegradationPreference(
        frame_rate, std::optional<bool>(adaptive));
    SendVideoSettingsRequest(*props, quality, frame_rate, preference, adaptive);
    props->preview_needs_sync_ = true;
  });
  stream->on_toggle_adaptive_resolution([this, &view](bool enabled) {
    const auto& props = view.session;
    if (!props->device_preference_key_.empty()) {
      config_center_->SetAdaptiveResolutionEnabled(props->device_preference_key_,
                                                   enabled);
    }
    props->adaptive_resolution_.store(enabled);
    view.window->set_adaptive_resolution_enabled(enabled);
    const auto preset = ClampVideoQualityPreset(props->video_quality_preset_.load());
    const int quality = VideoQualityPresetWireQuality(preset);
    int frame_rate = 60;
    {
      std::lock_guard settings_lock(props->video_settings_mutex_);
      frame_rate = props->video_settings_.frame_rate;
    }
    const int preference = EffectiveDegradationPreference(
        frame_rate, std::optional<bool>(enabled));
    SendVideoSettingsRequest(*props, quality, frame_rate, preference, enabled);
    props->preview_needs_sync_ = true;
  });
  stream->on_choose_bitrate_cap([this, &view](int index) {
    const auto& props = view.session;
    if (index < 0) return;
    const auto tier = view.bitrate_tier_model->row_data(static_cast<std::size_t>(index));
    if (!tier) return;
    const int bps = tier->mbps * 1'000'000;
    if (config_center_->SetVideoBitrateCapBps(
            props->device_preference_key_, bps) != 0) {
      view.window->set_bitrate_cap_index(
          props->custom_bitrate_enabled_.load()
              ? -1
              : BitrateTierIndex(*view.bitrate_tier_model,
                                 props->video_bitrate_cap_bps_.load()));
      return;
    }
    if (!props->device_preference_key_.empty()) {
      config_center_->SetCustomBitrateEnabled(props->device_preference_key_, false);
    }
    props->custom_bitrate_enabled_.store(false);
    props->video_bitrate_cap_bps_.store(bps);
    view.window->set_custom_bitrate_enabled(false);
    view.window->set_bitrate_cap_index(index);
    props->preview_needs_sync_ = true;
  });
  stream->on_apply_custom_bitrate([this, &view](bool enabled, int mbps) {
    const auto& props = view.session;
    const int clamped_mbps = BitrateCapPreset::ClampCustomMbps(mbps);
    const int bps = enabled ? clamped_mbps * 1'000'000 : BitrateCapPreset::kNoCapBps;
    if (!props->device_preference_key_.empty()) {
      if (config_center_->SetCustomBitrateMbps(
              props->device_preference_key_, clamped_mbps) != 0 ||
          config_center_->SetCustomBitrateEnabled(
              props->device_preference_key_, enabled) != 0 ||
          config_center_->SetVideoBitrateCapBps(
              props->device_preference_key_, bps) != 0) {
        view.window->set_custom_bitrate_enabled(props->custom_bitrate_enabled_.load());
        view.window->set_custom_bitrate_mbps(props->custom_bitrate_mbps_.load());
        return;
      }
    }
    props->custom_bitrate_enabled_.store(enabled);
    props->custom_bitrate_mbps_.store(clamped_mbps);
    props->video_bitrate_cap_bps_.store(bps);
    view.window->set_custom_bitrate_enabled(enabled);
    view.window->set_custom_bitrate_mbps(clamped_mbps);
    view.window->set_bitrate_cap_index(
        enabled ? -1 : BitrateTierIndex(*view.bitrate_tier_model, bps));
    props->preview_needs_sync_ = true;
  });
  BindBitrateTierEditor(stream, *config_center_, [this] { SyncBitrateTierModels(); });
  stream->on_change_audio_volume([this, &view](int percent) {
    const int clamped = std::clamp(percent, 0, 100);
    view.audio_volume_percent = clamped;
    std::lock_guard delivery_lock(audio_delivery_mutex_);
    devices_.SetAudioVolume(view.session->remote_id_,
                            static_cast<float>(clamped) / 100.0f);
  });
  stream->on_commit_audio_volume([this, &view](int percent) {
    const int clamped = std::clamp(percent, 0, 100);
    view.audio_volume_percent = clamped;
    if (!view.session->device_preference_key_.empty()) {
      config_center_->SetAudioVolumePercent(
          view.session->device_preference_key_, clamped);
    }
  });
  stream->on_toggle_force_relay([this, &view](bool enabled) {
    if (config_center_->SetForceRelay(enabled) == 0) {
      view.window->set_force_relay_enabled(enabled);
    }
  });
  stream->on_control_center_state_changed([&view](bool open) {
    view.presenter.SetTitlebarControlCenterActive(open);
#if defined(__APPLE__)
    if (open) {
      view.mac_cursor_sync.RestoreDefault();
      view.mac_trackpad_bridge.SuppressMomentumScroll();
      view.mac_trackpad_bridge.CancelActivePinch();
    }
#endif
  });
  stream->on_toggle_host_mute([this, &view](bool enabled) {
    const auto& props = view.session;
    if (!props->peer_ || !props->control_mouse_ ||
        props->connection_status_.load() !=
            MiniRtcConnectionStatus::MiniRtcConnectionConnected ||
        !props->host_mute_supported_.load()) {
      view.window->set_host_mute_enabled(props->host_mute_requested_.load());
      return;
    }
    RemoteAction action{};
    action.type = ControlType::host_mute;
    action.a = enabled;
    const auto message = action.to_json();
    if (MiniRtcSendReliableDataFrame(props->peer_, message.data(),
                                     message.size(),
                                     props->control_data_label_.c_str()) != 0) {
      view.window->set_host_mute_enabled(props->host_mute_requested_.load());
      return;
    }
    // The intent is session-scoped, never persisted: a fresh session starts
    // unmuted, matching commercial remote desktops. It survives a transient reconnect through the
    // capability re-advertisement path and dies with the session object.
    props->host_mute_requested_.store(enabled);
    if (!props->device_preference_key_.empty()) {
      config_center_->SetHostMuteEnabled(props->device_preference_key_, enabled);
    }
  });
  stream->on_change_remote_resolution([this, &view](int index) {
    const auto& props = view.session;
    if (!props->peer_ || !props->control_mouse_ || props->closing_ || index < 0 ||
        props->connection_status_ != MiniRtcConnectionStatus::MiniRtcConnectionConnected ||
        view.resolution_choices.display_id != props->selected_display_ ||
        index >= int(view.resolution_choices.modes.size())) return;
    RemoteAction action;
    action.type = ControlType::display_resolution;
    {
      std::lock_guard lock(props->display_resolution_mutex_);
      auto& state = props->display_resolution_;
      const DisplayResolutionChange selection{props->selected_display_,
          view.resolution_choices.display_key, view.resolution_choices.modes[index]};
      // Explicitly choosing the current mode also establishes a preference.
      if (!state.pending && std::any_of(state.displays.begin(), state.displays.end(),
          [&](const auto& display) {
            return SupportsDisplayResolution(display, selection) &&
                   display.current == selection.resolution;
          })) {
        if (!config_center_->RememberRemoteDisplayPreference(props->device_preference_key_,
                {selection.display_key, selection.resolution}))
          LOG_WARN("Could not save remote display resolution");
        return;
      }
      if (!state.Begin(selection, SDL_GetTicks())) return;
      action.resolution_change = state.requested;
    }
    const auto message = action.to_json();
    if (MiniRtcSendReliableDataFrame(props->peer_, message.data(), message.size(),
                                    props->control_data_label_.c_str()) != 0) {
      std::lock_guard lock(props->display_resolution_mutex_);
      if (props->display_resolution_.requested.request_id == action.resolution_change.request_id) {
        props->display_resolution_.pending = false;
        props->display_resolution_.failed = true;
      }
    }
  });
  stream->on_toggle_audio([this, &view] {
    const auto& props = view.session;
    if (!props->connection_established_) {
      return;
    }
    if (props->audio_capture_button_pressed_)
      MuteRemoteAudio(props);
    else
      UnmuteRemoteAudio(props);
    SyncAudioPlayback();
    if (!props->device_preference_key_.empty()) {
      config_center_->SetRemoteAudioEnabled(
          props->device_preference_key_, props->audio_capture_button_pressed_);
    }
  });
  stream->on_choose_window_scale_actual([this, &view](bool actual) {
    view.window_scale_actual = actual;
    view.actual_size_applied = false;
    if (!view.session->device_preference_key_.empty()) {
      config_center_->SetWindowScaleActual(
          view.session->device_preference_key_, actual);
    }
    ApplyStreamWindowActualSize(view, actual);
  });
  stream->on_floating_ball_moved([this, &view](bool docked_right, int pos_y) {
    if (!view.session->device_preference_key_.empty()) {
      config_center_->SetFloatingBallDockedRight(
          view.session->device_preference_key_, docked_right);
      config_center_->SetFloatingBallPosY(
          view.session->device_preference_key_, pos_y);
    }
  });
  stream->on_toggle_invert_scroll([this, &view](bool enabled) {
    view.session->invert_scroll_enabled_.store(enabled,
                                               std::memory_order_relaxed);
    view.window->set_invert_scroll_enabled(enabled);
    if (!view.session->device_preference_key_.empty()) {
      config_center_->SetInvertScrollEnabled(
          view.session->device_preference_key_, enabled);
    }
  });
  stream->on_toggle_trackpad_pinch_zoom([this, &view](bool enabled) {
    view.session->trackpad_pinch_zoom_enabled_.store(enabled,
                                                     std::memory_order_relaxed);
    view.window->set_trackpad_pinch_zoom_enabled(enabled);
#if defined(__APPLE__)
    if (!enabled) view.mac_trackpad_bridge.CancelActivePinch();
#endif
    if (!view.session->device_preference_key_.empty()) {
      config_center_->SetTrackpadPinchZoomEnabled(
          view.session->device_preference_key_, enabled);
    }
  });
  stream->on_select_file([this, &view] {
    OpenFileManager(view.session->remote_id_);
  });
#if !defined(__APPLE__) && !defined(_WIN32)
  stream->on_can_drop_file(
      [&view](const slint::DataTransfer& data) { return view.session->control_mouse_ && data.has_plain_text(); });
  stream->on_file_dropped([this, &view](const slint::DataTransfer& data) {
    const auto text = data.plain_text();
    const auto& props = view.session;
    if (!text || !props->control_mouse_) {
      return;
    }
    const std::string path = DecodeDroppedPath(std::string(*text));
    if (!path.empty()) {
      transfers_.ProcessSelectedFile(path, props, props->file_label_,
                                     props->remote_id_);
    }
  });
#endif
  stream->on_export_diagnostics([this] { ExportDiagnosticLogs(); });
  stream->on_toggle_fullscreen([this, &view] {
    ToggleStreamFullscreen(view);
  });
  stream->on_disconnect([this, &view] {
    if (FindRemoteSession(view.session->remote_id_) == view.session)
      DisconnectSession(view.session->remote_id_);
  });
  stream->on_pointer_input([this, &view](slint::PointerEventButton button,
                                  slint::PointerEventKind kind, float x,
                                  float y) {
    if (kind == slint::PointerEventKind::Cancel) {
      ReleasePressedPointerInput(true);
      return;
    }
    if (view.window->get_pointer_released() || !AcceptStreamInput(view)) return;
    SendPointerInput(static_cast<int>(button), static_cast<int>(kind), x, y);
  });
  stream->on_scroll_input([this, &view](float dx, float dy, float x, float y) {
    if (view.window->get_pointer_released() || !AcceptStreamInput(view)) return;
    SendScrollInput(dx, dy, x, y);
  });
  stream->on_key_input([this, &view](slint::SharedString text, bool pressed,
                              bool control, bool alt, bool shift, bool meta) {
    if (!AcceptStreamInput(view)) return;
    SendKeyInput(std::string(text), pressed, control, alt, shift, meta);
  });
  stream->on_keyboard_focus_changed([this, &view](bool focused) {
    SetStreamKeyboardFocus(view, focused);
  });
}

namespace {

// Set by the SIGTERM handler; consumed on the UI thread inside Tick.
// sig_atomic_t is the only write-permitted type from a signal handler.
volatile sig_atomic_t g_termination_requested = 0;

void HandleTerminationSignal(int) { g_termination_requested = 1; }

}  // namespace

void GuiApplication::InstallTerminationSignalHandlers() {
#if !defined(_WIN32) && !defined(__OHOS__)
  // SDL's own SIGTERM translation only reaches pumps that call SDL_PollEvent;
  // the macOS Slint/winit loop never does, so the stock application ignores
  // SIGTERM entirely — kill, launchctl bootout and logout can only SIGKILL it,
  // and every teardown (disconnect notification, lease and socket release) is
  // skipped. Route the signal into the same exit_ path the tray's Quit uses.
  struct sigaction action {};
  action.sa_handler = HandleTerminationSignal;
  sigemptyset(&action.sa_mask);
  action.sa_flags = 0;  // no SA_RESTART: the event loop must observe EINTR
  if (sigaction(SIGTERM, &action, nullptr) != 0)
    LOG_WARN("Could not install the SIGTERM handler: {}", std::strerror(errno));
#endif
}

void GuiApplication::Tick() {
#if _WIN32
  if (ui_) {
    ui_->session_end.Start();  // Retry a transient native-window creation failure.
    if (ui_->session_end.Ending()) exit_ = true;
  }
#endif
#if !defined(_WIN32) && !defined(__OHOS__)
  if (g_termination_requested && !exit_) {
    LOG_INFO("SIGTERM received: shutting down through the normal quit path");
    exit_ = true;
  }
#endif
#ifndef __OHOS__
  if (ui_ && ui_->pending_update_install &&
      std::chrono::steady_clock::now() >= ui_->pending_update_install->launch_at) {
    auto pending = std::move(*ui_->pending_update_install);
    ui_->pending_update_install.reset();
    const auto launch = updates::LaunchStagedInstall(
        pending.asset_path, pending.kind, pending.target_tag);
    if (launch.launched) {
      LOG_INFO("Staged update installer launched; shutting down to apply update");
      exit_ = true;
    } else {
      LOG_ERROR("Failed to launch staged update installer: {}", launch.error);
    }
  }
#endif
  if (exit_) {
    BeginShutdown();
    if (ShutdownDrained()) slint::quit_event_loop();
    return;
  }
#ifndef __OHOS__
  TickUpdateRecovery();
#endif
  if (ui_->portable_media_refresh_pending && !HasActiveSession()) {
    ui_->portable_media_refresh_pending = false;
    ui_->gallery.stream_settings = config_center_->GetDeskHubStreamSettings();
    if (thumbnail_->SetSavePreviews(config_center_->IsSaveRemotePreviews()) != 0)
      LOG_ERROR("Failed to update remote preview retention");
    reload_recent_connections_ = true;
    ApplySettingsFromConfig(false);
  }
  PollDiagnosticExport();
  PollServerCertInspect();
#ifdef _WIN32
  TickLocalHost();
#endif
  TickLan(ui_->main->get_lan_mode() && ui_->main->window().is_visible() &&
          !ui_->main->window().is_minimized());
  HandleRejectedCredentials();
  if (lan_password_rejected_) {
    ui_->main->invoke_reject_lan_password();
    lan_password_rejected_ = false;
  }
  if (HandleAccountEvents()) {
    SyncTrustedDevices();
  }
  TickControllerTrust();
  SyncAccountState();
  TickSettingsSync();
  if (LanAvailable()) {
    const auto address = lan_->identity().settings().value("address", "");
    ui_->main->set_lan_listen_all(lan_->identity().listen_all());
    ui_->main->set_lan_password_pending(lan_->password_pending());
    ui_->main->set_lan_listening(lan_->listening());
    if (lan_connecting_ && lan_connecting_->authorized) {
      // LAN is authorized: drop the dialog's one-attempt credential and
      // failure state together with the dialog itself. The live session owns
      // its view-only lock now, so a later new attempt is unrestricted.
      ui_->main->invoke_reset_lan_retry();
      ui_->main->set_lan_open(false);
      ui_->lan_attempt_view_only = false;
      lan_view_only_pending_ = false;
      lan_connecting_.reset();
    } else if (lan_connecting_ && lan_connecting_->closing) {
      lan_connecting_.reset();
    }
    ui_->main->set_lan_connecting(lan_connecting_ != nullptr);
    int retry_after = 0;
    if (ui_->main->get_lan_open()) {
      try {
        retry_after = lan_->RetryAfter(
            std::string(ui_->main->get_lan_remote_address()),
            lan::ParsePort(std::string(ui_->main->get_lan_remote_port())));
      } catch (const std::exception&) {
        // An incomplete address has no cooldown; input validation handles it.
      }
    }
    ui_->main->set_lan_retry_after(retry_after);
    const auto& password = lan_->access_password();
    if (std::string_view(ui_->main->get_lan_new_password()) != password)
      ui_->main->set_lan_new_password(UiText(password));
    const auto& available_interfaces = lan_->interfaces();
    const auto previous = ui_->main->get_lan_interfaces();
    bool changed = !previous || previous->row_count() != available_interfaces.size();
    for (size_t i = 0; !changed && i < available_interfaces.size(); ++i)
      changed = std::string_view(previous->row_data(i).value()) !=
                available_interfaces[i].address;
    if (changed) {
      std::vector<slint::SharedString> addresses;
      addresses.reserve(available_interfaces.size());
      std::vector<slint::SharedString> labels;
      labels.reserve(available_interfaces.size());
      for (const auto& network_interface : available_interfaces) {
        const auto& ip = network_interface.address;
        addresses.push_back(UiText(ip));
        labels.push_back(
            UiText(ip.find(':') == std::string::npos ? ip : "[" + ip + "]"));
      }
      ui_->main->set_lan_interface_labels(
          std::make_shared<slint::VectorModel<slint::SharedString>>(
              std::move(labels)));
      ui_->main->set_lan_interfaces(
          std::make_shared<slint::VectorModel<slint::SharedString>>(std::move(addresses)));
    }
    // Keep the current displayed address while it remains available, including
    // when a previously missing preferred address returns during a port edit.
    const auto previous_address = std::string(ui_->main->get_lan_listener_ip());
    auto display_address = previous_address.empty() ? address : previous_address;
    int interface_index = -1;
    for (size_t i = 0; i < available_interfaces.size(); ++i)
      if (available_interfaces[i].address == display_address) {
        interface_index = static_cast<int>(i);
        break;
      }
    if (interface_index < 0) {
      interface_index = available_interfaces.empty() ? -1 : 0;
      display_address = interface_index == 0
          ? available_interfaces.front().address : "";
    }
    const auto port =
        UiText(std::to_string(lan_->PortFor(display_address)));
    if (previous_address != display_address) {
      // A disappearing address must not transfer its unfinished port edit to
      // another interface. Explicit selection commits the old edit first.
      if (!previous_address.empty() && ui_->main->get_lan_port_dirty()) {
        ui_->main->set_lan_access_warning_endpoint(UiText(previous_address));
        ui_->main->set_lan_access_warning("Selected LAN interface is unavailable");
      }
      ui_->main->set_lan_port_dirty(false);
      ui_->main->set_lan_endpoint_error("");
      ui_->main->set_lan_local_port(port);
    }
    ui_->main->set_lan_listener_ip(UiText(display_address));
    ui_->main->set_lan_listener_ipv6(display_address.find(':') !=
                                     std::string::npos);
    ui_->main->set_lan_listener_port(port);
    ui_->main->set_lan_interface_index(interface_index);
    ui_->main->set_lan_interface_draft_index(interface_index);
    if (!ui_->main->get_lan_port_editing() && !ui_->main->get_lan_port_dirty())
      ui_->main->set_lan_local_port(port);
    ui_->main->set_lan_listener_error(UiText(
        display_address.empty() && !lan_->identity().listen_all()
                                ? "Selected LAN interface is unavailable"
                                : lan_->ListenerError(display_address)));
    // Show failures one address at a time, without interrupting edits or another
    // dialog. A working listener must not clear another address's error.
    if (ui_->main->get_lan_mode() && ui_->main->get_unobstructed() &&
        !ui_->main->get_lan_port_editing() && !ui_->main->get_lan_port_dirty()) {
      if (auto issue = lan_->TakeListenerWarning()) {
        ui_->main->set_lan_access_warning_endpoint(
            UiText(lan::FormatEndpoint(issue->address, issue->port)));
        ui_->main->set_lan_access_warning(UiText(issue->error));
      }
    }
  }
  const auto lan_message = lan_error_.rfind("ConnectionFailed", 0) == 0
                               ? std::string("ConnectionFailed")
                               : lan_error_;
  ui_->main->set_lan_message(UiText(lan_message));
  HandleSessionCleanup();
  HandlePasswordChangeResult();
  HandleCredentialRecovery();
  if (!peer_) {
    signal_connection_indicator_.Reset();
    CreateConnectionPeer();
  }
#if defined(__linux__) && !defined(__OHOS__)
  HeadlessConsole::Instance().Poll(
      signal_connected_.load(),
      [this](const std::string& password) { RequestPasswordChange(password); },
      [this] {
        const auto password = GenerateRandomPassword(credential_cache::PasswordPart(settings_.ActiveIdentity()));
        if (password) RequestPasswordChange(*password);
        else HeadlessConsole::Instance().NotifyKey("console_random_failed");
      },
      [this] { exit_ = true; });
#endif

  SDL_Event event;
#if defined(__APPLE__)
  // Slint's winit backend owns the macOS AppKit event loop. SDL_PollEvent()
  // implicitly pumps Cocoa events, so calling it from this Slint timer would
  // re-enter winit's event handler and abort the process. Only drain events
  // that are already in SDL's queue; clipboard changes are polled below and
  // tray/window actions use direct Slint callbacks on macOS.
  while (SDL_PeepEvents(&event, 1, SDL_GETEVENT, SDL_EVENT_FIRST,
                        SDL_EVENT_LAST) > 0) {
#else
  while (SDL_PollEvent(&event)) {
#endif
    if (event.type == SDL_EVENT_QUIT) {
      exit_ = true;
    } else if (event.type == SDL_EVENT_CLIPBOARD_UPDATE) {
#ifdef __OHOS__
      // Harmony's pasteboard reports content changes without an SDL owner.
      clipboard_.HandleLocalUpdate();
#else
      clipboard_.HandleLocalUpdate(!event.clipboard.owner);
#endif
    }
  }
  clipboard_.ApplyPendingRemoteText();
  PollPortForward();
  ProcessAutomationRequests();
#ifndef __OHOS__
  std::string activation_token;
  bool activation_requested =
      ui_->activation_receiver && ui_->activation_receiver->TakeRequest(&activation_token);
#ifdef __APPLE__
  if (ui_->tray && ui_->tray->TakeReopenRequest()) activation_requested = true;
#endif
  if (activation_requested) ShowMainWindow(activation_token);
#endif
#if (defined(__linux__) && !defined(__OHOS__)) && !defined(__APPLE__)
  if (ui_->main_activation_attempts > 0) {
    --ui_->main_activation_attempts;
    const auto& window = ui_->main->window();
    if (window.wayland_surface()) {
      if (platform::ActivateWaylandWindow(window.wayland_display(),
              window.wayland_surface(), ui_->main_activation_token))
        ui_->main_activation_attempts = 0;
    } else {
      if (!ui_->x11_focus_display) ui_->x11_focus_display = XOpenDisplay(nullptr);
      if (X11ActivateWindow(ui_->x11_focus_display, platform::kMachineAppName))
        ui_->main_activation_attempts = 0;
    }
    if (ui_->main_activation_attempts == 0) ui_->main_activation_token.clear();
  }
  if (ui_->tray) {
    ui_->tray->ProcessEvents();
  }
#endif
  const auto now = std::chrono::steady_clock::now();
  if (now - ui_->last_clipboard_poll >= 250ms) {
    clipboard_.HandleLocalUpdate();
    ui_->last_clipboard_poll = now;
  }

  if (need_to_rejoin_ && now - last_rejoin_check_time_ >= 1s) {
    last_rejoin_check_time_ = now;
    HandlePendingRejoins();
  }

  const bool was_reloading_recent_connections = reload_recent_connections_;
  HandleRecentConnections();
  if (was_reloading_recent_connections && !reload_recent_connections_) {
    ui_->recent_model_signature.clear();
    ui_->recent_preview_images.clear();
  }
  if (ui_->lan_launch_pending && !reload_recent_connections_) {
    ui_->lan_launch_pending = false;
    ProcessLanConnectLaunchOption();
  }
  HandleConnectionStatusChange();
  HandlePendingPresenceProbe();
  HandlePresenceProbeTimeout();
  HandlePrivacy();
  PollHostMuteStatus();
  HandleCursorModes();
  if (privacy_settings_changed_) {
    for (const auto& window : {ui_->main, ui_->wall})
      window->set_privacy_local_unlock_allowed(config_center_->IsPrivacyLocalUnlockAllowed());
    privacy_settings_changed_ = false;
  }
  HandleWindowsServiceIntegration();
#if (defined(__linux__) && !defined(__OHOS__)) && !defined(__APPLE__)
  SyncXWaylandWindowActivation();
#else
  SyncStreamKeyboardFocus();
#endif
  devices_.UpdateInteractions();
#ifdef __APPLE__
  SyncGameMode();
#endif
  if (!ui_->gallery_control_id.empty()) keyboard_.SendHeartbeat(false);
  ShareLocalCursorState();

  CloseDisconnectedSessions();
  UpdateLocalization();
  SyncMainWindow();
  SyncGallery();
  SyncConnectionDialog();
  SyncPlatformDialogs();
  SyncStreamWindows();
#if defined(__APPLE__) || defined(_WIN32)
  for (const auto& notice : transfers_.TakeShellDragNotices()) {
    auto* view = FindStreamView(notice.remote);
    if (!view) continue;
    using Code = shell_drag::NoticeCode;
    const char* text = "文件传输未完成。";
    switch (notice.code) {
      case Code::kNoHostTarget: text = "请将文件放到访达或资源管理器中的文件夹。"; break;
      case Code::kHostSourceRetained:
      case Code::kLocalSourceRetained: text = "文件已复制，源文件仍在原处。"; break;
      case Code::kBusy: text = "其他文件正在传输，请稍后重试。"; break;
      case Code::kTimeout: text = "文件传输超时。"; break;
      case Code::kStatusUnknown: text = "未收到移动结果，请检查两端的文件夹。"; break;
      case Code::kTransferFailed: break;
    }
    view->window->invoke_report_shell_drop_error(UiText(localization::Literal(text, localization_language_index_)));
  }
#endif
  SyncVideoFrameGapStats();
#if defined(__APPLE__)
  UpdateVideoFrameScheduler();
#endif
  SyncIncomingControllers();
  SyncTrustedDevices();
  for (auto it = ui_->file_browsers.begin(); it != ui_->file_browsers.end();) {
    if (!it->second->Tick()) it = ui_->file_browsers.erase(it);
    else {
      if (it->second->Visible())
        it->second->SetPeerName(SessionDisplayName(it->first));
      ++it;
    }
  }
  SyncClipboardFileNotification();
  SyncFileTransferNotifications();
#if defined(__APPLE__)
  // Native hide/show may complete after its callback. Re-evaluate after all
  // session windows have been synchronized, including the last session close.
  if (ui_->tray) ui_->tray->SyncDockVisibility();
#endif
  // Adapt UI tick cadence so idle windows/tray do not spin at 62.5 Hz.
  const bool needs_fast_tick =
      exit_ || !ui_->streams.empty() || HasActiveSession() ||
      screen_capturer_is_started_ ||
      (ui_->wall->window().is_visible() && !ui_->wall->window().is_minimized()) ||
      (lan_connecting_ && !lan_connecting_->closing) ||
      !ui_->batch_operations.empty()
#ifndef __OHOS__
      || ui_->pending_update_install.has_value() ||
      !ui_->startup_recovery_sessions.empty()
#endif
      ;
  const bool main_visible =
      ui_->main->window().is_visible() && !ui_->main->window().is_minimized();
  const auto target_interval =
      needs_fast_tick ? 16ms : (main_visible ? 100ms : 250ms);
  if (target_interval != ui_->ui_timer_interval) {
    ui_->ui_timer_interval = target_interval;
    ui_->timer.start(slint::TimerMode::Repeated, target_interval,
                     [this] { Tick(); });
  }
}
void GuiApplication::ShareLocalCursorState() {
  constexpr auto kCursorEchoSuppressionInterval = 300ms;
  constexpr auto kCursorStateHeartbeatInterval = 500ms;
  constexpr auto kCursorPositionShareInterval = 16ms;
  constexpr float kCursorPositionEpsilon = 0.00005f;

  std::vector<std::string> connected_controllers;
  std::unordered_set<std::string> cursor_image_controllers;
  {
    std::shared_lock lock(connection_status_mutex_);
    connected_controllers.reserve(connection_status_.size());
    for (const auto& [remote_id, status] : connection_status_) {
      if (managed_host_frontend_ && remote_id.rfind("lan/", 0) != 0) continue;
      if (status == MiniRtcConnectionStatus::MiniRtcConnectionConnected) {
        connected_controllers.push_back(remote_id);
      }
    }
    cursor_image_controllers = cursor_image_controllers_;
  }
  if (!is_server_mode_ || connected_controllers.empty()) {
    cursor_delivery_states_.clear();
    return;
  }

  CursorState sampled{};
  std::string sampled_image_b64;
  const bool sample_ok = cursor_state_provider_.Sample(
      devices_.display_info_list(), selected_display_, &sampled,
      &sampled_image_b64);
  if (!sample_ok) {
    sampled.render_mode = CursorRenderMode::unknown;
    if (sampled.hidden_reason == CursorHiddenReason::unspecified) {
      sampled.hidden_reason = CursorHiddenReason::sampling_failed;
    }
  } else if (sampled.render_mode == CursorRenderMode::legacy) {
    // Providers without platform-specific presentation metadata only need to
    // sample visible/shape. Report embedding from the capturer's last
    // completed configuration (ScreenCaptureKit is asynchronous): claiming
    // "separate" while the shared frames already contain the cursor makes a
    // controller draw a second one.
    if (devices_.CaptureCursorEmbedded()) {
      sampled.render_mode = CursorRenderMode::embedded;
      sampled.hidden_reason = CursorHiddenReason::unspecified;
    } else {
      sampled.render_mode = sampled.visible ? CursorRenderMode::separate
                                            : CursorRenderMode::hidden;
      sampled.hidden_reason = sampled.visible
                                  ? CursorHiddenReason::unspecified
                                  : CursorHiddenReason::system_hidden;
    }
  }

  const auto now = std::chrono::steady_clock::now();

  std::unordered_map<std::string, std::chrono::steady_clock::time_point>
      last_input_times;
  {
    std::lock_guard lock(remote_pointer_input_mutex_);
    for (const auto& remote_id : connected_controllers) {
      const auto input_it = last_remote_pointer_input_time_.find(remote_id);
      if (input_it != last_remote_pointer_input_time_.end()) {
        last_input_times.emplace(remote_id, input_it->second);
      }
    }
  }

  std::unordered_set<std::string> connected_ids(connected_controllers.begin(),
                                                connected_controllers.end());
  std::erase_if(cursor_delivery_states_, [&](const auto& entry) {
    return connected_ids.find(entry.first) == connected_ids.end();
  });

  struct CursorRecipient {
    std::string remote_id;
    bool include_position = true;
    // Shape/visibility/render-mode changes, first contact and heartbeats are
    // authoritative state and must ride the reliable stream. Pure position
    // updates supersede each other, so they use the unreliable stream with
    // sequence gating instead — a dropped or reordered position is replaced
    // by the very next one and never stalls behind reliable retransmits.
    bool reliable = true;
  };
  std::vector<CursorRecipient> recipients;
  for (const auto& remote_id : connected_controllers) {
    auto& delivery = cursor_delivery_states_[remote_id];
    const auto input_it = last_input_times.find(remote_id);
    const bool suppress_position =
        input_it != last_input_times.end() &&
        now - input_it->second < kCursorEchoSuppressionInterval;
    delivery.feedback_pending =
        delivery.feedback_pending || suppress_position;

    const CursorState& previous = delivery.last_sent;
    const bool shape_changed =
        !delivery.has_sent || sampled.render_mode != previous.render_mode ||
        sampled.hidden_reason != previous.hidden_reason ||
        (sample_ok &&
         (sampled.visible != previous.visible || sampled.shape != previous.shape ||
          sampled.image_hash != previous.image_hash ||
          std::abs(sampled.visual_offset_x - previous.visual_offset_x) >
              kCursorPositionEpsilon ||
          std::abs(sampled.visual_offset_y - previous.visual_offset_y) >
              kCursorPositionEpsilon));
    // Preserve sub-point cursor motion. At 10x client zoom, the old roughly
    // one-logical-pixel threshold became several visible phone points.
    const bool position_changed =
        sample_ok &&
        (!delivery.has_sent || sampled.position_valid != previous.position_valid ||
         sampled.display_id != previous.display_id ||
         (sampled.position_valid && previous.position_valid &&
          (std::abs(sampled.x - previous.x) > kCursorPositionEpsilon ||
           std::abs(sampled.y - previous.y) > kCursorPositionEpsilon)));
    const bool position_update_due =
        position_changed &&
        (delivery.last_sent_time.time_since_epoch().count() == 0 ||
         now - delivery.last_sent_time >= kCursorPositionShareInterval);
    const bool heartbeat_due =
        delivery.last_sent_time.time_since_epoch().count() == 0 ||
        now - delivery.last_sent_time >= kCursorStateHeartbeatInterval;
    // A cursor-mode transition reconciles the two sides. Bypass echo
    // suppression once so the controller receives the host's real position
    // instead of a pose that may be up to 300 ms stale.
    const bool refresh_position = TakeCursorPositionRefresh(remote_id);
    // Position feedback waits for a good sample and the echo-suppression
    // interval. Appearance changes and heartbeats are independent of both.
    const bool include_position =
        sample_ok && (refresh_position || !suppress_position);
    if (shape_changed || heartbeat_due || refresh_position ||
        (include_position && (delivery.feedback_pending || position_update_due))) {
      recipients.push_back({remote_id, include_position,
                            shape_changed || heartbeat_due || refresh_position});
    }
  }
  if (recipients.empty()) return;

  sampled.seq = ++cursor_state_sequence_;
  for (const auto& recipient : recipients) {
    auto& delivery = cursor_delivery_states_[recipient.remote_id];
    CursorState outgoing = sampled;
    if (!sample_ok) {
      // Explicitly report unknown to new receivers, but retain the last
      // presentation for peers that only understand visible/shape.
      outgoing = delivery.has_sent ? delivery.last_sent : CursorState{};
      if (!delivery.has_sent) {
        outgoing.visible = true;
        outgoing.shape = RemoteCursorShape::default_cursor;
      }
      outgoing.seq = sampled.seq;
      outgoing.render_mode = sampled.render_mode;
      outgoing.hidden_reason = sampled.hidden_reason;
    }
    outgoing.position_update = recipient.include_position;
    if (!recipient.include_position) {
      // Keep legacy receivers at their last acknowledged position as well.
      // New receivers honor position_update=false and leave their optimistic
      // local position untouched.
      outgoing.position_valid =
          delivery.has_sent && delivery.last_sent.position_valid;
      outgoing.x = delivery.has_sent ? delivery.last_sent.x : 0.5f;
      outgoing.y = delivery.has_sent ? delivery.last_sent.y : 0.5f;
      outgoing.display_id = delivery.has_sent
                                ? delivery.last_sent.display_id
                                : -1;
    }

    const bool peer_supports_cursor_image =
        cursor_image_controllers.find(recipient.remote_id) !=
        cursor_image_controllers.end();
    bool attached_image = false;
    RemoteAction action{};
    action.type = ControlType::cursor_state;
    if (!peer_supports_cursor_image) {
      outgoing.image_hash = 0;
      outgoing.image_width = 0;
      outgoing.image_height = 0;
      outgoing.hotspot_x = 0;
      outgoing.hotspot_y = 0;
      outgoing.image_scale = 1.0f;
    } else if (outgoing.image_hash != 0 && !sampled_image_b64.empty() &&
               delivery.sent_image_hashes.find(outgoing.image_hash) ==
                   delivery.sent_image_hashes.end()) {
      action.cursor_image_rgba_rle_b64 = sampled_image_b64;
      attached_image = true;
    }
    action.cs = outgoing;
    const std::string message = action.to_json();
    int result = 0;
    if (recipient.reliable || attached_image) {
      result = SendControllerData(recipient.remote_id, message.c_str(),
                                  message.size(), mouse_label_.c_str());
    } else {
      result = SendControllerDataUnreliable(
          recipient.remote_id, message.c_str(), message.size(),
          data_label_.c_str());
      if (result != 0) {
        // The unreliable stream is not established yet (early negotiation or
        // a peer without the data channel): degrade to the reliable stream
        // rather than dropping cursor feedback entirely.
        result = SendControllerData(recipient.remote_id, message.c_str(),
                                    message.size(), mouse_label_.c_str());
      }
    }
    if (result != 0) {
      LOG_WARN("Send cursor state failed, ret={}", result);
      continue;
    }

    if (!delivery.has_sent ||
        delivery.last_sent.render_mode != outgoing.render_mode ||
        delivery.last_sent.hidden_reason != outgoing.hidden_reason) {
      LOG_INFO("Send cursor presentation: mode={}, reason={}",
               static_cast<int>(outgoing.render_mode),
               static_cast<int>(outgoing.hidden_reason));
    }
    delivery.last_sent = outgoing;
    delivery.has_sent = true;
    if (attached_image && outgoing.image_hash != 0) {
      if (delivery.sent_image_hashes.size() >= 64) {
        delivery.sent_image_hashes.clear();
      }
      delivery.sent_image_hashes.insert(outgoing.image_hash);
    }
    if (recipient.include_position) {
      delivery.feedback_pending = false;
    }
    delivery.last_sent_time = now;
  }
}

bool GuiApplication::RequestPasswordChange(const std::string &password) {
#ifdef _WIN32
  if (managed_host_frontend_) {
    if (!access_password::Valid(password)) return false;
    if (!SendLocalHostCommand({{"op", "password"}, {"password", password}})) {
      offline_warning_text_ = localization::signal_disconnected[localization_language_index_];
      show_offline_warning_window_ = true;
    }
    return true;
  }
#endif
  const auto notify = [](const std::string& message) {
#if defined(__linux__) && !defined(__OHOS__)
    HeadlessConsole::Instance().NotifyKey(message.c_str());
#else
    (void)message;
#endif
  };
  if (!access_password::Valid(password)) {
    notify("console_password_invalid");
    return false;
  }

  if (!peer_ || !signal_connected_) {
    offline_warning_text_ =
        localization::signal_disconnected[localization_language_index_];
    show_offline_warning_window_ = true;
    notify("console_password_offline");
    return true;
  }

  std::string request_id;
  {
    std::lock_guard<std::mutex> lock(password_change_mutex_);
    if (password_change_pending_ || credential_recovery_in_progress_) {
      notify("console_password_pending");
      return true;
    }
    request_id =
        CreatePasswordChangeRequestId(++next_password_change_request_id_);
    password_change_pending_ = true;
    password_change_result_ready_ = false;
    password_change_succeeded_ = false;
    password_change_result_uncertain_ = false;
    password_change_recovery_ = false;
    password_change_requested_at_ = std::chrono::steady_clock::now();
    pending_password_change_request_id_ = request_id;
    password_change_six_only_ = false;
  }

  const bool self_hosted = config_center_->IsSelfHosted();
  const std::string server_host =
      self_hosted ? config_center_->GetSignalServerHost()
                  : config_center_->GetDefaultServerHost();
  const int server_port =
      self_hosted ? config_center_->GetSignalServerPort()
                  : config_center_->GetDefaultSignalServerPort();
  const std::string pending_identity = std::string(client_id_) + "@" + password;
  if (!settings_.StagePendingPasswordChange(
          pending_identity, self_hosted, server_host, server_port, request_id)) {
    std::lock_guard<std::mutex> lock(password_change_mutex_);
    password_change_pending_ = false;
    pending_password_change_request_id_.clear();
    offline_warning_text_ = localization::failed[localization_language_index_];
    show_offline_warning_window_ = true;
    LOG_ERROR("Could not durably stage password change");
    notify("console_password_stage_failed");
    return true;
  }

  const nlohmann::json request = {{"type", "change_password"},
                                {"request_id", request_id},
                                {"new_password", password}};
  const std::string message = request.dump();
  if (PeerSendSignalMessage(peer_, message.data(), message.size()) != 0) {
    {
      std::lock_guard<std::mutex> lock(password_change_mutex_);
      password_change_pending_ = false;
      pending_password_change_request_id_.clear();
      offline_warning_text_ =
          localization::signal_disconnected[localization_language_index_];
      show_offline_warning_window_ = true;
    }
    if (!settings_.ClearPendingPasswordChange()) {
      LOG_WARN("Could not clear unsent pending password change");
    }
    notify("console_password_send_failed");
  } else {
    notify("console_password_submitted");
  }
  return true;
}

void GuiApplication::HandlePasswordChangeResult() {
  if (managed_host_frontend_) return;
  bool succeeded = false;
  bool uncertain = false;
  bool six_only = false;

  {
    std::lock_guard<std::mutex> lock(password_change_mutex_);
    if (password_change_pending_ && !password_change_result_ready_ &&
        std::chrono::steady_clock::now() - password_change_requested_at_ >=
            std::chrono::seconds(10)) {
      password_change_result_ready_ = true;
      password_change_succeeded_ = false;
      password_change_result_uncertain_ = true;
    }

    if (!password_change_result_ready_) {
      return;
    }

    succeeded = password_change_succeeded_;
    uncertain = password_change_result_uncertain_;
    six_only = password_change_six_only_;
    password_change_pending_ = false;
    password_change_result_ready_ = false;
    password_change_succeeded_ = false;
    password_change_result_uncertain_ = false;
    password_change_recovery_ = false;
    pending_password_change_request_id_.clear();
    password_change_six_only_ = false;
  }

  if (!succeeded) {
    if (uncertain) {
      LOG_WARN("Password change outcome is unknown; re-authenticating");
    } else {
      LOG_WARN("Password change failed");
      if (!settings_.ClearPendingPasswordChange()) {
        LOG_WARN("Could not clear rejected pending password change");
      }
    }
    const char* reason = six_only ? "当前信令服务器只允许设置 6 位访问密码。"
        : uncertain ? "密码修改结果尚未确认，正在重新连接服务器核实。"
                    : "服务器未接受密码修改，原密码保持不变。详情见日志。";
#if defined(__linux__) && !defined(__OHOS__)
    HeadlessConsole::Instance().Notify(localization::Literal(reason, localization_language_index_));
#endif
#ifdef _WIN32
    if (unattended_host_ && local_host_)
      SendLocalHostCommand({{"op", "password_change_failed"}, {"six_only", six_only}, {"uncertain", uncertain}});
#endif
    offline_warning_text_ = localization::Literal(reason, localization_language_index_);
    show_offline_warning_window_ = true;
    if (uncertain && peer_) {
      CloseConnectionPeer();
    }
    return;
  }

  if (!settings_.PromotePendingPasswordChange()) {
    // The pending credential was persisted before the request was sent, so it
    // remains sufficient for recovery even when promotion cannot be written.
    LOG_WARN("Password changed on server; pending recovery record retained");
  }

  LOG_INFO("Password changed successfully");
#if defined(__linux__) && !defined(__OHOS__)
  HeadlessConsole::Instance().NotifyKey("console_password_confirmed");
#endif
  if (peer_) {
    CloseConnectionPeer();
  }
}

void GuiApplication::HandleCredentialRecovery() {
  if (managed_host_frontend_) return;
  CredentialRecoveryAction action;
  {
    std::lock_guard<std::mutex> lock(password_change_mutex_);
    action = std::exchange(credential_recovery_action_, CredentialRecoveryAction::Idle);
    if (action == CredentialRecoveryAction::RetryActive) {
      credential_recovery_attempt_pending_ = false;
    }
  }

  if (action == CredentialRecoveryAction::ResumePending) {
    // Key authentication proves device ownership, not which password committed.
    // Replay the durable request and promote only its successful server reply.
    const bool self_hosted = config_center_->IsSelfHosted();
    std::string request_id;
    const auto identity = settings_.PendingPasswordChangeIdentity(self_hosted,
        self_hosted ? config_center_->GetSignalServerHost() : config_center_->GetDefaultServerHost(),
        self_hosted ? config_center_->GetSignalServerPort() : config_center_->GetDefaultSignalServerPort(),
        &request_id);
    const auto at = identity.find('@');
    if (!peer_ || !signal_connected_ || at == std::string::npos || request_id.empty() ||
        identity.substr(0, at) != client_id_) return;
    const auto password = identity.substr(at + 1);
    {
      std::lock_guard lock(password_change_mutex_);
      if (password_change_pending_) return;
      password_change_pending_ = true;
      password_change_result_ready_ = false;
      password_change_succeeded_ = false;
      password_change_result_uncertain_ = false;
      password_change_recovery_ = true;
      password_change_requested_at_ = std::chrono::steady_clock::now();
      pending_password_change_request_id_ = request_id;
      password_change_six_only_ = false;
    }
    const auto message = nlohmann::json{{"type", "change_password"},
        {"request_id", request_id}, {"new_password", password}}.dump();
    if (PeerSendSignalMessage(peer_, message.data(), message.size()) != 0) {
      std::lock_guard lock(password_change_mutex_);
      password_change_result_ready_ = true;
      password_change_result_uncertain_ = true;
    }
    return;
  }

  if (action == CredentialRecoveryAction::RetryActive) {
    LOG_INFO("Pending credential was not accepted; retrying active credential");
    if (peer_) {
      CloseConnectionPeer();
    }
    return;
  }

  if (action == CredentialRecoveryAction::PromotePending) {
#if defined(__linux__) && !defined(__OHOS__)
    HeadlessConsole::Instance().NotifyKey("console_password_recovered");
#endif
    if (!settings_.PromotePendingPasswordChange()) {
      LOG_WARN("Recovered credential is active but promotion remains pending");
    } else {
      LOG_INFO("Recovered password change with pending credential");
    }
  } else if (action == CredentialRecoveryAction::ClearPending) {
#if defined(__linux__) && !defined(__OHOS__)
    HeadlessConsole::Instance().NotifyKey("console_password_retained");
#endif
    if (!settings_.ClearPendingPasswordChange()) {
      LOG_WARN("Active credential recovered but pending record could not be "
               "cleared");
    } else {
      LOG_INFO("Password change was not committed; retained active credential");
    }
  } else {
    return;
  }

  std::lock_guard<std::mutex> lock(password_change_mutex_);
  credential_recovery_in_progress_ = false;
  credential_recovery_attempt_pending_ = false;
}

void GuiApplication::UpdateLocalization() {
  const int language =
      localization::detail::ClampLanguageIndex(localization_language_index_);
  if (!ui_ || ui_->localized_language == language) {
    return;
  }
#if _WIN32
  // Every Windows build can start at login for the current user. Only the
  // installed Release additionally arms the pre-login machine service, which
  // is what the hint describes.
  const bool service_autostart = SupportsServiceAutostart();
  for (const auto& main : {ui_->main, ui_->wall}) {
    main->set_service_autostart_platform(service_autostart);
    main->set_autostart_available(true);
    if (service_autostart) {
      main->set_service_autostart_hint(UiText(localization::Literal(
          "开机后无需登录即可连接；登录后继续使用同一 ID、密码和完整功能。",
          language)));
    }
  }
#endif
  ui_localization::ApplyMainWindowStrings(ui_->main, language);
  ui_localization::ApplyServerStrings(ui_->main, language);
  ui_localization::ApplyStreamWindowStrings(ui_->main, language);
  ui_localization::ApplyMainWindowStrings(ui_->wall, language);
  ui_localization::ApplyStreamWindowStrings(ui_->wall, language);
  for (const auto& main : {ui_->main, ui_->wall}) {
    main->global<ui::UiStrings>().set_host_file_transfer_label(UiText(
        language == 0 ? "被控时允许文件互传" : language == 3 ? "被控時允許檔案互傳"
                                                           : "Allow file transfers while controlled"));
  }
#ifndef __OHOS__
  ui_->update_check->SetLanguage(language);
#endif
  for (auto& [_, view] : ui_->streams)
    ui_localization::ApplyStreamWindowStrings(view.window, language);
  for (auto& [_, browser] : ui_->file_browsers)
    browser->UpdateActionLabels(language);
#if _WIN32
  if (!service_autostart) {
    // Portable and Debug builds register an ordinary per-user login entry,
    // not a machine boot service. Say so and keep the service hint hidden.
    for (const auto& main : {ui_->main, ui_->wall}) {
      main->global<ui::UiStrings>().set_autostart(
          UiText(localization::Literal("登录桌面时自启", language)));
    }
  }
#endif
  ui_->localized_language = language;
}

std::optional<bool> GuiApplication::IdPresence(
    const std::string& id, const RemoteSession* session,
    std::chrono::steady_clock::time_point now) const {
  if (session && !session->closing_ && session->connection_status_ ==
          MiniRtcConnectionStatus::MiniRtcConnectionConnected) {
    if (session->net_traffic_stats_.HasRecentPeerTraffic(now)) return true;
    return std::nullopt;
  }
  // The server reports login state, not a reply from the target. It can rule
  // out a connection but must never turn an unverified card green.
  if (device_presence_cache_.GetOnline(id, now) == false) return false;
  return std::nullopt;
}

void GuiApplication::SyncMainWindow() {
  if (!ui_) {
    return;
  }
  const auto sync_now = std::chrono::steady_clock::now();
  const bool main_visible =
      ui_->main->window().is_visible() && !ui_->main->window().is_minimized();
  const bool has_urgent_main_update =
      re_enter_remote_id_ || show_offline_warning_window_ ||
      reload_recent_connections_
#if defined(__APPLE__)
      || ui_->main_native_titlebar_attempts > 0 ||
      ui_->gallery_native_titlebar_attempts > 0
#endif
      ;
  if (!main_visible && !has_urgent_main_update &&
      ui_->last_main_window_sync != std::chrono::steady_clock::time_point{} &&
      sync_now - ui_->last_main_window_sync < 500ms) {
    return;
  }
  ui_->last_main_window_sync = sync_now;
#if _WIN32
  ConfigureWindowsWindowIcons(ui_->main->window().win32_hwnd());
#endif
#if defined(__APPLE__)
  if (ui_->main_native_titlebar_attempts > 0) {
    if (ConfigureMainWindowChrome(ui_->main->window().appkit_view())) {
      ui_->main_native_titlebar_attempts = 0;
    } else {
      --ui_->main_native_titlebar_attempts;
    }
  }
  if (ui_->gallery_native_titlebar_attempts > 0) {
    if (ConfigureMainWindowChrome(ui_->wall->window().appkit_view(), true))
      ui_->gallery_native_titlebar_attempts = 0;
    else
      --ui_->gallery_native_titlebar_attempts;
  }
#endif
  if (re_enter_remote_id_) {
    ui_->main->invoke_reset_remote_id();
    re_enter_remote_id_ = false;
  }
  ui_->main->set_local_id(UiText(FormatPeerId(client_id_)));
  if (const auto password = settings_.ChangedActivePassword(
          std::string_view(ui_->main->get_local_password()))) {
    ui_->main->set_local_password(UiText(*password));
  }
  ui_->main->set_password_visible(show_password_);
  {
    std::lock_guard<std::mutex> lock(password_change_mutex_);
    ui_->main->set_password_change_pending(password_change_pending_ || credential_recovery_in_progress_);
  }
  const bool signal_online = signal_connected_.load();
  const bool signal_reconnecting = signal_connection_indicator_.Update(signal_online);
  for (const auto& main : {ui_->main, ui_->wall}) {
#if defined(__OHOS__)
    // Only the operating system owns this setting. Never bind it to the local
    // saved checkbox or wait for an ArkTS request in this 16 ms GUI tick.
    switch (GetHarmonyAutostartStatus()) {
      case HarmonyAutostartStatus::checking: main->set_autostart_status(ui::AutostartStatus::Checking); break;
      case HarmonyAutostartStatus::enabled: main->set_autostart_status(ui::AutostartStatus::Enabled); break;
      case HarmonyAutostartStatus::disabled: main->set_autostart_status(ui::AutostartStatus::Disabled); break;
      case HarmonyAutostartStatus::unsupported: main->set_autostart_status(ui::AutostartStatus::Unsupported); break;
      case HarmonyAutostartStatus::failed: main->set_autostart_status(ui::AutostartStatus::Failed); break;
    }
#endif
    main->set_signal_connected(signal_online);
    main->set_signal_reconnecting(signal_reconnecting);
    main->set_signal_tls_error(signal_status_ ==
                                    MiniRtcSignalStatus::MiniRtcSignalTlsCertError);
    main->set_current_version(CROSSDESK_VERSION);
    main->set_settings_session_active(HasActiveSession());
  }
  if (show_offline_warning_window_) {
    ui_->main->set_offline_warning(UiText(offline_warning_text_));
    show_offline_warning_window_ = false;
  }
  if (!ui_->recent_model_signature.empty() && !reload_recent_connections_ &&
      ui_->last_recent_list_sync != std::chrono::steady_clock::time_point{} &&
      sync_now - ui_->last_recent_list_sync < 150ms) {
    return;
  }
  ui_->last_recent_list_sync = sync_now;

  // Keep this filter separate from DeskHub's current group, keyed by name so
  // adding/removing groups does not silently select a different one by index.
  const auto tr_group = [this](const char* zh) {
    return UiText(localization::Literal(zh, localization_language_index_).c_str());
  };
  std::vector<slint::SharedString> recent_groups{
      tr_group("全部设备"),
      tr_group("未分组")};
  const bool lan_mode = ui_->main->get_lan_mode();
  int recent_group_index = 0;
  if (!lan_mode && ui_->recent_group_filter) {
    if (ui_->recent_group_filter->empty()) recent_group_index = 1;
    else {
      const auto found = std::find(ui_->gallery.groups.begin(),
                                  ui_->gallery.groups.end(), *ui_->recent_group_filter);
      if (found == ui_->gallery.groups.end()) ui_->recent_group_filter.reset();
      else recent_group_index = int(found - ui_->gallery.groups.begin()) + 2;
    }
  }
  ui_->recent_filter_groups = ui_->gallery.groups;
  for (const auto& group : ui_->recent_filter_groups)
    recent_groups.push_back(UiText(group));
  const auto old_recent_groups = ui_->main->get_recent_groups();
  bool recent_groups_changed = !old_recent_groups ||
      old_recent_groups->row_count() != recent_groups.size();
  if (!recent_groups_changed)
    for (size_t i = 0; i < recent_groups.size(); ++i)
      recent_groups_changed |= old_recent_groups->row_data(i) != recent_groups[i];
  if (recent_groups_changed)
    ui_->main->set_recent_groups(
        std::make_shared<slint::VectorModel<slint::SharedString>>(recent_groups));
  ui_->main->set_recent_group_index(recent_group_index);

  // Derive group labels from the shared workspace, including devices with
  // multiple memberships. No separate grouping metadata is stored in history.
  std::unordered_map<std::string, std::string> group_labels;
  for (const auto& member : ui_->gallery.members) {
    if (member.group.empty()) continue;
    auto& label = group_labels[member.id];
    if (!label.empty()) label += " · ";
    label += member.group;
  }
  const auto presence_now = std::chrono::steady_clock::now();
  const auto presence = [&](const Thumbnail::RecentConnection& entry,
                            const RemoteSession* session) -> std::optional<bool> {
    if (entry.lan.device_id.empty())
      return IdPresence(entry.remote_id, session, presence_now);
    if (session && session->connection_status_ ==
            MiniRtcConnectionStatus::MiniRtcConnectionConnected &&
        !session->closing_ && !entry.lan.certificate_sha256.empty() &&
        session->lan_session_->channel->certificate_sha256 == entry.lan.certificate_sha256 &&
        session->net_traffic_stats_.HasRecentPeerTraffic(presence_now)) return true;
    return LanAvailable() ? lan_->RecentPresence(entry.remote_id, presence_now)
                          : std::nullopt;
  };
  const auto is_connected = [](const RemoteSession* session) {
    return session && !session->closing_ && session->connection_status_ ==
        MiniRtcConnectionStatus::MiniRtcConnectionConnected;
  };
  const auto preview_size = ui_->recent_preview_resolution.Update(
      gallery::PreviewResolution::Viewport(
          ui_->main->get_recent_preview_width(),
          ui_->main->get_recent_preview_height(),
          ui_->main->window().scale_factor()),
      gallery::PreviewResolutionDebouncer::Clock::now());
  const bool save_previews = config_center_->IsSaveRemotePreviews();
  if (!(preview_size == ui_->recent_preview_size) || !save_previews) {
    ui_->recent_preview_size = preview_size;
    ui_->recent_preview_images.clear();
  }
  std::ostringstream signature_builder;
  signature_builder << save_previews << '\n'
                    << preview_size.width << ':' << preview_size.height << '\n'
                    << lan_mode << '\n'
                    << bool(ui_->recent_group_filter) << '\0'
                    << ui_->recent_group_filter.value_or("") << '\n';
  for (const auto& [key, connection] : recent_connections_) {
    if (lan_mode != !connection.lan.device_id.empty()) continue;
    const auto session = FindRemoteSession(connection.remote_id);
    const auto online = presence(connection, session.get());
    signature_builder << key << '\0' << connection.remote_id << '\0'
                      << connection.lan.address << ':' << connection.lan.port << '\0'
                      << connection.remote_host_name << '\0'
                      << static_cast<int>(connection.platform) << '\0'
                      << settings_.RecentConnectionDisplayName(connection)
                      << '\0'
                      << group_labels[connection.remote_id] << '\0'
                      << ui_->gallery.MatchesGroup(connection.remote_id,
                                                   ui_->recent_group_filter) << '\0'
                      << online.has_value() << '\0' << online.value_or(false)
                      << '\0' << is_connected(session.get())
                      << '\n';
  }
  const std::string signature = signature_builder.str();
  if (ui_->recent_model_signature == signature) {
    return;
  }
  ui_->recent_model_signature = signature;

  std::vector<ui::RecentConnection> model;
  model.reserve(recent_connections_.size());
  for (const auto& [_, connection] : recent_connections_) {
    if (lan_mode != !connection.lan.device_id.empty()) continue;
    if (!lan_mode &&
        !ui_->gallery.MatchesGroup(connection.remote_id, ui_->recent_group_filter))
      continue;
    // Slint-generated scalar fields have no defaults. With no image,
    // has_thumbnail must remain false so the remote platform is rendered.
    ui::RecentConnection item{};
    item.remote_id = UiText(connection.remote_id);
    item.host_name = UiText(connection.remote_host_name);
    item.group_names = UiText(group_labels[connection.remote_id]);
    item.display_name =
        UiText(settings_.RecentConnectionDisplayName(connection));
    item.lan = !connection.lan.device_id.empty();
    item.endpoint =
        UiText(item.lan ? lan::FormatEndpoint(connection.lan.address,
                                              connection.lan.port)
                        : "");
    const auto session = FindRemoteSession(connection.remote_id);
    const auto online = presence(connection, session.get());
    item.online = online.value_or(false);
    item.presence_known = online.has_value();
    item.connected = is_connected(session.get());
    item.platform = UiText(HostPlatformName(connection.platform));
    item.wake_mac = UiText(connection.wake_mac_address);
    if (save_previews && !connection.image_path.empty()) {
      const auto path = connection.image_path.string();
      auto cached = ui_->recent_preview_images.find(path);
      if (cached == ui_->recent_preview_images.end()) {
        std::vector<unsigned char> rgba;
        int image_width = 0, image_height = 0;
        if (thumbnail_->DecodeImage(connection.image_path, preview_size.width,
                                    preview_size.height, &rgba, &image_width,
                                    &image_height)) {
          slint::SharedPixelBuffer<slint::Rgba8Pixel> pixels(image_width,
                                                           image_height);
          std::memcpy(pixels.begin(), rgba.data(), rgba.size());
          cached = ui_->recent_preview_images.emplace(
              path, slint::Image(std::move(pixels))).first;
        }
      }
      if (cached != ui_->recent_preview_images.end()) {
        item.thumbnail = cached->second;
        item.has_thumbnail = true;
      }
    }
    model.push_back(std::move(item));
  }
  // LoadThumbnail already orders connections by last update time. Keep that
  // order within each presence group while placing online devices first.
  std::stable_partition(
      model.begin(), model.end(),
      [](const ui::RecentConnection& connection) { return connection.online; });
  ui_->recent_model->set_vector(std::move(model));
}

void GuiApplication::SyncConnectionDialog() {
  const bool gallery_dialog = !ui_->gallery_auth_id.empty();
  const auto props = show_connection_status_window_
      ? FindRemoteSession(gallery_dialog ? ui_->gallery_auth_id : connection_dialog_target_)
      : nullptr;
  if (!props || props->connection_status_ == MiniRtcConnectionStatus::MiniRtcConnectionConnected) {
    if (props) ui_->gallery_auth_id.clear();
    show_connection_status_window_ = false;
    for (const auto& window : {ui_->main, ui_->wall}) {
      window->set_connection_pending(false);
      window->set_connection_dialog_open(false);
      window->set_connection_status_text("");
      window->set_connection_password_required(false);
      window->set_connection_validating(false);
      window->set_connection_retrying(false);
      window->set_connection_retry_after(0);
      window->set_connection_password("");
      window->set_connection_remember_password(false);
    }
    ui_->connection_password_initialized = false;
    return;
  }
  if (props->password_prompt_reset_pending_.exchange(
          false, std::memory_order_acq_rel))
    ui_->connection_password_initialized = false;

  if (ui_->connection_dialog_gallery != gallery_dialog ||
      ui_->connection_dialog_remote_id != props->remote_id_)
    ui_->connection_password_initialized = false;
  ui_->connection_dialog_gallery = gallery_dialog;
  ui_->connection_dialog_remote_id = props->remote_id_;
  auto& dialog = ui_->Window(gallery_dialog);
  auto& other = ui_->Window(!gallery_dialog);
  other->set_connection_pending(false);
  other->set_connection_dialog_open(false);
  other->set_connection_retry_after(0);
  const MiniRtcConnectionStatus status = props->connection_status_.load();
  const auto auth = props->connection_auth_.Get();
  // Only a structured AuthenticationFailed rejection proves the password was
  // wrong. The shared MiniRtc IncorrectPassword status may merely mean the
  // host requires authentication, so it must offer the initial password
  // prompt instead of claiming the user typed an incorrect password.
  const bool incorrect_password = auth.incorrect_password;
  // A join rejection (busy, throttled, expired login) is a terminal outcome
  // even when the transport status has not caught up yet. It belongs in the
  // failure lane, not in the in-flight Cancel-only lane.
  const bool join_failed =
      auth.error != MiniRtcJoinFailureKind::Unknown;
  bool terminal = false;
  switch (status) {
    case MiniRtcConnectionStatus::MiniRtcConnectionFailed:
    case MiniRtcConnectionStatus::MiniRtcConnectionDisconnected:
    case MiniRtcConnectionStatus::MiniRtcConnectionClosed:
    case MiniRtcConnectionStatus::MiniRtcConnectionNoSuchTransmissionId:
    case MiniRtcConnectionStatus::MiniRtcConnectionRemoteUnavailable:
    case MiniRtcConnectionStatus::MiniRtcConnectionIncorrectPassword:
      terminal = true;
      break;
    default:
      break;
  }
  const bool password_required =
      status == MiniRtcConnectionStatus::MiniRtcConnectionIncorrectPassword ||
      (!terminal && auth.password_required);
  // Terminal transport states outrank a stale validating flag: a missing
  // completion callback must not leave the dialog in the Cancel-only lane or
  // hide the password field behind a permanent "validating" state.
  const bool validating = auth.validating && !terminal;
  const bool pending = !password_required && props->peer_ && !join_failed &&
      !terminal &&
      (validating ||
       status == MiniRtcConnectionStatus::MiniRtcConnectionConnecting ||
       status == MiniRtcConnectionStatus::MiniRtcConnectionGathering);
  std::string text;
  if (password_required) {
    text = validating
               ? localization::validate_password[localization_language_index_]
           : incorrect_password
               ? localization::reinput_password[localization_language_index_]
               : localization::input_password[localization_language_index_];
  } else if (auth.error == MiniRtcJoinFailureKind::Throttled) {
    text = localization::connection_auth_throttled[localization_language_index_];
  } else if (auth.error == MiniRtcJoinFailureKind::Busy) {
    text = localization::connection_service_busy[localization_language_index_];
  } else if (auth.error == MiniRtcJoinFailureKind::NotAuthenticated) {
    text = localization::connection_not_authenticated[localization_language_index_];
  } else {
    text = props->lan_session_ && !props->lan_session_->error.empty()
               ? props->lan_session_->error
               : ConnectionStatusText(status, localization_language_index_);
  }
  if (auth.retry_after > 0) {
    char retry_text[256];
    std::snprintf(retry_text, sizeof(retry_text),
        localization::connection_retry_after[localization_language_index_].c_str(),
        auth.retry_after);
    text += "\n" + std::string(retry_text);
  }

  dialog->set_connection_dialog_open(true);
  dialog->set_connection_status_text(UiText(text));
  dialog->set_connection_pending(pending);
  dialog->set_connection_password_required(password_required);
  dialog->set_connection_validating(validating);
  dialog->set_connection_retry_after(auth.retry_after);
  // Disable Retry while the failed peer is being torn down or while a
  // presence probe already owns the next attempt, so repeated clicks cannot
  // create competing sessions.
  bool retry_in_flight = false;
  if (!pending) {
    retry_in_flight =
        session_cleanup_tasks_.count(props->remote_id_) != 0 ||
        pending_reconnects_.count(props->remote_id_) != 0;
    if (!retry_in_flight) {
      std::lock_guard lock(pending_presence_probe_mutex_);
      retry_in_flight = pending_presence_probe_ &&
          pending_presence_remote_id_ == props->remote_id_;
    }
  }
  dialog->set_connection_retrying(retry_in_flight);
  if (password_required && !validating &&
      !ui_->connection_password_initialized) {
    dialog->set_connection_password(props->remote_password_);
    dialog->set_connection_remember_password(props->remember_password_);
    ui_->connection_password_initialized = true;
  } else if (!password_required) {
    ui_->connection_password_initialized = false;
  }
}

void GuiApplication::SyncPlatformDialogs() {
#if _WIN32 && CROSSDESK_PORTABLE
  CheckPortableWindowsService();
  const PortableServiceInstallState state =
      portable_service_install_state_.load(std::memory_order_acquire);
  if (state == PortableServiceInstallState::succeeded) {
    portable_service_installed_ = true;
  }
  ui_->main->set_portable_service_settings_visible(true);
  ui_->main->set_portable_service_dialog_open(
      show_portable_service_install_window_);
  ui_->main->set_portable_service_suppressed_notice_open(
      show_portable_service_prompt_suppressed_window_);
  ui_->main->set_portable_service_installed(portable_service_installed_);
  ui_->wall->set_portable_service_settings_visible(true);
  ui_->wall->set_portable_service_installed(portable_service_installed_);
  ui_->main->set_portable_service_needs_repair(portable_service_needs_repair_);
  ui_->wall->set_portable_service_needs_repair(portable_service_needs_repair_);
  ui_->wall->set_portable_service_installing(
      state == PortableServiceInstallState::installing);
  ui_->main->set_portable_service_installing(
      state == PortableServiceInstallState::installing);
  ui_->main->set_portable_service_succeeded(
      state == PortableServiceInstallState::succeeded);
  const std::string* status = nullptr;
  if (state == PortableServiceInstallState::installing) {
    status = &(portable_service_needs_repair_
                   ? localization::windows_service_repairing
                   : localization::installing_windows_service)[localization_language_index_];
  } else if (state == PortableServiceInstallState::succeeded) {
    status = &(portable_service_needs_repair_
                   ? localization::windows_service_repair_success
                   : localization::windows_service_install_success)[localization_language_index_];
  } else if (state == PortableServiceInstallState::failed) {
    status = &(portable_service_needs_repair_
                   ? localization::windows_service_repair_failed
                   : localization::windows_service_install_failed)[localization_language_index_];
  }
  ui_->main->set_portable_service_status(status ? UiText(*status)
                                                : slint::SharedString{});
  if (show_portable_service_install_window_) {
    if (!ui_->portable_service_dialog_initialized) {
      ui_->main->set_portable_service_do_not_remind(
          portable_service_do_not_remind_);
      ui_->portable_service_dialog_initialized = true;
    }
  } else {
    ui_->portable_service_dialog_initialized = false;
  }
#else
  ui_->main->set_portable_service_settings_visible(false);
  ui_->main->set_portable_service_dialog_open(false);
  ui_->main->set_portable_service_suppressed_notice_open(false);
#endif
#ifdef __APPLE__
  RefreshMacPermissionStatus(false);
  const bool migration_running = mac_permission_migration_task_.valid();
  const bool permissions_pending = migration_running ||
      mac_permission_migration_failed_ || !mac_screen_recording_permission_granted_ ||
      !mac_accessibility_permission_granted_;
  // Once both TCC permissions are granted, forget the app-owned dismissal.
  // This keeps a later revocation visible after restart without ever issuing
  // a TCC request or treating the app dialog as an authorization result.
  if (!permissions_pending && mac_permission_dialog_dismissed_) {
    mac_permission_dialog_requested_ = false;
    mac_permission_dialog_dismissed_ = false;
    if (config_center_->SetMacPermissionPromptDismissed(false) != 0)
      LOG_WARN("Could not clear macOS permission prompt state");
    show_request_permission_window_ = false;
  } else if (!permissions_pending) {
    mac_permission_dialog_requested_ = false;
    show_request_permission_window_ = false;
  } else if (permissions_pending && !mac_permission_dialog_dismissed_ &&
             config_center_->IsMacPermissionPromptDismissed()) {
    // RefreshMacPermissionStatus() clears the in-memory dismissal when a
    // previously granted TCC permission is revoked. Mirror that transition
    // to config.ini so the app-owned guidance remains visible after restart.
    if (config_center_->SetMacPermissionPromptDismissed(false) != 0)
      LOG_WARN("Could not persist macOS permission prompt reset");
  }
  show_request_permission_window_ = !mac_permission_dialog_dismissed_ &&
      (mac_permission_dialog_requested_ || permissions_pending);
  ui_->main->set_mac_permission_settings_visible(true);
  ui_->wall->set_mac_permission_settings_visible(true);
  ui_->main->set_permission_migration_running(migration_running);
  ui_->main->set_permission_migration_failed(mac_permission_migration_failed_);
  ui_->main->set_permission_dialog_open(show_request_permission_window_);
  ui_->main->set_screen_recording_granted(
      mac_screen_recording_permission_granted_);
  ui_->main->set_accessibility_granted(mac_accessibility_permission_granted_);
#else
  ui_->main->set_permission_dialog_open(false);
#endif
}

#if (defined(__linux__) && !defined(__OHOS__)) && !defined(__APPLE__)
void GuiApplication::SyncXWaylandWindowActivation() {
  if (!use_xwayland_gui_) {
    SyncStreamKeyboardFocus();
    return;
  }

  const auto now = std::chrono::steady_clock::now();
  if (now - ui_->last_x11_activation_poll < 100ms) {
    return;
  }
  ui_->last_x11_activation_poll = now;

  if (!ui_->x11_focus_display) {
    ui_->x11_focus_display = XOpenDisplay(nullptr);
  }
  Display* display = ui_->x11_focus_display;
  const ::Window active_window = X11GetActiveWindow(display);
  const auto pid = active_window ? X11GetWindowProcessId(display, active_window) : std::nullopt;
  const auto title = active_window && (!pid || *pid == static_cast<unsigned long>(getpid()))
                         ? X11WindowTitle(display, active_window) : std::string{};
  ui_->main->set_window_active(title == platform::kMachineAppName);
  const bool wall_active = title == std::string(ui_->wall->get_window_title());
  ui_->wall->set_window_active(wall_active);
  if (!wall_active && !ui_->gallery_control_id.empty()) ReleaseControl();
  for (auto& [_, view] : ui_->streams) {
    const bool active = view.Visible() && title == std::string(view.window->get_session_title());
    view.window->set_window_active(active);
    SetStreamKeyboardFocus(view, active);
  }
}
#endif

void GuiApplication::SetStreamKeyboardFocus(StreamView& view, bool focused) {
  if (ui_->releasing_input) return;
  const auto& props = view.session;
  const auto& id = props->remote_id_;
  const bool local_ui = view.window->get_local_input_active();
  focused = focused && view.Visible() && props->stream_window_open_ &&
      !props->closing_ && !local_ui &&
      props->connection_status_ == MiniRtcConnectionStatus::MiniRtcConnectionConnected;
#if defined(__APPLE__)
  focused = focused && IsStreamWindowActive(view.window->window().appkit_view());
#elif defined(_WIN32)
  focused = focused && GetForegroundWindow() == view.window->window().win32_hwnd();
#elif defined(__OHOS__)
  focused = focused && IsHarmonyWindowActive(view.window->window());
#else
  focused = focused && view.window->get_video_input_focused();
#endif
  if (!focused) {
    if (ui_->gallery_control_id.empty() && controlled_remote_id_ == id) {
      UpdateStreamKeyboardFocus(false, local_ui, focus_on_stream_window_,
          [this](bool preserve_local_ui) { ReleaseControl(preserve_local_ui); });
    }
    return;
  }
  if (focus_on_stream_window_ && controlled_remote_id_ == id &&
      start_keyboard_capturer_ == props->control_mouse_) return;
  if (!controlled_remote_id_.empty()) ReleaseControl();
  controlled_remote_id_ = id;
  focus_on_stream_window_ = true;
  start_keyboard_capturer_ = props->control_mouse_;
  // The capture shortcut policy is per controlled device: switching control
  // applies that device's stored preference. Re-hooking inside is a no-op
  // unless the mode actually changed. Backends without a shortcut policy
  // ignore it, and the UI only offers the preference for Windows<->macOS.
  devices_.SetKeyboardShortcutMode(
      config_center_->GetKeyboardShortcutMode(props->device_preference_key_));
  {
    std::unique_lock lock(remote_sessions_mutex_);
    for (const auto& [_, session] : remote_sessions_)
      session->last_focused_stream_ = session == props;
    props->clipboard_allowed_ = props->control_mouse_;
  }
  if (props->control_mouse_) clipboard_.HandleLocalUpdate();
  SyncAudioPlayback();
}

bool GuiApplication::AcceptStreamInput(StreamView& view) {
  SetStreamKeyboardFocus(view, true);
  return !ui_->releasing_input && focus_on_stream_window_ && view.session->control_mouse_ &&
         controlled_remote_id_ == view.session->remote_id_;
}

void GuiApplication::SyncStreamKeyboardFocus() {
#if defined(__OHOS__)
  ui_->main->set_window_active(IsHarmonyWindowActive(ui_->main->window()));
  ui_->wall->set_window_active(IsHarmonyWindowActive(ui_->wall->window()));
#endif
  if (!ui_->gallery_control_id.empty()) {
#if defined(__APPLE__)
    if (!IsGalleryWindowActive()) ReleaseControl();
#elif defined(_WIN32)
    if (GetForegroundWindow() != ui_->wall->window().win32_hwnd()) ReleaseControl();
#elif defined(__OHOS__)
    if (!IsHarmonyWindowActive(ui_->wall->window())) ReleaseControl();
#endif
  }
#if defined(_WIN32)
  const HWND foreground = GetForegroundWindow();
#endif
  for (auto& [_, view] : ui_->streams) {
#if defined(_WIN32)
    const HWND hwnd = view.window->window().win32_hwnd();
    view.window->set_window_active(hwnd && hwnd == foreground);
#elif defined(__OHOS__)
    view.window->set_window_active(IsHarmonyWindowActive(view.window->window()));
#endif
    SetStreamKeyboardFocus(view, true);
  }
}

GuiApplication::StreamView* GuiApplication::FindStreamView(const std::string& id) {
  if (!ui_) return nullptr;
  auto it = ui_->streams.find(id);
  return it == ui_->streams.end() ? nullptr : &it->second;
}

void GuiApplication::SyncBitrateTierModels() {
  if (!ui_ || ui_->streams.empty()) return;
  const auto rows = BitrateTierRows(*config_center_);
  for (auto& [_, view] : ui_->streams) {
    view.window->set_bitrate_tier_revision(view.window->get_bitrate_tier_revision() + 1);
    ui::UpdateModelRows(*view.bitrate_tier_model, rows);
    view.window->set_bitrate_cap_index(
        view.session->custom_bitrate_enabled_.load()
            ? -1
            : BitrateTierIndex(*view.bitrate_tier_model,
                               view.session->video_bitrate_cap_bps_.load()));
  }
}

void GuiApplication::SyncStreamWindows() {
  std::map<std::string, std::shared_ptr<RemoteSession>> open;
  {
    std::shared_lock lock(remote_sessions_mutex_);
    for (const auto& [id, session] : remote_sessions_)
      if (!session->closing_ && session->stream_window_open_ && session->was_connected_)
        open.emplace(id, session);
  }
  for (auto it = ui_->streams.begin(); it != ui_->streams.end();) {
    auto session = open.find(it->first);
    if (session != open.end() && session->second == it->second.session) {
      ++it;
      continue;
    }
    if (ui_->gallery_control_id.empty() && controlled_remote_id_ == it->first)
      ReleaseControl();
    it->second.SaveSize(*config_center_);
    it = ui_->streams.erase(it);
  }
  for (const auto& [id, session] : open) {
    auto [it, created] = ui_->streams.try_emplace(id, session);
    if (created) InitializeStreamWindow(it->second);
    SyncStreamWindow(it->second);
  }
}

void GuiApplication::InitializeStreamWindow(StreamView& view) {
  auto& stream = view.window;
  if (const auto& direct = view.session->lan_session_) {
    view.endpoint = lan::FormatEndpoint(direct->target.address, direct->target.port);
    // LAN permits simultaneous connections to the same address. Give each
    // window a stable title even when the other connection closes first.
    for (const auto& [_, other] : ui_->streams)
      if (&view != &other && other.endpoint == view.endpoint)
        view.endpoint_window_number = std::max(view.endpoint_window_number,
                                               other.endpoint_window_number + 1);
  } else {
    view.endpoint = FormatPeerId(view.session->remote_id_.c_str());
  }
#if defined(__linux__) && !defined(__OHOS__)
  stream->window().set_xdg_app_id("farlink-remote-control");
  stream->set_custom_titlebar(use_xwayland_gui_);
#endif
#if defined(__APPLE__)
  stream->set_native_titlebar_control(true);
#endif
  stream->set_control_hand_cursor_supported(SupportsControlHandCursor(ui_->main->window()));
#if defined(_WIN32)
  stream->set_windows_titlebar(true);
  stream->set_overlay_font_family("Consolas");
#endif
  ui_localization::ApplyStreamWindowStrings(stream, localization_language_index_);
  stream->set_watch_mode_locked(view.session->view_only_locked_);
  stream->set_displays(view.display_model);
  stream->set_remote_resolutions(view.resolution_model);
  stream->set_stats_rows(view.stats_model);
  stream->set_bitrate_tiers(view.bitrate_tier_model);
  ui::UpdateModelRows(*view.bitrate_tier_model, BitrateTierRows(*config_center_));
  stream->set_video_quality_options(view.quality_option_model);
  {
    std::vector<ui::VideoQualityOption> initial_presets;
    for (const auto& option : BuildAvailableVideoQualityPresets({}, 0, 0)) {
      initial_presets.push_back(
          {static_cast<int>(option.preset), UiText(option.label)});
    }
    ui::UpdateModelRows(*view.quality_option_model, std::move(initial_presets));
  }
  BindNetworkOverlay(
      stream, *config_center_,
      [this](bool visible) { ApplyNetworkOverlayVisibility(visible); },
      [this](const ConfigCenter::NetworkOverlayConfig& layout) {
        ApplyNetworkOverlayLayoutToStreams(layout);
      });
  stream->set_force_relay_enabled(config_center_->IsForceRelay());
  BindStreamCallbacks(view);
  view.presenter.PrepareWindow(stream, [this, &view] {
    NotifyVideoFrameReady(*view.session);
  });
  view.presenter.SetTitlebarControlCenterCallback(
      [weak = slint::ComponentWeakHandle(stream)](float anchor_x) {
        if (auto handle = weak.lock()) {
          (*handle)->invoke_toggle_control_center_at(anchor_x);
        }
      });
  view.presenter.SetTitlebarWatchToggleCallback(
      [weak = slint::ComponentWeakHandle(stream)] {
        if (auto handle = weak.lock()) {
          (*handle)->invoke_toggle_watch_mode();
        }
      });
  view.presenter.SetTitlebarWatchState(!view.session->control_mouse_,
                                       !view.session->view_only_locked_);
  view.session->SetVideoRenderer(view.renderer);
  if (stream->get_custom_titlebar() || stream->get_windows_titlebar())
    view.normal_size.height += kWaylandTitlebarLogicalHeight;
  if (auto saved = config_center_->GetStreamWindowSize(view.session->device_preference_key_))
    view.normal_size = *saved;
  stream->window().set_size(slint::LogicalSize({
      static_cast<float>(view.normal_size.width), static_cast<float>(view.normal_size.height)}));
  // Publish the panel refresh before the host's first advertisement is
  // processed so the initial video-settings request is already clamped to a
  // tier this display can present. The transport thread only reads the atomic;
  // SDL and AppKit stay on this UI thread.
  const double refresh_hz = RefreshRateForSlintWindow(stream->window());
  if (refresh_hz > 0.0) {
    view.stream_display = DisplayForSlintWindow(stream->window());
    view.stream_refresh_hz = refresh_hz;
    view.stream_display_max_frame_rate = MaxVideoFrameRateForRefresh(refresh_hz);
    view.session->display_refresh_hz_.store(refresh_hz,
                                           std::memory_order_relaxed);
  }
  if (!view.session->device_preference_key_.empty()) {
    RestoreStreamWindowPreferences(view);
  }
}

void GuiApplication::RestoreStreamWindowPreferences(StreamView& view) {
  const auto& key = view.session->device_preference_key_;
  if (key.empty()) return;
  view.window_prefs_restored = true;
  auto& stream = view.window;

  if (view.position_attempts > 0) {
    if (auto saved = config_center_->GetStreamWindowSize(key)) {
      view.normal_size = *saved;
      stream->window().set_size(slint::LogicalSize({
          static_cast<float>(view.normal_size.width),
          static_cast<float>(view.normal_size.height)}));
    }
  }

  view.window_scale_actual = config_center_->IsWindowScaleActual(key);
  view.actual_size_applied = false;
  stream->set_window_scale_actual(view.window_scale_actual);

  const int vol = config_center_->GetAudioVolumePercent(key);
  view.audio_volume_percent = vol;
  stream->set_audio_volume_percent(static_cast<float>(vol));
  {
    std::lock_guard delivery_lock(audio_delivery_mutex_);
    devices_.SetAudioVolume(view.session->remote_id_,
                            static_cast<float>(vol) / 100.0f);
  }

  stream->set_audio_enabled(view.session->audio_capture_button_pressed_);
  stream->set_invert_scroll_enabled(
      view.session->invert_scroll_enabled_.load(std::memory_order_relaxed));
  stream->set_trackpad_pinch_zoom_enabled(
      view.session->trackpad_pinch_zoom_enabled_.load(std::memory_order_relaxed));

  stream->set_ball_docked_right(config_center_->IsFloatingBallDockedRight(key));
  if (auto ball_y = config_center_->GetFloatingBallPosY(key)) {
    stream->set_ball_pos_y(static_cast<float>(*ball_y));
  }

  if (!view.session->wall_managed_ &&
      config_center_->IsStreamFullscreenEnabled(key)) {
    view.pending_restore_fullscreen = true;
  }
}

void GuiApplication::ApplyStreamWindowActualSize(StreamView& view,
                                                 bool actual_size) {
  auto& stream = view.window;
  auto& native = stream->window();
  if (view.Fullscreen()) return;
  if (!actual_size) {
    view.actual_size_applied = false;
    native.set_size(slint::LogicalSize({
        static_cast<float>(view.normal_size.width),
        static_cast<float>(view.normal_size.height)}));
    return;
  }
  int video_w = 0;
  int video_h = 0;
  {
    std::lock_guard frame_lock(view.session->video_frame_mutex_);
    video_w = view.session->video_width_;
    video_h = view.session->video_height_;
  }
  if (video_w <= 0 || video_h <= 0) return;

  const float scale = std::max(1.0f, native.scale_factor());
  float target_w = static_cast<float>(video_w) / scale;
  float target_h = static_cast<float>(video_h) / scale;
  const float chrome_h = std::max(0.0f, stream->get_video_area_top());

  const SDL_DisplayID display = DisplayForSlintWindow(native);
  SDL_Rect usable{};
  if (display != 0 && SDL_GetDisplayUsableBounds(display, &usable)) {
#if defined(__APPLE__)
    const float max_w = static_cast<float>(usable.w);
    const float max_h = std::max(360.0f, static_cast<float>(usable.h) - chrome_h);
#else
    const float max_w = static_cast<float>(usable.w) / scale;
    const float max_h =
        std::max(360.0f, static_cast<float>(usable.h) / scale - chrome_h);
#endif
    if (target_w > max_w || target_h > max_h) {
      const float fit = std::min(max_w / target_w, max_h / target_h);
      target_w *= fit;
      target_h *= fit;
    }
  }
  const float min_w = std::max(640.0f, stream->get_minimum_window_width());
  const float min_h = std::max(360.0f, stream->get_minimum_window_height());
  const float final_w = std::max(min_w, std::round(target_w));
  const float final_h = std::max(min_h, std::round(target_h + chrome_h));
  native.set_size(slint::LogicalSize({final_w, final_h}));
  view.actual_size_applied = true;
#if defined(__APPLE__)
  NotifyVideoFrameReady(*view.session);
#endif
}
#if defined(__APPLE__)
void GuiApplication::SendSyntheticRemoteKey(RemoteSession& props, int key_value,
                                            bool down) {
  if (!props.peer_ || props.closing_.load()) return;
  const KeyFlag flag = down ? KeyFlag::key_down : KeyFlag::key_up;
  if (props.supports_binary_input_.load(std::memory_order_acquire)) {
    std::array<char, input_wire::kMaxPacketBytes> frame{};
    const uint64_t now_us = input_wire::Encoder::NowMicroseconds();
    std::size_t frame_size = 0;
    {
      std::lock_guard enc_lock(props.input_encoder_mutex_);
      frame_size = props.input_encoder_.EncodeKey(
          frame.data(), static_cast<uint16_t>(key_value), 0, false, flag,
          now_us);
    }
    if (frame_size > 0) {
      MiniRtcSendReliableDataFrame(props.peer_, frame.data(), frame_size,
                                   props.keyboard_label_.c_str());
    }
    return;
  }
  RemoteAction action{};
  action.type = ControlType::keyboard;
  action.k.key_value = key_value;
  action.k.flag = flag;
  const std::string msg = action.to_json();
  MiniRtcSendReliableDataFrame(props.peer_, msg.data(), msg.size(),
                               props.keyboard_label_.c_str());
}

void GuiApplication::SendSyntheticRemotePinchWheel(StreamView& view, float x,
                                                   float y, float pixel_delta) {
  auto& props = *view.session;
  if (!props.peer_ || props.closing_.load() || !props.control_mouse_) return;
  const float video_y = y - view.window->get_video_area_top();
  auto mapped = MapRemotePointer(props, x, video_y);
  const float rx = mapped ? mapped->x : ui_->pointer_x;
  const float ry = mapped ? mapped->y : ui_->pointer_y;
  if (props.supports_binary_input_.load(std::memory_order_acquire)) {
    std::array<char, input_wire::kMaxPacketBytes> move_frame{};
    std::array<char, input_wire::kMaxPacketBytes> scroll_frame{};
    std::size_t move_size = 0;
    std::size_t scroll_size = 0;
    const uint64_t now_us = input_wire::Encoder::NowMicroseconds();
    {
      std::lock_guard enc_lock(props.input_encoder_mutex_);
      if (mapped &&
          (!props.last_pointer_synced_ ||
           std::abs(rx - props.last_synced_pointer_x_) > 1e-4f ||
           std::abs(ry - props.last_synced_pointer_y_) > 1e-4f)) {
        move_size =
            props.input_encoder_.EncodeMoveAbs(move_frame.data(), rx, ry, now_us);
        props.last_pointer_synced_ = true;
        props.last_synced_pointer_x_ = rx;
        props.last_synced_pointer_y_ = ry;
      }
      const int steps = std::clamp(
          static_cast<int>(std::lround(pixel_delta / ScrollAccumulator::kPixelsPerNotch)),
          -10, 10);
      scroll_size = props.input_encoder_.EncodeScrollPixel(
          scroll_frame.data(), 0.0f, pixel_delta, 0,
          static_cast<int16_t>(steps == 0 ? (pixel_delta > 0 ? 1 : -1) : steps),
          now_us);
    }
    if (move_size > 0) {
      MiniRtcSendReliableDataFrame(props.peer_, move_frame.data(), move_size,
                                   props.mouse_label_.c_str());
    }
    if (scroll_size > 0) {
      MiniRtcSendReliableDataFrame(props.peer_, scroll_frame.data(), scroll_size,
                                   props.mouse_label_.c_str());
    }
    return;
  }
  RemoteAction action{};
  action.type = ControlType::mouse;
  action.m.x = rx;
  action.m.y = ry;
  action.m.s = pixel_delta > 0 ? 1 : -1;
  action.m.flag = MouseFlag::wheel_vertical;
  const std::string msg = action.to_json();
  MiniRtcSendReliableDataFrame(props.peer_, msg.data(), msg.size(),
                               props.mouse_label_.c_str());
}

void GuiApplication::HandleTrackpadControlPinch(StreamView& view, int phase,
                                                double magnification_delta,
                                                float x, float y) {
  auto& props = *view.session;
  const HostPlatform remote_platform =
      props.remote_platform_atomic_.load(std::memory_order_relaxed);
  const bool active_control =
      props.peer_ && !props.closing_.load() && props.control_mouse_ &&
      !props.watch_only_.load() && !props.view_only_locked_ &&
      props.connection_status_.load() ==
          MiniRtcConnectionStatus::MiniRtcConnectionConnected &&
      !(game_mode_active_ && game_mode_target_ == props.remote_id_);
  const auto release_ctrl = [&]() {
    view.pinch_zoom_state.End();
    if (view.pinch_ctrl_held) {
      view.pinch_ctrl_held = false;
      SendSyntheticRemoteKey(props, 0xA2 /* VK_LCONTROL */, false);
    }
  };
  if (!active_control ||
      !props.trackpad_pinch_zoom_enabled_.load(std::memory_order_relaxed)) {
    release_ctrl();
    return;
  }

  const auto pinch_phase = static_cast<MacTrackpadBridge::PinchPhase>(phase);
  if (pinch_phase == MacTrackpadBridge::PinchPhase::kEnd) {
    release_ctrl();
    return;
  }

  const auto out = (pinch_phase == MacTrackpadBridge::PinchPhase::kBegin)
                       ? view.pinch_zoom_state.Begin()
                       : view.pinch_zoom_state.Update(magnification_delta);

  if (remote_platform == HostPlatform::MacOS) {
    if (out.zoom_steps != 0) {
      const int key = out.zoom_steps > 0 ? 0xBB /* VK_OEM_PLUS */
                                         : 0xBD /* VK_OEM_MINUS */;
      const int count = std::min(4, std::abs(out.zoom_steps));
      SendSyntheticRemoteKey(props, 0x5B /* VK_LWIN / Cmd */, true);
      for (int i = 0; i < count; ++i) {
        SendSyntheticRemoteKey(props, key, true);
        SendSyntheticRemoteKey(props, key, false);
      }
      SendSyntheticRemoteKey(props, 0x5B /* VK_LWIN / Cmd */, false);
    }
    return;
  }

  // Windows / Linux hosts: hold Ctrl + vertical wheel at pointer, with
  // guaranteed Ctrl release on end/cancel/blur/disconnect.
  if (out.press_modifier && !view.pinch_ctrl_held) {
    view.pinch_ctrl_held = true;
    SendSyntheticRemoteKey(props, 0xA2 /* VK_LCONTROL */, true);
  }
  if (out.zoom_steps != 0) {
    const float pixel_delta =
        static_cast<float>(out.zoom_steps) * ScrollAccumulator::kPixelsPerNotch;
    SendSyntheticRemotePinchWheel(view, x, y, pixel_delta);
  }
  if (out.release_modifier) {
    release_ctrl();
  }
}

void GuiApplication::HandleTrackpadControlSwipe(StreamView& view,
                                                int direction) {
  auto& props = *view.session;
  if (!props.peer_ || props.closing_.load() || !props.control_mouse_ ||
      props.watch_only_.load() || props.view_only_locked_ ||
      props.connection_status_.load() !=
          MiniRtcConnectionStatus::MiniRtcConnectionConnected ||
      (game_mode_active_ && game_mode_target_ == props.remote_id_)) {
    return;
  }
  const HostPlatform remote_platform =
      props.remote_platform_atomic_.load(std::memory_order_relaxed);
  if (remote_platform == HostPlatform::MacOS) {
    const int key = direction < 0 ? 0xDB /* VK_OEM_4 '[' */
                                  : 0xDD /* VK_OEM_6 ']' */;
    SendSyntheticRemoteKey(props, 0x5B /* Cmd */, true);
    SendSyntheticRemoteKey(props, key, true);
    SendSyntheticRemoteKey(props, key, false);
    SendSyntheticRemoteKey(props, 0x5B /* Cmd */, false);
  } else {
    const int key = direction < 0 ? 0x25 /* VK_LEFT */ : 0x27 /* VK_RIGHT */;
    SendSyntheticRemoteKey(props, 0xA4 /* VK_LMENU / Alt */, true);
    SendSyntheticRemoteKey(props, key, true);
    SendSyntheticRemoteKey(props, key, false);
    SendSyntheticRemoteKey(props, 0xA4 /* VK_LMENU / Alt */, false);
  }
}
#endif
// end InitializeStreamWindow helpers

NetworkOverlayPresetAdapter& GuiApplication::OverlayPresetAdapterFor(
    bool gallery_window) {
  const size_t slot = gallery_window ? 1 : 0;
  if (!overlay_preset_adapters_[slot]) {
    auto adapter = std::make_unique<NetworkOverlayPresetAdapter>(
        *config_center_,
        [this](const ConfigCenter::NetworkOverlayConfig& config) {
          ApplyNetworkOverlayLayoutToStreams(config);
        });
    adapter->Bind(ui_->Window(gallery_window));
    adapter->Reset(localization_language_index_);
    overlay_preset_adapters_[slot] = std::move(adapter);
  }
  return *overlay_preset_adapters_[slot];
}

void GuiApplication::SyncNetworkOverlayPresetsUi(bool gallery_window) {
  if (!ui_) return;
  auto& adapter = OverlayPresetAdapterFor(gallery_window);
  // Rebind on every open: the settings draft is rebuilt from ConfigCenter and
  // a replaced window must receive the model and callbacks again.
  adapter.Bind(ui_->Window(gallery_window));
  adapter.Reset(localization_language_index_);
}

bool GuiApplication::SaveNetworkOverlayPresetsFromUi(bool gallery_window) {
  if (!ui_) return true;
  auto& main = ui_->Window(gallery_window);
  auto& adapter = OverlayPresetAdapterFor(gallery_window);
  if (adapter.Commit(localization_language_index_)) return true;
  main->set_settings_tab(2);
  main->set_settings_save_error(UiText(localization::Literal(
      "保存失败，请重试", localization_language_index_)));
  return false;
}

void GuiApplication::ApplyNetworkOverlayLayoutToStreams(
    const ConfigCenter::NetworkOverlayConfig& config) {
  if (!ui_) return;
  for (auto& [_, view] : ui_->streams) {
    ApplyNetworkOverlayLayout(view.window, config);
  }
}

void GuiApplication::ApplyNetworkOverlayVisibility(bool visible) {
  // Refresh the settings draft too, so saving unrelated settings cannot
  // undo a visibility change already made from a stream.
  ui_->main->set_show_network_overlay(visible);
  ui_->wall->set_show_network_overlay(visible);
  for (auto& [_, view] : ui_->streams) view.window->set_stats_visible(visible);
}

#if defined(__APPLE__) || defined(_WIN32)
void GuiApplication::SyncShellDropTarget(StreamView& view) {
  const auto& session = view.session;
  const auto& remote = session->remote_id_;
  if (!session->connection_established_ || session->closing_ || !view.Visible() ||
      !session->control_mouse_ || session->watch_only_ || session->view_only_locked_ ||
      view.window->get_pointer_released()) {
    if (view.shell_export && view.shell_export->id)
      transfers_.FinishShellDrag(remote, view.shell_export->id, {}, false);
    view.shell_export.reset();
    view.shell_drop.reset();
    view.shell_install_attempted = false;
    return;
  }
  if (view.shell_export && view.shell_export->outside &&
      controlled_remote_id_ != remote) {
    if (view.shell_export->id)
      transfers_.FinishShellDrag(remote, view.shell_export->id, {}, false);
    if (view.shell_drop) view.shell_drop->CancelExport();
    view.shell_export.reset();
  }
  using Press = StreamView::ExportGesture::SecondaryPress;
  if (view.shell_export && view.shell_export->deferred == Press::AwaitingSource &&
      !view.shell_export->outside) {
    auto& gesture = *view.shell_export;
    const auto hit = transfers_.ShellExportSource(remote, gesture.id);
    if (hit == shell_drag::SourceHit::Files) {
      gesture.deferred = Press::AwaitingRelease;
    } else if (hit == shell_drag::SourceHit::NoFiles) {
      const auto motion = gesture.last_motion;
      ForwardSecondaryPress(view, false);
      transfers_.FinishShellDrag(remote, gesture.id, {}, false);
      view.shell_drop->CancelExport();
      view.shell_export.reset();
      if (motion && controlled_remote_id_ == remote && ui_->pressed_mouse_buttons.count(2)) {
        SendPointerInput(0, 3, motion->x, motion->y);
      }
    }
  }
  if (view.shell_install_attempted) return;
  auto& window = view.window->window();
#if defined(__APPLE__)
  void* handle = window.appkit_view();
#else
  void* handle = window.win32_hwnd();
#endif
  if (!handle) return;
  view.shell_install_attempted = true;
  const auto target_point = [&view](float x, float y) -> std::optional<VideoPoint> {
    const auto& props = view.session;
    const auto& stream = view.window;
    y -= stream->get_video_area_top();
    if (!view.Visible() || !props->connection_established_ || props->closing_ ||
        !props->control_mouse_ || props->watch_only_ || props->view_only_locked_ ||
        !stream->get_has_frame() || stream->get_fullscreen_transitioning() ||
        stream->get_game_mouse_active() || stream->get_pointer_released() ||
        stream->invoke_is_local_control_area(x, y))
      return std::nullopt;
    std::lock_guard lock(props->video_frame_mutex_);
    const auto rect = VideoContentRect::Fit(stream->get_video_area_width(), stream->get_video_area_height(),
                                          props->video_width_, props->video_height_);
    return rect ? rect->Normalize(x, y) : std::nullopt;
  };
  view.shell_drop = shell_drag::InstallDropTarget(handle, {
      [target_point](float x, float y) { return target_point(x, y).has_value(); },
      [this, &view, target_point](std::vector<std::string> paths, float x, float y, shell_drag::Operation op) {
        const auto point = target_point(x, y);
        if (!point || paths.empty() || op == shell_drag::Operation::Cancel) return;
        if (!transfers_.ShellDragSupported(view.session->remote_id_)) {
          if (op == shell_drag::Operation::Copy) {
            for (const auto& path : paths)
              transfers_.ProcessSelectedFile(path, view.session, view.session->file_label_, view.session->remote_id_);
          }
          return;
        }
        if (!transfers_.DropLocalFiles(view.session->remote_id_, paths, view.session->selected_display_,
                                      point->x, point->y, op == shell_drag::Operation::Move)) {
          view.window->invoke_report_shell_drop_error(UiText(localization::Literal(
              "文件传输未完成。", localization_language_index_)));
        }
      }, localization_language_index_ == 0 || localization_language_index_ == 3,
      [this, &view] { return transfers_.ShellDragSupported(view.session->remote_id_); }});
  if (!view.shell_drop) LOG_WARN("Could not register the stream as a native file drop target");
}

void GuiApplication::BeginShellExport(StreamView& view) {
  auto& gesture = *view.shell_export;
  if (gesture.requested) return;
  gesture.requested = true;
  gesture.id = transfers_.BeginShellDrag(view.session->remote_id_, gesture.display,
                                        gesture.origin.x, gesture.origin.y, gesture.secondary);
}

void GuiApplication::ForwardSecondaryPress(StreamView& view, bool complete_click) {
  auto& gesture = *view.shell_export;
  using Press = StreamView::ExportGesture::SecondaryPress;
  if (gesture.deferred == Press::None) return;
  gesture.deferred = Press::None;
  const auto& session = view.session;
  if (gesture.outside || controlled_remote_id_ != session->remote_id_ ||
      !ui_->gallery_control_id.empty() || !session->control_mouse_ || session->closing_ ||
      session->watch_only_ || session->view_only_locked_ || session->selected_display_ != gesture.display) {
    return;
  }
  RemoteAction action{};
  action.type = ControlType::mouse;
  action.m.x = ui_->pointer_x = gesture.origin.x;
  action.m.y = ui_->pointer_y = gesture.origin.y;
  action.m.position = view.relative_input ? MousePosition::current : MousePosition::absolute;
  action.m.flag = MouseFlag::right_down;
  SendRemoteInput(action);
  if (complete_click) {
    action.m.flag = MouseFlag::right_up;
    SendRemoteInput(action);
  } else {
    ui_->pressed_mouse_buttons.insert(2);
  }
}

void GuiApplication::ArmShellExport(StreamView& view, VideoPoint source, bool secondary) {
  if (view.shell_export && view.shell_export->id)
    transfers_.FinishShellDrag(view.session->remote_id_, view.shell_export->id, {}, false);
  view.shell_drop->CancelExport();
  view.shell_export = StreamView::ExportGesture{source, view.session->selected_display_, secondary};
  // Sending the press first lets Finder open a context menu over the file.
  if (secondary) {
    BeginShellExport(view);
    if (view.shell_export->id)
      view.shell_export->deferred = StreamView::ExportGesture::SecondaryPress::AwaitingSource;
  }
  view.shell_drop->ArmExport(secondary, [this, &view] {
    if (!view.shell_export) return;
    view.shell_export->outside = true;
    if (controlled_remote_id_ != view.session->remote_id_ || !ui_->gallery_control_id.empty() ||
        !view.session->control_mouse_) return;
    BeginShellExport(view);
    // Cancel the drag in the remote file manager before releasing its button.
    // A plain button-up could otherwise move the file within the remote folder.
    if (!ui_->pressed_mouse_buttons.empty()) {
      if (transfers_.ShellExportSource(view.session->remote_id_, view.shell_export->id) ==
          shell_drag::SourceHit::Files) {
        keyboard_.SendWindowKey(0x1b, true, false);
        keyboard_.SendWindowKey(0x1b, false, false);
      }
      ReleasePressedInput(true);
    }
  }, [this, &view](std::string directory, shell_drag::Operation op) {
    if (!view.shell_export) return;
    if (op == shell_drag::Operation::ReleasedInside) ForwardSecondaryPress(view, true);
    const auto gesture = *view.shell_export;
    view.shell_export.reset();
    if (!gesture.id) return;
    if (!gesture.outside || op == shell_drag::Operation::Cancel ||
        view.session->selected_display_ != gesture.display || !view.session->control_mouse_ ||
        view.session->closing_ || view.session->watch_only_ || view.session->view_only_locked_)
      directory.clear();
    if (gesture.outside) LOG_INFO("File drag released: operation={}, local_folder={}",
        static_cast<int>(op), !directory.empty());
    transfers_.FinishShellDrag(view.session->remote_id_, gesture.id, std::move(directory),
                               gesture.secondary && op == shell_drag::Operation::Move);
  });
}
#endif

void GuiApplication::SyncStreamWindow(StreamView& view) {
  SyncStreamSettingsSync(view);
  auto& stream = view.window;
  const auto& props = view.session;
#if defined(__APPLE__) || defined(_WIN32)
  SyncShellDropTarget(view);
#endif
  const auto name = SessionDisplayName(props->remote_id_);
  auto title = std::string(platform::kMachineAppName) + " — " + (name.empty() ? view.endpoint : name + " (" + view.endpoint + ")");
  if (view.endpoint_window_number > 1) title += " #" + std::to_string(view.endpoint_window_number);
  stream->set_session_title(UiText(title));
#if _WIN32
  ConfigureWindowsStreamChrome(
      stream->window().win32_hwnd(),
      [weak = slint::ComponentWeakHandle(stream)] {
        if (auto handle = weak.lock()) {
          return !(*handle)->get_fullscreen_enabled();
        }
        return false;
      });
  ConfigureWindowsStreamTaskbar(stream->window().win32_hwnd());
  ConfigureWindowsWindowIcons(stream->window().win32_hwnd());
#elif defined(__APPLE__)
  if (view.chrome_attempts > 0) {
    if (ConfigureStreamWindowLiveResize(stream->window().appkit_view(),
            [weak = slint::ComponentWeakHandle(stream)](bool active) {
              if (auto handle = weak.lock()) {
                (*handle)->set_fullscreen_transitioning(active);
                return (*handle)->get_native_video_enabled();
              }
              return false;
            })) {
      view.chrome_attempts = 0;
    } else {
      --view.chrome_attempts;
    }
  }
  if (!view.mac_bridges_attached && NativeWindowReady(stream->window())) {
    if (void* appkit_view = stream->window().appkit_view()) {
      view.mac_cursor_sync.Attach(appkit_view);
      MacTrackpadBridge::Callbacks cb{};
      const std::string remote_id = props->remote_id_;
      cb.is_controlling = [this, remote_id]() {
        auto* sv = FindStreamView(remote_id);
        return sv && sv->session && sv->session->control_mouse_ &&
               !sv->window->get_local_input_active();
      };
      cb.is_watch_mode = [this, remote_id]() {
        auto* sv = FindStreamView(remote_id);
        return sv && sv->session && !sv->session->control_mouse_ &&
               !sv->window->get_local_input_active();
      };
      cb.is_game_mode = [this, remote_id]() {
        return game_mode_active_ && game_mode_target_ == remote_id;
      };
      cb.pinch_zoom_enabled = [this, remote_id]() {
        auto* sv = FindStreamView(remote_id);
        return sv && sv->session &&
               sv->session->trackpad_pinch_zoom_enabled_.load(
                   std::memory_order_relaxed);
      };
      cb.on_watch_zoom = [this, remote_id](float scale_factor, float x,
                                           float y) {
        auto* sv = FindStreamView(remote_id);
        if (!sv) return;
        const float vy = y - sv->window->get_video_area_top();
        if (vy < 0.0f || sv->window->invoke_is_local_control_area(x, vy)) return;
        sv->window->invoke_watch_zoom_by(scale_factor, x, vy);
      };
      cb.on_watch_smart_magnify = [this, remote_id](float x, float y) {
        auto* sv = FindStreamView(remote_id);
        if (!sv) return;
        const float vy = y - sv->window->get_video_area_top();
        if (vy < 0.0f || sv->window->invoke_is_local_control_area(x, vy)) return;
        sv->window->invoke_watch_smart_magnify(x, vy);
      };
      cb.on_control_pinch = [this, remote_id](MacTrackpadBridge::PinchPhase phase,
                                              double mag_delta, float x,
                                              float y) {
        auto* sv = FindStreamView(remote_id);
        if (!sv) return;
        HandleTrackpadControlPinch(*sv, static_cast<int>(phase), mag_delta, x,
                                   y);
      };
      cb.on_control_swipe_horizontal = [this, remote_id](int direction) {
        auto* sv = FindStreamView(remote_id);
        if (!sv) return;
        HandleTrackpadControlSwipe(*sv, direction);
      };
      view.mac_trackpad_bridge.Attach(appkit_view, std::move(cb));
      view.mac_bridges_attached = true;
    }
  }
  if (view.mac_bridges_attached) {
    const float vx = 0.0f;
    const float vy = stream->get_video_area_top();
    const float vw = stream->get_video_area_width();
    const float vh = stream->get_video_area_height();
    view.mac_cursor_sync.SetVideoSurfaceRect(vx, vy, vw, vh);
    view.mac_trackpad_bridge.SetVideoSurfaceRect(vx, vy, vw, vh);
  }
#endif
  if (view.position_attempts > 0 && NativeWindowReady(stream->window())) {
    if (PositionWindowAtCenter(stream->window(), ui_->main->window(),
            view.normal_size.width, view.normal_size.height,
            slint::LogicalSize({stream->get_minimum_window_width(),
                                stream->get_minimum_window_height()})))
      --view.position_attempts;
    else
      view.position_attempts = 0;
    if (view.position_attempts == 0) stream->show();
  }
  const bool visible = view.Visible();
  if (view.presenter.EnsureAttached() || (visible && !view.was_visible)) {
    NotifyVideoFrameReady(*props);
  }
  view.was_visible = visible;
  if (!view.window_prefs_restored && !props->device_preference_key_.empty()) {
    RestoreStreamWindowPreferences(view);
  }
  if (view.pending_restore_fullscreen && visible && view.position_attempts == 0) {
    view.pending_restore_fullscreen = false;
    if (!view.Fullscreen()) {
      ToggleStreamFullscreen(view);
    }
  }
  const MiniRtcConnectionStatus status = props->connection_status_.load();
  const bool compensate = config_center_->VideoGapCompensationEnabled();
  stream->set_gap_compensation_enabled(compensate);
  const int64_t epoch = props->session_observability_->connected_since_epoch_ns.load();
  SyncCursorMode(view, epoch);
  if (status == MiniRtcConnectionStatus::MiniRtcConnectionConnected && props->peer_ &&
      (view.requested_gap_compensation != compensate || view.gap_connection_epoch_ns != epoch)) {
    const auto& wire_id = props->lan_session_ ? props->lan_session_->remote_id : props->remote_id_;
    const int rc = MiniRtcSetVideoGapCompensation(props->peer_, wire_id.data(), wire_id.size(), compensate);
    view.requested_gap_compensation = compensate;
    view.gap_connection_epoch_ns = epoch;
    stream->set_gap_compensation_error(rc == 0 ? "" : "当前连接应用失败");
  }
  HostPlatform remote_platform = HostPlatform::Unknown;
  if (status == MiniRtcConnectionStatus::MiniRtcConnectionConnected) {
    std::lock_guard lock(props->remote_version_mutex_);
    remote_platform = props->remote_platform_;
  }
  const HostPlatform local_platform = LocalHostPlatform();
  const bool controlling =
      status == MiniRtcConnectionStatus::MiniRtcConnectionConnected &&
      props->control_mouse_;
  // Cross-OS keyboard controls only exist for a Windows<->macOS pair. The
  // section title, shortcut preference, Ctrl<->Command swap and secure-attention
  // rows all disappear for same-platform, unknown, Linux and mobile peers
  // rather than lingering as disabled controls. Secure attention additionally
  // requires a Windows host, so only macOS->Windows shows those rows; the wire
  // handler stays available outside these menu entries.
  stream->set_keyboard_shortcut_row_visible(
      controlling && CrossPlatformKeyboardSupported(local_platform,
                                                    remote_platform));
  stream->set_secure_attention_supported(
      controlling && SecureAttentionSupported(local_platform,
                                              remote_platform));
  const bool ctrl_cmd_swap =
      config_center_->IsCtrlCommandSwapEnabled(props->device_preference_key_);
  props->ctrl_cmd_swap_active_.store(
      CtrlCommandSwapActive(ctrl_cmd_swap, local_platform, remote_platform),
      std::memory_order_relaxed);
  stream->set_keyboard_ctrl_cmd_swap(ctrl_cmd_swap);
  stream->set_service_warning(UiText(
      status == MiniRtcConnectionStatus::MiniRtcConnectionConnected &&
              remote_platform == HostPlatform::Windows &&
              GetRemoteUnlockState(*props) == RemoteUnlockState::service_unavailable
          ? localization::remote_service_unavailable_message[localization_language_index_]
          : std::string{}));
  const bool waiting_for_frame =
      status == MiniRtcConnectionStatus::MiniRtcConnectionConnected &&
      !stream->get_has_frame();
  // Once the peer is connected, the frame-waiting hint replaces the
  // connection status. Keeping these states mutually exclusive also avoids a
  // transient overlap when both properties are synchronized in one tick.
  stream->set_status_text(UiText(
          status == MiniRtcConnectionStatus::MiniRtcConnectionConnected
              ? std::string{}
              : ConnectionStatusText(status, localization_language_index_)));
  stream->set_receiving_text(UiText(
          waiting_for_frame
              ? localization::receiving_screen[localization_language_index_]
              : std::string{}));
  stream->set_mouse_control_enabled(props->control_mouse_);
  stream->set_watch_mode_locked(props->view_only_locked_);
#if defined(_WIN32)
  stream->set_pointer_release_available(view.PointerReleaseAvailable());
#endif
  view.presenter.SetTitlebarWatchState(!props->control_mouse_,
                                       !props->view_only_locked_);
  stream->set_keyboard_shortcut_index(
      config_center_->GetKeyboardShortcutMode(props->device_preference_key_));
#ifdef __APPLE__
  stream->set_game_mouse_available(
      props->supports_relative_mouse_.load(std::memory_order_acquire) &&
      status == MiniRtcConnectionStatus::MiniRtcConnectionConnected);
  stream->set_game_mouse_active(game_mode_active_ &&
                                game_mode_target_ == props->remote_id_);
#endif
  {
    std::lock_guard lock(props->privacy_status_mutex_);
    const auto& status = props->privacy_status_;
    const uint64_t now = SDL_GetTicks();
    const auto controls = GetPrivacyControlState(
        status, props->privacy_status_received_, props->privacy_command_pending_,
        now - props->privacy_status_tick_, now - props->privacy_command_tick_);
    const bool connected =
        props->connection_status_.load() == MiniRtcConnectionStatus::MiniRtcConnectionConnected;
    stream->set_privacy_unlock_visible(connected && props->privacy_unlock_notice_);
    stream->set_privacy_can_lock(connected && props->control_mouse_ && props->privacy_desktop_available_ &&
        props->privacy_status_received_ && status.supported &&
        now - props->privacy_status_tick_ <= 5000 &&
        (!props->privacy_command_pending_ || now - props->privacy_command_tick_ >= 15000));
    stream->set_privacy_active(controls.active);
    stream->set_privacy_off(connected && controls.off);
    stream->set_privacy_unsupported(controls.unsupported);
    stream->set_privacy_visible(props->privacy_desktop_available_);
    stream->set_privacy_can_toggle(
        props->privacy_desktop_available_ && props->control_mouse_ &&
        connected && controls.can_toggle);
    const int language = localization_language_index_;
    std::string text = !connected || !props->privacy_status_received_
        ? localization::privacy_screen[language]
        : controls.unsupported ? localization::privacy_unsupported[language]
        : controls.enabled ? localization::privacy_on[language]
        : controls.off ? localization::privacy_off[language]
        : localization::privacy_screen[language];
    stream->set_privacy_status_text(UiText(text));
  }
  if (status == MiniRtcConnectionStatus::MiniRtcConnectionConnected &&
      props->control_mouse_ && !props->watch_only_.load() &&
      !props->view_only_locked_ && !props->device_preference_key_.empty()) {
    std::optional<bool> saved_privacy =
        config_center_->GetDevicePrivacyMode(props->device_preference_key_);
    if (saved_privacy.has_value()) {
      bool should_send = false;
      bool target_enable = *saved_privacy;
      {
        std::lock_guard lock(props->privacy_status_mutex_);
        if (props->privacy_status_received_ &&
            !props->saved_privacy_applied_.load(std::memory_order_relaxed)) {
          const uint64_t now = SDL_GetTicks();
          const auto controls = GetPrivacyControlState(
              props->privacy_status_, props->privacy_status_received_,
              props->privacy_command_pending_, now - props->privacy_status_tick_,
              now - props->privacy_command_tick_);
          props->saved_privacy_applied_.store(true, std::memory_order_relaxed);
          if (props->privacy_desktop_available_ && controls.can_toggle &&
              controls.active != target_enable) {
            should_send = true;
            props->privacy_command_pending_ = true;
            props->privacy_command_tick_ = now;
            props->privacy_request_revision_ = props->privacy_status_.revision;
          }
        }
      }
      if (should_send && props->peer_) {
        RemoteAction action{};
        action.type = ControlType::privacy_command;
        action.pc.flag = target_enable ? PrivacyCommandFlag::enable
                                       : PrivacyCommandFlag::disable;
        action.pc.block_local_input = true;
        const auto msg = action.to_json();
        MiniRtcSendReliableDataFrame(props->peer_, msg.data(), msg.size(),
                                     props->control_data_label_.c_str());
      }
    }
  }
  auto remote_cursor_shape = RemoteCursorShape::default_cursor;
  bool remote_cursor_active = false;
  uint64_t remote_cursor_image_hash = 0;
  uint16_t remote_cursor_img_w = 0;
  uint16_t remote_cursor_img_h = 0;
  int16_t remote_cursor_hot_x = 0;
  int16_t remote_cursor_hot_y = 0;
  float remote_cursor_scale = 1.0f;
  std::vector<uint8_t> remote_cursor_rgba;
  float remote_cursor_visual_ox = 0.0f;
  float remote_cursor_visual_oy = 0.0f;
  if (controlling) {
    std::lock_guard lock(props->remote_cursor_state_mutex_);
#if defined(_WIN32)
    remote_cursor_active = props->remote_cursor_state_received_;
    if (remote_cursor_active)
      remote_cursor_shape = props->cursor_presentation_.ResolveForWindowsStream(
          SDL_GetTicks(), remote_platform);
#else
    remote_cursor_active = view.cursor_embedded || props->remote_cursor_state_received_;
    if (remote_cursor_active)
      remote_cursor_shape = view.cursor_embedded ? RemoteCursorShape::none
          : props->cursor_presentation_.Resolve(SDL_GetTicks(), remote_platform);
#endif
    if (remote_cursor_active && !view.cursor_embedded) {
      const auto& cs = props->remote_cursor_state_;
      remote_cursor_visual_ox = cs.visual_offset_x;
      remote_cursor_visual_oy = cs.visual_offset_y;
      if (cs.image_hash != 0) {
        remote_cursor_image_hash = cs.image_hash;
        if (auto it = props->remote_cursor_images_.find(cs.image_hash);
            it != props->remote_cursor_images_.end()) {
          remote_cursor_img_w = it->second.width;
          remote_cursor_img_h = it->second.height;
          remote_cursor_hot_x = it->second.hotspot_x;
          remote_cursor_hot_y = it->second.hotspot_y;
          remote_cursor_scale = it->second.scale;
          remote_cursor_rgba = it->second.rgba;
        }
      }
    }
  }
  stream->set_remote_cursor_shape(static_cast<int>(remote_cursor_shape));
  stream->set_remote_cursor_active(remote_cursor_active);
  {
    const auto& rc_global = stream->global<ui::RemoteCursor>();
    rc_global.set_visual_offset_x(remote_cursor_visual_ox);
    rc_global.set_visual_offset_y(remote_cursor_visual_oy);
  }
#if defined(__APPLE__)
  if (view.mac_bridges_attached) {
    bool over_local_control = stream->get_local_input_active();
    if (!over_local_control) {
      if (auto pos = view.NativePointerPosition()) {
        const float vy = pos->y - stream->get_video_area_top();
        over_local_control =
            vy < 0.0f || stream->invoke_is_local_control_area(pos->x, vy);
      }
    }
    const bool adjusted_active =
        stream->global<ui::RemoteCursor>().get_adjusted() ||
        stream->global<ui::RemoteCursor>().get_outside_video();
    const bool game_active =
        game_mode_active_ && game_mode_target_ == props->remote_id_;
    const bool allow_native_cursor = controlling && visible &&
                                     remote_cursor_active &&
                                     !over_local_control && !adjusted_active &&
                                     !game_active;
    view.mac_cursor_sync.UpdateCursor(
        allow_native_cursor, remote_cursor_shape, remote_cursor_image_hash,
        remote_cursor_img_w, remote_cursor_img_h, remote_cursor_hot_x,
        remote_cursor_hot_y, remote_cursor_scale,
        remote_cursor_rgba.empty() ? nullptr : remote_cursor_rgba.data(),
        remote_cursor_rgba.size());
  }
#endif
  if (status == MiniRtcConnectionStatus::MiniRtcConnectionConnected &&
      !props->audio_capture_button_pressed_ &&
      !props->initial_audio_mute_synced_.exchange(true,
                                                  std::memory_order_relaxed)) {
    MuteRemoteAudio(props);
    SyncAudioPlayback();
  }
  stream->set_audio_enabled(props->audio_capture_button_pressed_);
  stream->set_true_color_enabled(props->true_color_444_);
  // Decision to re-request the capture tier (in either direction — a drop when
  // a constraint tightens, a rise when it relaxes), computed under the lock but
  // acted on after it is released (the send re-acquires the same mutex).
  int retier_frame_rate = 0;
  int retier_quality = 0;
  int retier_preference = 0;
  int active_video_frame_rate = 60;
  {
    std::lock_guard lock(props->video_settings_mutex_);
    if (props->video_settings_pending_ &&
        SDL_GetTicks() - props->video_settings_request_tick_ > 5000) {
      props->video_settings_pending_ = false;
      props->video_settings_failed_ = true;
      const auto request_id = props->video_settings_.request_id;
      props->video_settings_ = props->applied_video_settings_;
      props->video_settings_.request_id = request_id;
    }
    stream->set_video_settings_enabled(status == MiniRtcConnectionStatus::MiniRtcConnectionConnected &&
                                     props->video_settings_supported_);
    stream->set_high_fps_supported(props->high_fps_supported_.load());
    {
      // Recompute the display id each tick (cheap) and only re-derive the
      // refresh rate / max tier when the window actually moves to a different
      // display — SDL cannot emit a display-change event for a winit window, so
      // the screen-change re-evaluation is driven by this id comparison.
      const SDL_DisplayID display = DisplayForSlintWindow(stream->window());
      const bool display_changed = display != view.stream_display;
      if (display_changed) {
        view.stream_display = display;
        view.stream_refresh_hz = RefreshRateForSlintWindow(stream->window());
        view.stream_display_max_frame_rate =
            MaxVideoFrameRateForRefresh(view.stream_refresh_hz);
        props->display_refresh_hz_.store(view.stream_refresh_hz,
                                         std::memory_order_relaxed);
      }
      stream->set_display_max_frame_rate(view.stream_display_max_frame_rate);
      // Re-evaluate the capture tier whenever a constraint it depends on
      // changes: the display-derived max tier OR the peer capability. Either
      // can become available at a different moment (the display is detectable
      // on the first tick, capability only after negotiation), so keying only
      // on the display transition would miss the session-start clamp. The
      // decision itself is the pure VideoFrameRateRerequestDecision, driven by
      // the per-session requested tier — never the clamped active tier — so the
      // wire rate converges toward the user's intent in BOTH directions: it
      // drops when a constraint tightens and rises again when it relaxes.
      //
      // Consume the constraint change only when it can actually be evaluated.
      // If a settings request is still in flight (as the initial session-start
      // request is right after capability negotiation) the evaluation defers —
      // leaving the constraint marked changed so it re-fires once the reply
      // arrives — rather than dropping the clamp on the floor.
      const int capability = props->high_fps_supported_.load() ? 1 : 0;
      const bool constraint_changed =
          capability != view.stream_constraint_capability ||
          view.stream_display_max_frame_rate != view.stream_constraint_max_frame_rate;
      if (constraint_changed && !props->video_settings_pending_ &&
          props->video_settings_supported_) {
        view.stream_constraint_capability = capability;
        view.stream_constraint_max_frame_rate = view.stream_display_max_frame_rate;
        const auto tier = VideoFrameRateRerequestDecision(
            props->requested_video_frame_rate_, props->video_settings_.frame_rate,
            props->video_settings_pending_, props->video_settings_supported_,
            props->high_fps_supported_.load(), view.stream_refresh_hz);
        if (tier.has_value()) {
          retier_frame_rate = *tier;
          retier_quality = props->video_settings_.quality;
          retier_preference = props->video_settings_.preference;
        }
      }
    }
    stream->set_video_settings_feedback(UiText(
        props->video_settings_failed_
            ? localization::video_settings_failed[localization_language_index_] : ""));
    stream->set_video_quality_index(props->video_settings_.quality);
    stream->set_frame_rate_index(VideoFrameRateIndex(props->video_settings_.frame_rate));
    stream->set_adaptation_policy_index(props->video_settings_.preference);
    active_video_frame_rate =
        props->applied_video_settings_.frame_rate > 0
            ? props->applied_video_settings_.frame_rate
            : props->video_settings_.frame_rate;
    stream->set_bitrate_cap_enabled(
        status == MiniRtcConnectionStatus::MiniRtcConnectionConnected &&
        props->preview_subscription_supported_.load() &&
        props->preview_bandwidth_supported_.load());
    if (!props->device_preference_key_.empty() &&
        !props->bitrate_cap_seeded_.exchange(true)) {
      const bool custom_enabled =
          config_center_->IsCustomBitrateEnabled(props->device_preference_key_);
      const int custom_mbps = BitrateCapPreset::ClampCustomMbps(
          config_center_->GetCustomBitrateMbps(props->device_preference_key_));
      const int cap_bps = custom_enabled
                              ? custom_mbps * 1'000'000
                              : config_center_->GetVideoBitrateCapBps(
                                    props->device_preference_key_);
      props->custom_bitrate_enabled_.store(custom_enabled);
      props->custom_bitrate_mbps_.store(custom_mbps);
      props->video_bitrate_cap_bps_.store(cap_bps);
      if (cap_bps > 0) props->preview_needs_sync_ = true;
    }
    if (!props->device_preference_key_.empty() &&
        !props->quality_preset_seeded_.exchange(true)) {
      const int saved_preset =
          config_center_->GetVideoQualityPreset(props->device_preference_key_);
      const bool saved_adaptive =
          config_center_->IsAdaptiveResolutionEnabled(props->device_preference_key_);
      props->video_quality_preset_.store(saved_preset);
      props->adaptive_resolution_.store(saved_adaptive);
      const int quality =
          VideoQualityPresetWireQuality(ClampVideoQualityPreset(saved_preset));
      const int preference = EffectiveDegradationPreference(
          props->video_settings_.frame_rate, std::optional<bool>(saved_adaptive));
      if (saved_preset != 0 || saved_adaptive) {
        retier_quality = quality;
        retier_frame_rate = props->video_settings_.frame_rate;
        retier_preference = preference;
        props->preview_needs_sync_ = true;
      }
    }
    stream->set_video_quality_preset_index(props->video_quality_preset_.load());
    stream->set_adaptive_resolution_enabled(props->adaptive_resolution_.load());
    const bool custom_bitrate_active = props->custom_bitrate_enabled_.load();
    stream->set_custom_bitrate_enabled(custom_bitrate_active);
    stream->set_custom_bitrate_mbps(props->custom_bitrate_mbps_.load());
    stream->set_high_bitrate_supported(props->high_bitrate_supported_.load());
    stream->set_bitrate_cap_index(
        custom_bitrate_active
            ? -1
            : BitrateTierIndex(*view.bitrate_tier_model,
                               props->video_bitrate_cap_bps_.load()));
    stream->set_force_relay_enabled(config_center_->IsForceRelay());
    stream->set_host_mute_supported(
        props->control_mouse_ && status == MiniRtcConnectionStatus::MiniRtcConnectionConnected &&
        props->host_mute_supported_.load());
    stream->set_host_mute_enabled(props->host_mute_requested_.load());
  }
  // Act on the re-tier decision now that video_settings_mutex_ is released —
  // SendVideoSettingsRequest re-acquires it, so it must not run under the lock.
  if (retier_frame_rate != 0) {
    SendVideoSettingsRequest(*props, retier_quality, retier_frame_rate,
                             retier_preference, props->adaptive_resolution_.load());
  }
  view.ObserveWindowState();
  const bool observed_fs = view.Fullscreen();
  if (visible && view.position_attempts == 0 &&
      !view.pending_restore_fullscreen &&
      observed_fs != view.last_observed_fullscreen) {
    view.last_observed_fullscreen = observed_fs;
    if (!props->wall_managed_ && !props->device_preference_key_.empty()) {
      config_center_->SetStreamFullscreenEnabled(props->device_preference_key_,
                                                 observed_fs);
    }
  }
  std::vector<slint::SharedString> displays;
  {
    std::lock_guard lock(props->remote_version_mutex_);
    displays.reserve(props->display_info_list_.size());
    for (size_t index = 0; index < props->display_info_list_.size(); ++index) {
      displays.emplace_back(UiText(localization::FormatDisplayLabel(
          index, props->display_info_list_[index].name,
          localization_language_index_)));
    }
    if (props->selected_display_ >= int(displays.size())) props->selected_display_ = 0;
  }
  ui::UpdateModelRows(*view.display_model, std::move(displays));
  stream->set_selected_display(props->selected_display_);
  if (status == MiniRtcConnectionStatus::MiniRtcConnectionConnected &&
      view.display_model->row_count() > 1 &&
      !props->device_preference_key_.empty() &&
      !props->saved_display_applied_.exchange(true, std::memory_order_relaxed)) {
    const int saved_display =
        config_center_->GetSelectedDisplay(props->device_preference_key_);
    if (saved_display >= 0 &&
        saved_display < static_cast<int>(view.display_model->row_count()) &&
        saved_display != props->selected_display_) {
      SwitchStreamDisplay(view, saved_display);
    }
  }
  {
    std::lock_guard lock(props->display_resolution_mutex_);
    auto& state = props->display_resolution_;
    state.Expire(SDL_GetTicks());
    view.resolution_choices = {};
    int selected = -1;
    std::vector<slint::SharedString> resolutions;
    for (const auto& display : state.displays) {
      if (display.display_id != props->selected_display_) continue;
      view.resolution_choices = display;
      for (const auto& mode : display.modes) {
        if (mode == display.current) selected = int(resolutions.size());
        resolutions.emplace_back(UiText(FormatResolution(mode.width, mode.height)));
      }
      break;
    }
    const bool visible = status == MiniRtcConnectionStatus::MiniRtcConnectionConnected &&
                         !resolutions.empty();
    ui::UpdateModelRows(*view.resolution_model, std::move(resolutions));
    stream->set_remote_resolution_visible(visible);
    stream->set_remote_resolution_enabled(visible && props->control_mouse_ && !state.pending);
    stream->set_remote_resolution_index(selected);
    stream->set_remote_resolution_feedback(UiText(
        state.failed ? localization::video_settings_failed[localization_language_index_] : ""));
    int current_video_w = 0;
    int current_video_h = 0;
    {
      std::lock_guard frame_lock(props->video_frame_mutex_);
      current_video_w = props->video_width_;
      current_video_h = props->video_height_;
    }
    if (view.window_scale_actual && !view.actual_size_applied &&
        current_video_w > 0 && current_video_h > 0 &&
        view.position_attempts == 0 && !view.Fullscreen()) {
      ApplyStreamWindowActualSize(view, true);
    }
    const auto available_presets = BuildAvailableVideoQualityPresets(
        view.resolution_choices, current_video_w, current_video_h);
    std::vector<ui::VideoQualityOption> preset_rows;
    preset_rows.reserve(available_presets.size());
    for (const auto& option : available_presets) {
      preset_rows.push_back(
          {static_cast<int>(option.preset), UiText(option.label)});
    }
    ui::UpdateModelRows(*view.quality_option_model, std::move(preset_rows));
    if (!available_presets.empty()) {
      stream->set_original_quality_label(UiText(available_presets.front().label));
    }
    const auto active_source = ActiveDisplayResolution(
        view.resolution_choices, current_video_w, current_video_h);
    const auto effective_preset = NormalizeVideoQualityPresetForSource(
        ClampVideoQualityPreset(props->video_quality_preset_.load()),
        active_source.width, active_source.height);
    stream->set_video_quality_preset_index(static_cast<int>(effective_preset));
  }
  const auto stats_now = std::chrono::steady_clock::now();
  const bool stats_visible_now = stream->get_stats_visible();
  const bool overlay_enabled_now = stats_visible_now;
  const auto stats_ui_interval =
      stats_visible_now ? 250ms : 500ms;
  const bool stats_ui_due =
      view.last_stats_ui_sync == std::chrono::steady_clock::time_point{} ||
      status != view.last_stats_status ||
      stats_visible_now != view.last_stats_visible ||
      overlay_enabled_now != view.last_overlay_enabled ||
      localization_language_index_ != view.last_stats_language ||
      stats_now - view.last_stats_ui_sync >= stats_ui_interval;
  if (!stats_ui_due) {
#if defined(_WIN32) || defined(__APPLE__)
    view.RefreshPointerCursor();
#endif
    return;
  }
  view.last_stats_ui_sync = stats_now;
  view.last_stats_status = status;
  view.last_stats_visible = stats_visible_now;
  view.last_overlay_enabled = overlay_enabled_now;
  view.last_stats_language = localization_language_index_;

  const auto net = props->net_traffic_stats_.Load();
  const auto codecs = props->net_traffic_stats_.LoadVideoCodecs();
  stream->set_stats_encoder(UiText(
      status == MiniRtcConnectionStatus::MiniRtcConnectionConnected && !codecs.remote_encoder.empty()
          ? codecs.remote_encoder : "—"));
  stream->set_stats_decoder(UiText(
      status == MiniRtcConnectionStatus::MiniRtcConnectionConnected && !codecs.local_decoder.empty()
          ? codecs.local_decoder : "—"));
  stream->set_stats_encryption_enabled(
      status == MiniRtcConnectionStatus::MiniRtcConnectionConnected && net.srtp_active);
  std::vector<ui::NetworkStatsRow> stats_rows;
  stats_rows.reserve(4);
  const auto append_stats_row = [&](const std::string& label,
                                    const auto& inbound, const auto& outbound) {
    ui::NetworkStatsRow row;
    row.label = UiText(label);
    row.inbound = UiText(FormatBitrate(inbound.bitrate));
    row.outbound = UiText(FormatBitrate(outbound.bitrate));
    row.loss_rate = UiText(FormatLossRate(inbound.loss_rate));
    stats_rows.push_back(std::move(row));
  };
  append_stats_row(localization::video[localization_language_index_],
                   net.video_inbound_stats, net.video_outbound_stats);
  append_stats_row(localization::audio[localization_language_index_],
                   net.audio_inbound_stats, net.audio_outbound_stats);
  append_stats_row(localization::data[localization_language_index_],
                   net.data_inbound_stats, net.data_outbound_stats);
  append_stats_row(localization::total[localization_language_index_],
                   net.total_inbound_stats, net.total_outbound_stats);
  ui::UpdateModelRows(*view.stats_model, std::move(stats_rows));
  {
    std::lock_guard lock(props->video_frame_mutex_);
    if (props->video_width_ != view.presented_video_width ||
        props->video_height_ != view.presented_video_height) {
      stream->set_stats_resolution(
          UiText(FormatResolution(props->video_width_, props->video_height_)));
      view.presented_video_width = 0;
      view.presented_video_height = 0;
    }
  }
  const auto mode = props->traversal_mode_.load();
  const bool direct = mode == MiniRtcTraversalP2P &&
                      status == MiniRtcConnectionConnected;
  const std::string connection_mode_text =
      mode == MiniRtcTraversalP2P
          ? localization::connection_mode_direct[localization_language_index_]
          : mode == MiniRtcTraversalRelay
              ? localization::connection_mode_relay[localization_language_index_] : "—";
  stream->set_stats_connection_mode(UiText(connection_mode_text));
  stream->set_stats_local_endpoint(UiText(direct ? net.local_endpoint : ""));
  stream->set_stats_remote_endpoint(UiText(direct ? net.remote_endpoint : ""));

  const bool stats_visible = stream->get_stats_visible();
  const auto fps_now = std::chrono::steady_clock::now();
  const auto display_rtt = props->net_traffic_stats_.SmoothedRttMs(fps_now);
  bool refresh_stats = false;
  if (!stats_visible) {
    props->stats_refresh_time_ = {};
  } else if (props->stats_refresh_time_.time_since_epoch().count() == 0) {
    props->stats_refresh_time_ = fps_now;
    refresh_stats = true;
  } else {
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                             fps_now - props->stats_refresh_time_)
                             .count();
    if (elapsed >= 1000) {
      props->stats_refresh_time_ = fps_now;
      refresh_stats = true;
    }
  }
  if (view.renderer && view.renderer->PresentsIndependently()) {
    const auto drained = view.presenter.DrainIndependentPresentation();
    if (drained.width > 0 && drained.height > 0 &&
        (drained.width != view.presented_video_width ||
         drained.height != view.presented_video_height)) {
      view.presented_video_width = drained.width;
      view.presented_video_height = drained.height;
      stream->set_frame_aspect(
          static_cast<float>(drained.width) / drained.height);
      stream->set_stats_resolution(
          UiText(FormatResolution(drained.width, drained.height)));
    }
    for (const auto ts : drained.presented_timestamps) {
      props->display_fps_.RecordPresentedFrame(ts);
    }
  }
  gui_detail::DisplayFpsEstimator::Input fps_input{};
  fps_input.connected =
      status == MiniRtcConnectionStatus::MiniRtcConnectionConnected;
  fps_input.has_frame = stream->get_has_frame();
  fps_input.target_fps = active_video_frame_rate;
  fps_input.display_refresh_hz = view.stream_refresh_hz;
  fps_input.selected_display = props->selected_display_;
  fps_input.has_net_report = props->net_traffic_stats_.HasRecentReport(fps_now);
  fps_input.has_recent_rtt = display_rtt.has_value();
  fps_input.peer_traffic_live =
      props->net_traffic_stats_.HasRecentPeerTraffic(fps_now);
  fps_input.video_loss_rate = net.video_inbound_stats.loss_rate;
  fps_input.video_bitrate_bps = net.video_inbound_stats.bitrate;
  fps_input.video_rtp_packets = net.video_inbound_stats.rtp_packet_count;
  props->fps_ = props->display_fps_.Sample(fps_input, fps_now);
  stream->set_stats_fps(UiText(std::to_string(props->fps_)));
  if (!stats_visible ||
      status != MiniRtcConnectionStatus::MiniRtcConnectionConnected) {
    props->video_latency_snapshot_.reset();
    props->inter_present_snapshot_.reset();
    props->inter_present_window_snapshot_ = {};
    props->stage_snapshot_ = {};
  } else if (refresh_stats) {
    props->video_latency_snapshot_ = props->video_latency_->Get(fps_now);
    props->inter_present_snapshot_ = props->video_latency_->TakeInterPresentGapStats();
    props->inter_present_window_snapshot_ = props->video_latency_->TakeInterPresentWindow();
    props->stage_snapshot_ = props->video_latency_->TakeStageSnapshot();
  }
  const auto& latency = props->video_latency_snapshot_;
  stream->set_stats_video_latency(UiText(
          latency ? std::to_string(
                        static_cast<int>(std::lround(latency->average_ms))) +
                        " ms"
                  : "—"));
  const bool rtt_available = stats_visible &&
                            status == MiniRtcConnectionStatus::MiniRtcConnectionConnected &&
                            display_rtt.has_value();
  std::string connection_latency = "—";
  if (rtt_available) {
    connection_latency =
        *display_rtt < 1
            ? "<1 ms"
            : std::to_string(static_cast<int>(std::lround(*display_rtt))) + " ms";
  }
  stream->set_stats_connection_latency(UiText(connection_latency));
  // Compact health summary for the control center row and the pill over the
  // video. Quality drives only the indicator colour; the numbers stay the
  // same values the full panel renders.
  const float total_loss = net.total_inbound_stats.loss_rate;
  if (rtt_available) {
    stream->set_network_summary(UiText(
        connection_latency + " · " + FormatLossRate(total_loss) + " · " +
        connection_mode_text));
    int quality = 1;
    if (*display_rtt > 150.0 || total_loss > 0.05f) {
      quality = 3;
    } else if (*display_rtt > 80.0 || total_loss > 0.01f) {
      quality = 2;
    }
    stream->set_network_quality(quality);
  } else {
    stream->set_network_summary(UiText(""));
    stream->set_network_quality(0);
  }
  // Customizable monospace network overlay. Composes only the fields enabled
  // by the user, in either vertical multi-line or compact horizontal format.
  if (overlay_enabled_now) {
    char clock_text[16] = "--:--:--";
    if (stream->get_overlay_show_clock()) {
      const std::time_t now_wall = std::time(nullptr);
      std::tm local_tm{};
#ifdef _WIN32
      const bool have_local_time = localtime_s(&local_tm, &now_wall) == 0;
#else
      const bool have_local_time = localtime_r(&now_wall, &local_tm) != nullptr;
#endif
      if (have_local_time) {
        std::strftime(clock_text, sizeof(clock_text), "%H:%M:%S", &local_tm);
      }
    }
    std::string resolution_short;
    {
      std::lock_guard lock(props->video_frame_mutex_);
      const int vw = props->video_width_;
      const int vh = props->video_height_;
      if (vw >= 3840) resolution_short = "4K";
      else if (vw >= 2560) resolution_short = "2K";
      else if (vw >= 1920) resolution_short = "1080P";
      else if (vw > 0) resolution_short = std::to_string(vw) + "x" + std::to_string(vh);
      else resolution_short = "—";
    }
    std::string tier_short = "auto";
    {
      const int cap_bps = props->video_bitrate_cap_bps_.load();
      if (cap_bps > 0) {
        tier_short = std::to_string(cap_bps / 1'000'000) + "M";
      }
    }
    char loss_text[16];
    std::snprintf(loss_text, sizeof(loss_text), "%.1f%%", total_loss * 100.0f);

    std::vector<std::string> parts;
    if (stream->get_overlay_show_clock()) parts.emplace_back(clock_text);
    if (stream->get_overlay_show_transport()) parts.emplace_back(connection_mode_text);
    if (stream->get_overlay_show_fps()) parts.emplace_back(std::to_string(props->fps_) + " fps");
    if (stream->get_overlay_show_bitrate()) parts.emplace_back(FormatBitrate(net.total_inbound_stats.bitrate));
    if (stream->get_overlay_show_rtt()) parts.emplace_back(connection_latency);
    if (stream->get_overlay_show_frame_latency()) {
      parts.emplace_back(
          (latency ? std::to_string(static_cast<int>(std::lround(latency->average_ms)))
                   : std::string("—")) + " ms frm.");
    }
    if (stream->get_overlay_show_loss()) parts.emplace_back(std::string(loss_text) + " loss");
    if (stream->get_overlay_show_resolution_tier()) parts.emplace_back(resolution_short + " " + tier_short);
    if (stream->get_overlay_show_codec()) {
      parts.emplace_back(
          (!codecs.remote_encoder.empty() ? codecs.remote_encoder : "—") + " / " +
          (!codecs.local_decoder.empty() ? codecs.local_decoder : "—"));
    }
    if (stream->get_overlay_show_endpoints() && direct && net.remote_endpoint[0] != '\0') {
      parts.emplace_back(net.remote_endpoint);
    }
    const char* sep = stream->get_overlay_layout_mode() == 1 ? "  |  " : "\n";
    std::string overlay;
    for (size_t i = 0; i < parts.size(); ++i) {
      if (i > 0) overlay += sep;
      overlay += parts[i];
    }
    stream->set_network_overlay_text(UiText(overlay));
  }
  // D8 inter-presentation freeze metrics. All four render as unavailable
  // until the first two presentations exist: zero intervals means no
  // measured cadence at all, and reporting zeros there would read as a
  // perfectly smooth stream. The rate uses the exact measured window as its
  // denominator, same formula as the teardown summary line.
  const auto& gaps = props->inter_present_snapshot_;
  std::string freeze_count = "—";
  std::string freezes_per_min = "—";
  std::string freeze_max = "—";
  std::string interval_p95 = "—";
  if (gaps && gaps->intervals > 0) {
    freeze_count = std::to_string(gaps->gap_count);
    double window_ms = 0;
    const auto& present_window = props->inter_present_window_snapshot_;
    if (present_window.first && present_window.last &&
        *present_window.last > *present_window.first) {
      window_ms = std::chrono::duration<double, std::milli>(
                      *present_window.last - *present_window.first)
                      .count();
    }
    if (window_ms > 0) {
      const double rate = gaps->gap_count * 60000.0 / window_ms;
      char rate_buf[24];
      // One decimal below 10/min, integer above: the badge is glanceable,
      // not a precision readout.
      std::snprintf(rate_buf, sizeof(rate_buf), rate < 10 ? "%.1f" : "%.0f", rate);
      freezes_per_min = rate_buf;
    }
    if (gaps->gap_count > 0)
      freeze_max = std::to_string(static_cast<int>(std::lround(gaps->gap_max_ms))) + " ms";
    interval_p95 = std::to_string(static_cast<int>(std::lround(gaps->ApproxP95IntervalMs()))) + " ms";
  }
  stream->set_stats_freeze_count(UiText(freeze_count));
  stream->set_stats_freezes_per_min(UiText(freezes_per_min));
  stream->set_stats_freeze_max(UiText(freeze_max));
  stream->set_stats_interval_p95(UiText(interval_p95));
  // Jitter-buffer target delays come from the media pipeline report; a
  // negative value means the transport does not expose the metric yet.
  const auto [video_delay_ms, audio_delay_ms] = props->net_traffic_stats_.LoadMediaTiming();
  const auto format_delay = [](double ms) {
    return ms >= 0 ? std::to_string(static_cast<int>(std::lround(ms))) + " ms" : std::string("—");
  };
  stream->set_stats_video_jitter(UiText(
      status == MiniRtcConnectionStatus::MiniRtcConnectionConnected ? format_delay(video_delay_ms) : "—"));
  stream->set_stats_audio_jitter(UiText(
      status == MiniRtcConnectionStatus::MiniRtcConnectionConnected ? format_delay(audio_delay_ms) : "—"));
  // D8 per-stage attribution: decode/render rolling means, with the dominant
  // bottleneck tag appended to the render reading only when the classifier
  // flags a real degradation — a healthy pipeline shows bare numbers, per the
  // no-prose UI copy rule the tag is the bare machine-readable stage name.
  const auto& stage = props->stage_snapshot_;
  const bool stats_live = status == MiniRtcConnectionStatus::MiniRtcConnectionConnected;
  const auto format_stage = [](double mean_ms) {
    if (mean_ms < 0) return std::string("—");
    char buf[24];
    std::snprintf(buf, sizeof(buf), "%.1f ms", mean_ms);
    return std::string(buf);
  };
  std::string decode_text = "—";
  std::string render_text = "—";
  if (stats_live && stats_visible) {
    decode_text = format_stage(stage.decode.mean_ms);
    render_text = format_stage(stage.render.mean_ms);
    const auto bottleneck = ClassifyLatencyBottleneck(
        display_rtt.value_or(-1), video_delay_ms,
        stage.decode.mean_ms, stage.render.mean_ms);
    if (bottleneck != LatencyBottleneck::none)
      render_text += std::string(" · ") + LatencyBottleneckName(bottleneck);
  }
  stream->set_stats_decode_ms(UiText(decode_text));
  stream->set_stats_render_ms(UiText(render_text));
  if (refresh_stats && status == MiniRtcConnectionStatus::MiniRtcConnectionConnected) {
    LOG_DEBUG("Latency stats: remote={} video_ms={} video_samples={} video_endpoint={} "
              "rtt_raw_ms={} rtt_display_ms={}",
              props->remote_id_, latency ? latency->average_ms : -1,
              latency ? latency->samples : 0,
              !latency ? "unavailable" : latency->estimated ? "estimated" : "presented",
              net.rtt_ms,
              display_rtt.value_or(-1));
  }
#if defined(_WIN32) || defined(__APPLE__)
  view.RefreshPointerCursor();
#endif
}

void GuiApplication::SyncVideoFrameGapStats() {
  const auto now = VideoLatencyFrame::Clock::now();
  const bool log = last_video_frame_gap_log_time_ ==
                       VideoLatencyFrame::Clock::time_point{} ||
      now - last_video_frame_gap_log_time_ >= std::chrono::seconds(5);
  if (log) last_video_frame_gap_log_time_ = now;
  std::shared_lock lock(remote_sessions_mutex_);
  for (const auto& [id, props] : remote_sessions_) {
    if (!props) continue;
    const bool paused = props->preview_subscription_supported_ &&
                        props->preview_requested_.fps == 0;
    const auto* view = FindStreamView(id);
    const bool active = view && view->Visible() && !props->closing_ && !paused &&
        props->connection_status_ == MiniRtcConnectionStatus::MiniRtcConnectionConnected;
    LogVideoFrameDiagnostics(id,
        props->video_latency_->SetFrameGapTrackingEnabled(
            active, props->selected_display_, now));
    if (active && log) {
      LogVideoFrameDiagnostics(id, props->video_latency_->TakeDiagnostics(now));
    }
  }
}

void GuiApplication::SyncStreamVideoFrame(
    StreamView& view, std::optional<double> timer_lateness_ms) {
  const auto& props = view.session;
  props->video_latency_->RecordRenderTick(timer_lateness_ms);

  SlintVideoPresenter::Frame frame;
  {
    std::lock_guard lock(props->video_frame_mutex_);
    frame.nv12 = props->front_frame_;
    frame.width = props->video_width_;
    frame.height = props->video_height_;
    frame.sequence = props->video_frame_sequence_;
    frame.timing = props->video_frame_timing_;
  }

  const auto result = view.presenter.Present(frame);
  if (result.width > 0 && result.height > 0 &&
      (result.width != view.presented_video_width ||
       result.height != view.presented_video_height)) {
    view.presented_video_width = result.width;
    view.presented_video_height = result.height;
    view.window->set_frame_aspect(static_cast<float>(result.width) / result.height);
    view.window
        ->set_stats_resolution(UiText(FormatResolution(result.width, result.height)));
  }
  if (!result.presented_timestamps.empty()) {
    for (const auto ts : result.presented_timestamps) {
      props->display_fps_.RecordPresentedFrame(ts);
    }
  } else if (result.new_frame) {
    props->display_fps_.RecordPresentedFrame(std::chrono::steady_clock::now());
  }
}

void GuiApplication::PresentPendingVideoFrame(std::optional<double> timer_lateness_ms) {
  for (auto& [_, view] : ui_->streams) {
    if (view.Visible() && (view.session->frame_dirty_.exchange(false) || view.presenter.NeedsRedraw()))
      SyncStreamVideoFrame(view, timer_lateness_ms);
  }
}

void GuiApplication::RequestVideoPresent() {
  if (!ui_) return;
  // A decoder thread can produce frames faster than the UI drains wakeups, and
  // the post itself allocates on the event queue. Coalesce to one in-flight
  // task; the newest frame is picked up when it runs because presentation reads
  // the session's latest frame, not a queued copy.
  if (video_present_queued_.exchange(true, std::memory_order_acq_rel)) return;
  const auto queued_at = std::chrono::steady_clock::now();
  // Safe to capture this: the task only runs while the event loop is running,
  // and Cleanup() (which resets ui_) runs after run_event_loop() returns.
  slint::invoke_from_event_loop([this, queued_at] {
    video_present_queued_.store(false, std::memory_order_release);
    if (exit_ || !ui_) return;
    const double queued_ms = std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - queued_at).count();
    for (auto& [_, view] : ui_->streams) {
      if (view.Visible() && view.session->frame_dirty_)
        view.session->video_latency_->RecordFrameWake(queued_ms);
    }
    PresentPendingVideoFrame();
    if (!ui_->video_timer.running()) {
      ScheduleNextVideoFrame();
    }
  });
}
#if defined(__APPLE__)
void GuiApplication::UpdateVideoFrameScheduler() {
  if (!ui_->video_scheduler.IsRunning()) return;
  bool enabled = false, pending = false;
  for (auto& [_, view] : ui_->streams) {
    if (!view.Visible()) continue;
    enabled = true;
    pending |= view.session->frame_dirty_ || view.presenter.NeedsRedraw();
  }
  ui_->video_scheduler.SetEnabled(enabled);
  if (pending) ui_->video_scheduler.Request();
}
#endif

void GuiApplication::ScheduleNextVideoFrame() {
  if (!ui_) {
    return;
  }
#if defined(__APPLE__)
  // CAMetalLayer already synchronizes presentation. A second fixed-frequency
  // timer can replace uniformly arriving frames at the timer phase boundary.
  if (ui_->video_scheduler.IsRunning()) {
    ui_->video_timer.stop();
    return;
  }
#endif

  bool any_timer_driven_stream = false;
  for (const auto& [_, view] : ui_->streams) {
    if (view.Visible() &&
        !(view.renderer && view.renderer->PresentsIndependently())) {
      any_timer_driven_stream = true;
      break;
    }
  }
  if (!any_timer_driven_stream) {
    ui_->video_timer.stop();
    next_video_frame_time_ = {};
    return;
  }

  constexpr auto frame_interval = std::chrono::nanoseconds(1'000'000'000 / 60);
  const auto now = std::chrono::steady_clock::now();
  if (next_video_frame_time_ == std::chrono::steady_clock::time_point{}) {
    next_video_frame_time_ = now;
  }

  if (now >= next_video_frame_time_) {
    const double lateness_ms = std::chrono::duration<double, std::milli>(
        now - next_video_frame_time_).count();
    for (auto& [_, view] : ui_->streams) {
      if (!view.Visible()) continue;
      view.session->video_latency_->RecordSchedulerTick(
          lateness_ms, (now - next_video_frame_time_) / frame_interval);
    }
    // Measure a long stall before resynchronizing, without replaying missed
    // frames. Otherwise the most important scheduler delays appear as zero.
    if (now - next_video_frame_time_ > 250ms) next_video_frame_time_ = now;
    PresentPendingVideoFrame(lateness_ms);
    do {
      next_video_frame_time_ += frame_interval;
    } while (next_video_frame_time_ <= now);
  }

  const auto after_render = std::chrono::steady_clock::now();
  const auto remaining = std::max(next_video_frame_time_ - after_render,
                                  std::chrono::steady_clock::duration::zero());
  const auto delay_ns =
      std::chrono::duration_cast<std::chrono::nanoseconds>(remaining).count();
  const auto delay_ms = std::max<int64_t>(1, (delay_ns + 999'999) / 1'000'000);
  ui_->video_timer.start(slint::TimerMode::SingleShot,
                         std::chrono::milliseconds(delay_ms),
                         [this] { ScheduleNextVideoFrame(); });
}

void GuiApplication::BindTrustedDeviceCallbacks(bool gallery_window) {
  const auto main = ui_->Window(gallery_window);
  main->on_trust_action([this, main](
      slint::SharedString action, slint::SharedString id, slint::SharedString key) {
    const auto message = [this](const char* text) {
      return UiText(localization::Literal(text, localization_language_index_));
    };
    const bool copying = action == "copy";
    const auto set_error = [&](const char* text) {
      if (copying) main->set_trust_copy_error(message(text));
      else main->set_trusted_devices_error(message(text));
    };
    if (copying || action == "open" || action == "close") {
      main->set_trust_copy_error("");
      main->set_trust_copy_notice("");
    }
    if (!copying) {
      main->set_trusted_devices_error("");
      main->set_trusted_devices_notice("");
    }
    if (action == "open" || action == "close") {
      main->set_trust_pairing_input("");
      SyncTrustedDevices();
      return;
    }
    if (!trusted_devices_) {
      set_error("无法读取设备身份或可信列表，请修复后再启用。");
      return;
    }
    if (action == "edit") return;
    try {
      if (copying) {
        const auto& pairing_id = lan_ && config_center_->GetConnectionMode() ==
            ConfigCenter::CONNECTION_MODE::DIRECT_IP ? lan_->identity().id() : client_id_;
        const auto text = trusted_devices_->PairingInfo(pairing_id, GetHostName());
        if (SDL_SetClipboardText(text.c_str()))
          main->set_trust_copy_notice(message("配对信息已复制。"));
        else set_error("无法访问剪贴板，请重试。");
      } else if (action == "import") {
        const auto input = std::string(main->get_trust_pairing_input());
        if (input.empty()) return;
        const auto device = TrustedDevices::ParsePairingInfo(input);
        if (!device) {
          set_error("配对信息无效，请从控制端重新复制。");
          return;
        }
        // The Add action approves the current input. Import only updates the
        // list; a live connection must still complete its own authentication.
        const bool existing = trusted_devices_->Contains(device->public_key, false);
        if (existing ? PublishSharedIdentity() : AddTrustedDevice(*device)) {
          main->set_trusted_devices_notice(message(existing
              ? "已在可信列表中" : "已加入可信设备。"));
          main->set_trust_pairing_input("");
        } else set_error("无法更新可信设备，请检查列表容量和存储权限后重试。");
      } else if ((action == "add" && !TrustController(std::string(id), std::string(key))) ||
                 (action == "remove" && !RemoveTrustedDevice(std::string(key)))) {
        set_error("无法更新可信设备，请检查列表容量和存储权限后重试。");
      }
    } catch (const std::exception&) {
      set_error(copying ? "无法复制配对信息，请重试。"
                        : "无法更新可信设备，请检查列表容量和存储权限后重试。");
    }
    SyncTrustedDevices();
  });
}

void GuiApplication::SyncTrustedDevices() {
  if (!ui_->main->get_trusted_devices_open() && !ui_->wall->get_trusted_devices_open()) return;
  std::vector<ui::TrustedDeviceEntry> saved, candidates;
  if (trusted_devices_) {
    for (const auto& device : trusted_devices_->List()) saved.push_back(TrustRow(device));
    for (const auto& id : ConnectedControllers())
      if (const auto device = VerifiedController(id);
          device && !trusted_devices_->Contains(device->public_key, false))
        candidates.push_back(TrustRow(*device, id));
  }
  std::sort(candidates.begin(), candidates.end(), [](const auto& a, const auto& b) {
    return std::string(a.remote_id) < std::string(b.remote_id);
  });
  std::string signature = trusted_devices_ ? "ready" : "unavailable";
  for (const auto* rows : {&saved, &candidates}) {
    signature += "|";
    for (const auto& device : *rows)
      signature += std::string(device.remote_id) + '\0' + std::string(device.public_key) + '\0' +
          std::string(device.display_name) + '\0' + std::string(device.device_id) + '\0';
  }
  if (signature != ui_->trusted_device_signature) {
    // Tick runs frequently. Hash keys and update Slint only when the rows change.
    for (auto* rows : {&saved, &candidates})
      for (auto& device : *rows)
        device.fingerprint = TrustFingerprint(TrustedDevices::Fingerprint(std::string(device.public_key)));
    ui_->trusted_device_model->set_vector(std::move(saved));
    ui_->trust_candidate_model->set_vector(std::move(candidates));
    ui_->trusted_device_signature = std::move(signature);
    const auto fingerprint = TrustFingerprint(trusted_devices_ ? trusted_devices_->Fingerprint() : "");
    for (auto& window : {ui_->main, ui_->wall}) {
      window->set_trusted_devices(ui_->trusted_device_model);
      window->set_trust_candidates(ui_->trust_candidate_model);
      window->set_device_fingerprint(fingerprint);
    }
  }
  if (!trusted_devices_) {
    for (auto& window : {ui_->main, ui_->wall})
      window->set_trusted_devices_error(UiText(localization::Literal(
          "无法读取设备身份或可信列表，请修复后再启用。", localization_language_index_)));
  }
}

void GuiApplication::BindAccountCallbacks(bool gallery_window) {
  const auto main = ui_->Window(gallery_window);
  main->on_account_login([this](slint::SharedString username,
                                slint::SharedString password,
                                slint::SharedString totp) {
    StartAccountLogin(std::string(username), std::string(password),
                      std::string(totp));
  });
  main->on_account_register([this](slint::SharedString invite_code,
                                   slint::SharedString username,
                                   slint::SharedString password) {
    StartAccountRegister(std::string(invite_code), std::string(username),
                         std::string(password));
  });
  main->on_account_sync([this] { StartAccountSync(); });
  main->on_account_logout([this] { StartAccountLogout(); });
  main->on_account_revoke_device([this](slint::SharedString device_id) {
    StartAccountRevokeDevice(std::string(device_id));
  });
  main->on_account_toggle_auto_trust([this](bool enabled) {
    StartAccountSetHostAutoTrust(enabled);
  });
  main->on_account_dismiss_notice([this] { DismissAccountNotification(); });
  main->on_inspect_server_cert([this](slint::SharedString host, slint::SharedString port_text) {
    std::string h(host);
    int port = 0;
    try {
      const std::string p(port_text);
      if (!p.empty()) port = std::stoi(p);
    } catch (...) {
      port = 0;
    }
    StartServerCertInspect(h, port);
  });
  main->on_trust_server_cert([this] {
    if (!ui_) return;
    std::string host, sha256, pem;
    int port = 0;
    {
      std::lock_guard<std::mutex> lock(ui_->server_cert_inspect->mu);
      host = ui_->server_cert_inspect->host;
      port = ui_->server_cert_inspect->port;
      sha256 = ui_->server_cert_inspect->sha256;
      pem = ui_->server_cert_inspect->trust_pem;
    }
    const auto res = TrustServerCertificate(host, port, sha256, pem);
    for (auto& window : {ui_->main, ui_->wall}) {
      if (res.ok) {
        window->set_server_cert_error("");
        window->set_server_cert_dialog_open(false);
        window->set_server_host(UiText(host));
        window->set_server_port(UiText(std::to_string(port)));
        window->set_self_hosted_enabled(true);
      } else {
        window->set_server_cert_error(UiText(res.error.empty() ? "保存受信任证书失败" : res.error));
      }
    }
  });
  main->on_clear_trusted_server_cert([this] {
    if (!ui_) return;
    ClearTrustedServerCertificate();
    const auto ep = CurrentAccountEndpoint();
    StartServerCertInspect(ep.host, ep.port);
  });
}

void GuiApplication::StartServerCertInspect(const std::string& host, int port) {
  if (!ui_) return;
  std::string target_host = host;
  int target_port = port;
  if (target_host.empty()) {
    const auto ep = CurrentAccountEndpoint();
    target_host = ep.host;
    if (target_port <= 0) target_port = ep.port;
  }
  if (target_port <= 0) target_port = 9099;
  // Copy active CA path on the UI thread so the worker never touches `this` or `ui_`.
  std::string active_ca;
  const auto active_ep = CurrentAccountEndpoint();
  if (active_ep.host == target_host && active_ep.port == target_port) {
    active_ca = active_ep.ca_cert_path;
  }
  auto inspect_state = ui_->server_cert_inspect;
  uint64_t req_id = 0;
  {
    std::lock_guard<std::mutex> lock(inspect_state->mu);
    inspect_state->in_flight = true;
    inspect_state->has_result = false;
    req_id = ++inspect_state->request_id;
    inspect_state->host = target_host;
    inspect_state->port = target_port;
    inspect_state->sha256.clear();
    inspect_state->trust_pem.clear();
  }
  for (auto& window : {ui_->main, ui_->wall}) {
    window->set_server_cert_loading(true);
    window->set_server_cert_ok(false);
    window->set_server_cert_error("");
    window->set_server_cert_endpoint(UiText(target_host + ":" + std::to_string(target_port)));
    window->set_server_cert_status_title("正在连接目标服务器获取证书…");
    window->set_server_cert_status_detail("");
    window->set_server_cert_can_trust(false);
    window->set_server_cert_trusted(false);
    window->set_server_cert_trusted_by_system(false);
    window->set_server_cert_trusted_by_custom_ca(false);
    window->set_server_cert_managed(IsTrustedServerCertManaged());
    window->set_server_cert_subject("");
    window->set_server_cert_issuer("");
    window->set_server_cert_fingerprint("");
    window->set_server_cert_validity("");
    window->set_server_cert_san("");
  }
  std::thread([inspect_state, req_id, target_host, target_port, active_ca]() {
    std::string raw;
    if (char* out = MiniRtcInspectServerCertificate(
            target_host.c_str(), target_port,
            active_ca.empty() ? nullptr : active_ca.c_str(), 6000)) {
      raw = out;
      MiniRtcFreeString(out);
    }
    std::lock_guard<std::mutex> lock(inspect_state->mu);
    if (inspect_state->request_id != req_id) return;
    inspect_state->result_json = std::move(raw);
    inspect_state->has_result = true;
    inspect_state->in_flight = false;
  }).detach();
}

void GuiApplication::PollServerCertInspect() {
  if (!ui_) return;
  std::string raw;
  {
    std::lock_guard<std::mutex> lock(ui_->server_cert_inspect->mu);
    if (!ui_->server_cert_inspect->has_result) return;
    raw = std::move(ui_->server_cert_inspect->result_json);
    ui_->server_cert_inspect->has_result = false;
  }
  ApplyServerCertInspectJson(raw);
}

void GuiApplication::ApplyServerCertInspectJson(const std::string& raw_json) {
  if (!ui_) return;
  try {
    const auto j = nlohmann::json::parse(raw_json);
    const bool ok = j.value("ok", false);
    const std::string host = j.value("host", "");
    const int port = j.value("port", 9099);
    const bool trusted = j.value("trusted", false);
    const bool trusted_by_system = j.value("trusted_by_system", false);
    const bool trusted_by_custom = j.value("trusted_by_custom_ca", false);
    const bool can_trust = j.value("can_trust", false);
    const std::string verify_code = j.value("verify_error_code", "");
    const std::string verify_err = j.value("verify_error", "");
    const std::string subject_cn = j.value("subject_cn", "");
    const std::string subject = j.value("subject", "");
    const std::string issuer_cn = j.value("issuer_cn", "");
    const std::string issuer = j.value("issuer", "");
    const std::string sha256 = j.value("sha256_fingerprint", "");
    const std::string not_before = j.value("not_before", "");
    const std::string not_after = j.value("not_after", "");
    const std::string pem = j.value("trust_pem", "");
    std::string sans;
    auto append_san = [&](const char* key) {
      if (!j.contains(key) || !j[key].is_array()) return;
      for (const auto& item : j[key]) {
        if (!item.is_string()) continue;
        if (!sans.empty()) sans += ", ";
        sans += item.get<std::string>();
      }
    };
    append_san("san_dns");
    append_san("san_ips");
    {
      std::lock_guard<std::mutex> lock(ui_->server_cert_inspect->mu);
      if (!host.empty()) ui_->server_cert_inspect->host = host;
      if (port > 0) ui_->server_cert_inspect->port = port;
      ui_->server_cert_inspect->sha256 = sha256;
      ui_->server_cert_inspect->trust_pem = pem;
    }
    std::string status = trusted
        ? (trusted_by_custom ? "已受本机自定义信任" : "已受系统根证书信任")
        : (verify_code == "self_signed"
               ? "自签名证书（未受系统信任）"
               : verify_code == "untrusted_ca"
                     ? "私有/未知签发机构证书（未受系统信任）"
                     : verify_code == "hostname_mismatch"
                           ? "证书地址不匹配，无法信任"
                           : verify_code == "expired"
                                 ? "证书已过期"
                                 : verify_code == "not_yet_valid"
                                       ? "证书尚未生效"
                                       : "证书未受信任");
    const std::string detail = trusted
        ? (trusted_by_custom ? "本机已保存该目标服务器的受信任证书，信令与账号登录均使用此信任配置。"
                             : "该证书已由操作系统默认根证书信任。")
        : (can_trust ? "请与服务器管理员核对下方 SHA-256 指纹，确认无误后再决定是否信任。"
                     : (verify_err.empty() ? "当前证书存在严重校验问题，无法直接信任。" : verify_err));
    for (auto& window : {ui_->main, ui_->wall}) {
      window->set_server_cert_loading(false);
      window->set_server_cert_ok(ok);
      window->set_server_cert_endpoint(UiText(host.empty() ? "" : (host + ":" + std::to_string(port))));
      window->set_server_cert_trusted(trusted);
      window->set_server_cert_trusted_by_system(trusted_by_system);
      window->set_server_cert_trusted_by_custom_ca(trusted_by_custom);
      window->set_server_cert_managed(IsTrustedServerCertManaged());
      window->set_server_cert_can_trust(can_trust);
      window->set_server_cert_status_title(UiText(status));
      window->set_server_cert_status_detail(UiText(detail));
      window->set_server_cert_subject(UiText(subject_cn.empty() ? subject : (subject_cn + (subject.empty() ? "" : " (" + subject + ")"))));
      window->set_server_cert_issuer(UiText(issuer_cn.empty() ? issuer : (issuer_cn + (issuer.empty() ? "" : " (" + issuer + ")"))));
      window->set_server_cert_fingerprint(UiText(sha256));
      window->set_server_cert_validity(UiText((not_before.empty() && not_after.empty()) ? "" : (not_before + " ~ " + not_after)));
      window->set_server_cert_san(UiText(sans));
      window->set_server_cert_error(UiText(ok ? "" : (verify_err.empty() ? "无法获取目标服务器证书" : verify_err)));
    }
  } catch (const std::exception& e) {
    for (auto& window : {ui_->main, ui_->wall}) {
      window->set_server_cert_loading(false);
      window->set_server_cert_error(UiText(std::string("解析证书信息失败: ") + e.what()));
    }
  }
}

void GuiApplication::SyncAccountState() {
  if (!ui_) return;
  const bool signed_in = IsAccountSignedIn();
  const bool busy = IsAccountBusy();
  const std::string username = AccountUsername();
  const std::string error = AccountError();
  const bool tls_error = AccountTlsError();
  const auto account_ep = CurrentAccountEndpoint();
  const std::string endpoint_text = account_ep.host.empty()
      ? ""
      : (account_ep.host + ":" + std::to_string(account_ep.port));
  const bool totp_required = AccountTotpRequired();
  const bool auto_trust = CanConfigureSameAccountControl() && config_center_->IsAccountAutoTrustEnabled();
  const auto devices = AccountSyncedDevices();
  const auto notice = ActiveAccountNotification();

  std::string local_pub;
  if (trusted_devices_) local_pub = trusted_devices_->PublicKey();

  const auto now = std::chrono::steady_clock::now();
  std::vector<ui::AccountDeviceEntry> rows;
  rows.reserve(devices.size());
  std::string sig = std::string(signed_in ? "1" : "0") + (busy ? "1" : "0") +
                    (totp_required ? "1" : "0") + (auto_trust ? "1" : "0") +
                    (tls_error ? "1" : "0") + "|" + endpoint_text + "|" +
                    username + "|" + error + "|" +
                    (notice ? (notice->device_id + ":" + notice->device_name) : "");
  for (const auto& dev : devices) {
    const bool is_local = !local_pub.empty() && dev.public_key == local_pub;
    bool online = is_local || dev.online;
    if (!is_local) {
      if (const auto cached = IdPresence(dev.device_id, nullptr, now); cached.has_value()) {
        online = *cached;
      }
    }
    const std::string display = dev.DisplayName();
    rows.push_back({
        UiText(dev.device_id),
        UiText(dev.public_key),
        UiText(display),
        UiText(dev.platform),
        online,
        dev.auto_trust_enabled,
        is_local,
    });
    sig += "|" + dev.device_id + ":" + dev.public_key + ":" + display + ":" + dev.platform + ":" +
           (online ? "1" : "0") + (dev.auto_trust_enabled ? "1" : "0") +
           (is_local ? "1" : "0");
  }
  if (sig == ui_->account_state_signature) return;
  ui_->account_state_signature = std::move(sig);
  ui_->account_device_model->set_vector(std::move(rows));
  for (auto& window : {ui_->main, ui_->wall}) {
    window->set_account_signed_in(signed_in);
    window->set_account_busy(busy);
    window->set_account_username(UiText(username));
    window->set_account_error(UiText(error));
    window->set_account_tls_error(tls_error);
    window->set_account_server_endpoint(UiText(endpoint_text));
    window->set_account_totp_required(totp_required);
    window->set_account_auto_trust_enabled(auto_trust);
    window->set_account_devices(ui_->account_device_model);
    if (notice) {
      window->set_account_notice_device_id(UiText(notice->device_id));
      window->set_account_notice_device_name(UiText(notice->device_name));
    } else {
      window->set_account_notice_device_id("");
      window->set_account_notice_device_name("");
    }
  }
}

namespace {
const char* SettingsSyncResultText(settings_sync::Code code) {
  using settings_sync::Code;
  switch (code) {
    case Code::ok: return "设置已同步。";
    case Code::denied: return "对端拒绝了同步请求。";
    case Code::busy: return "对端正忙，请稍后重试。";
    case Code::invalid:
    case Code::failed: return "无法读取或保存设置。";
    case Code::expired: return "设置同步请求已超时。";
    case Code::unavailable: return "当前连接无法同步设置。";
  }
  return "无法读取或保存设置。";
}
}  // namespace

void GuiApplication::BeginStreamSettingsSync(StreamView& view, bool push) {
  using namespace settings_sync;
  auto& session = *view.session;
  if (!CanRequestSettingsSync(session) || view.window->get_settings_sync_pending()) return;
  std::string snapshot, error;
  if (push && !config_center_->ExportPortablePreferences(snapshot, error)) {
    view.window->set_settings_sync_feedback(UiText(localization::Literal(
        SettingsSyncResultText(Code::failed), localization_language_index_)));
    return;
  }
  std::optional<Frame> request;
  {
    std::lock_guard lock(session.settings_sync_mutex_);
    request = session.settings_sync_.Begin(push ? Kind::push : Kind::pull, Clock::now());
  }
  if (!request) return;
  const auto send = [&](const Frame& frame) { return SendSettingsSyncFrame(session, frame); };
  if (send(*request) && (!push || SendSnapshot(request->id, snapshot, send))) {
    view.window->set_settings_sync_feedback("");
    view.window->set_settings_sync_pending(true);
  } else {
    CancelSettingsSync(session);
    view.window->set_settings_sync_feedback(UiText(localization::Literal(
        SettingsSyncResultText(Code::unavailable), localization_language_index_)));
  }
}

void GuiApplication::SyncStreamSettingsSync(StreamView& view) {
  using namespace settings_sync;
  auto& session = *view.session;
  auto& window = view.window;
  const bool available = CanRequestSettingsSync(session);
  window->set_settings_sync_available(available);
  window->set_settings_sync_connected(!session.closing_ &&
      session.connection_status_ == MiniRtcConnectionStatus::MiniRtcConnectionConnected);
  if (!window->get_settings_sync_pending()) return;
  if (!available) CancelSettingsSync(session);
  std::optional<Completion> result;
  {
    std::lock_guard lock(session.settings_sync_mutex_);
    result = session.settings_sync_.Take(Clock::now());
  }
  if (!result && available) return;
  auto code = result && CanRequestSettingsSync(session) ? result->code : Code::unavailable;
  if (code == Code::ok && result->direction == Kind::pull) {
    std::string error;
    if (config_center_->ImportPortablePreferences(result->snapshot, error))
      RefreshPortablePreferences();
    else
      code = Code::failed;
  }
  window->set_settings_sync_pending(false);
  window->set_settings_sync_feedback(UiText(localization::Literal(
      SettingsSyncResultText(code), localization_language_index_)));
}

void GuiApplication::TickSettingsSync() {
  using namespace settings_sync;
  auto& main = ui_->main;
  const bool showing = main->get_settings_sync_offer_open();
  std::optional<HostSettingsOffer> finished;
  Code result = Code::expired;
  std::string peer;
  bool push = false;
  {
    std::lock_guard lock(host_settings_sync_mutex_);
    if (!host_settings_sync_) return;
    auto& pending = *host_settings_sync_;
    const auto now = Clock::now();
    const bool expired = now >= pending.deadline;
    const bool ready_to_review = !showing && pending.offer.Ready();
    const bool obstructed = ready_to_review && !main->get_unobstructed();
    bool local = SettingsSyncAvailable() && !privacy_.Engaged();
#ifdef _WIN32
    local = local && IsCurrentSessionUserDesktopActive();
#endif
    if (expired || !SettingsSyncControllerLive(pending) || !local || obstructed) {
      result = expired ? Code::expired : obstructed ? Code::busy : Code::unavailable;
      finished.emplace(std::move(pending));
      host_settings_sync_.reset();
      next_settings_offer_ = now + kSettingsOfferCooldown;
    } else if (ready_to_review) {
      remote_input_.SetPaused(true);
      if (!remote_input_.PauseDrained()) return;
      if (pending.input_drained_at == Clock::time_point{}) pending.input_drained_at = now;
      if (now < pending.input_drained_at + kSettingsConsentSettle) return;
      peer = pending.remote_id;
      push = pending.offer.direction == Kind::push;
    }
  }
  if (finished) {
    FinishSettingsSync(std::move(*finished), result);
  } else if (!peer.empty()) {
    auto name = SessionDisplayName(peer);
    if (name.empty()) name = peer;
    main->set_settings_sync_offer_text(UiText(name + "\n\n" + localization::Literal(
        push ? "允许这台设备用它的通用设置替换本机设置吗？远程输入已暂停。"
             : "允许将本机通用设置发送到这台设备吗？远程输入已暂停。",
        localization_language_index_)));
    main->set_settings_sync_offer_open(true);
    ShowMainWindow();
  }
}

void GuiApplication::DecideSettingsSync(bool allow) {
  using namespace settings_sync;
  if (!ui_->main->get_settings_sync_offer_open()) return;
#ifdef _WIN32
  const auto marker = static_cast<std::uintptr_t>(GetMessageExtraInfo());
  INPUT_MESSAGE_SOURCE input{};
  if (allow && (marker == kInjectedKeyboardInputMarker || marker == kInjectedMouseInputMarker ||
                (GetCurrentInputMessageSource(&input) && input.originId == IMO_INJECTED)))
    return;
#endif
  std::optional<HostSettingsOffer> decided;
  auto code = allow ? Code::ok : Code::denied;
  {
    std::lock_guard lock(host_settings_sync_mutex_);
    if (!host_settings_sync_) return;
    auto& pending = *host_settings_sync_;
    const auto now = Clock::now();
    bool local = !privacy_.Engaged();
#ifdef _WIN32
    local = local && IsCurrentSessionUserDesktopActive();
#endif
    if (now >= pending.deadline) code = Code::expired;
    else if (!SettingsSyncControllerLive(pending) || !remote_input_.PauseDrained() || !local)
      code = Code::unavailable;
    decided.emplace(std::move(pending));
    host_settings_sync_.reset();
    next_settings_offer_ = now + kSettingsOfferCooldown;
  }
  FinishSettingsSync(std::move(*decided), code);
}

void GuiApplication::FinishSettingsSync(HostSettingsOffer pending, settings_sync::Code code) {
  using namespace settings_sync;
  auto& main = ui_->main;
  const bool showing = main->get_settings_sync_offer_open();
  main->set_settings_sync_offer_open(false);
  std::string snapshot, error;
  const bool live = SettingsSyncControllerLive(pending);
  if (code == Code::ok) {
    if (!live) {
      code = Code::unavailable;
    } else if (pending.offer.direction == Kind::push) {
      if (config_center_->ImportPortablePreferences(pending.offer.TakeSnapshot(), error))
        RefreshPortablePreferences();
      else
        code = Code::failed;
    } else if (!config_center_->ExportPortablePreferences(snapshot, error)) {
      code = Code::failed;
    }
  }
  // Hide the prompt before restoring any controller's input.
  remote_input_.SetPaused(false);
#ifdef _WIN32
  const bool mirrored = pending.relay_epoch != 0;
#else
  constexpr bool mirrored = false;
#endif
  const bool sent = (live || mirrored) && SendSettingsSyncReply(pending, code, snapshot);
  if (!sent && code == Code::ok && pending.offer.direction == Kind::pull) code = Code::unavailable;
  if (!showing) return;
  const char* text = code == Code::denied ? "已取消" : SettingsSyncResultText(code);
  if (code == Code::ok && pending.offer.direction == Kind::pull) text = "通用设置已发送。";
  main->invoke_report_settings_sync(UiText(localization::Literal(text, localization_language_index_)));
}

void GuiApplication::SyncIncomingControllers() {
  if (!incoming_controllers_changed_.exchange(false)) return;
  std::vector<ui::ControllerEntry> controllers;
  {
    std::shared_lock lock(connection_status_mutex_);
    controllers.reserve(connection_status_.size());
    for (const auto& [id, status] : connection_status_) {
      if (status != MiniRtcConnectionStatus::MiniRtcConnectionConnected) continue;
      const auto host = connection_host_names_.find(id);
      const std::string name =
          host != connection_host_names_.end() && !host->second.empty()
              ? host->second : id;
      controllers.push_back({UiText(id), UiText(name)});
    }
  }
  // Stable ordering and model identity preserve radio selection, hover and
  // scrolling while the 16 ms UI timer reconciles asynchronous peer events.
  std::sort(controllers.begin(), controllers.end(), [](const auto& a, const auto& b) {
    return std::string(a.remote_id) < std::string(b.remote_id);
  });
  std::vector<std::string> ids;
  ids.reserve(controllers.size());
  for (const auto& controller : controllers) ids.emplace_back(controller.remote_id);
  if (ids != ui_->controller_ids) ui_->main->set_confirming_disconnect(false);
  if (ids.empty()) ui_->main->set_controller_panel_open(false);
  ui_->controller_ids = std::move(ids);
  ui::UpdateModelRows(*ui_->controller_model, std::move(controllers));
  const int selected = server_window_state::ReconcileSelectedController(
      ui_->controller_ids, &selected_server_remote_id_);
  ui_->main->set_selected_controller(selected);
}

void GuiApplication::CancelFileTransfer(uint32_t file_id) {
  using Status = RemoteSession::FileTransferStatus;
  const auto found = ui_->transfer_notifications.find(file_id);
  if (found == ui_->transfer_notifications.end()) return;
  auto& info = found->second.info;
  if (info.receiving || (info.status != Status::Queued && info.status != Status::Sending))
    return;
  // DeskHub tasks waiting for a concurrency slot have no sender yet.
  for (auto& operation : ui_->batch_operations) {
    if (operation.file_id == file_id &&
        operation.state == SlintUi::BatchOperation::State::Queued) {
      operation.state = SlintUi::BatchOperation::State::Finished;
      info.status = Status::Cancelled;
      info.rate_bps = 0;
      return;
    }
  }
  if (transfers_.CancelSend(file_id)) {
    info.status = Status::Cancelling;
    info.rate_bps = 0;
  }
}

std::string GuiApplication::SessionDisplayName(const std::string& remote) {
  Thumbnail::RecentConnection device{};
  device.remote_id = remote;
  if (const auto props = FindRemoteSession(remote)) {
    if (const auto direct = props->lan_session_) {
      device.remote_id = Thumbnail::LanRecordId(direct->target.device_id);
    }
    std::lock_guard lock(props->remote_version_mutex_);
    device.remote_host_name = props->remote_host_name_;
  } else {
    std::shared_lock lock(connection_status_mutex_);
    if (const auto host = connection_host_names_.find(remote);
        host != connection_host_names_.end())
      device.remote_host_name = host->second;
  }
  if (device.remote_host_name.empty() || device.remote_host_name == "unknown") {
    for (const auto& [_, recent] : recent_connections_) {
      if (recent.remote_id == device.remote_id) {
        device.remote_host_name = recent.remote_host_name;
        break;
      }
    }
  }
  const auto name = settings_.RecentConnectionDisplayName(device);
  // Keep transport IDs out of the header while peer information is arriving.
  return name == device.remote_id ? std::string{} : name;
}

void GuiApplication::OpenFileManager(const std::string& remote) {
  if (!transfers_.OpenBrowser(remote)) return;
  if (!transfers_.BrowserSupported(remote)) {
    // Host information from older clients omits the capability. Use their
    // existing file protocol and picker directly, without a directory RPC.
    const auto generation = transfers_.browser().Generation(remote);
    OpenFileDialog(std::string(localization::select_file[localization_language_index_]),
        [this, remote, generation](std::string path) {
          if (path.empty() || !transfers_.BrowserConnected(remote) ||
              transfers_.browser().Generation(remote) != generation) return;
          const auto props = FindRemoteSession(remote);
          transfers_.ProcessSelectedFile(path, props,
              props ? props->file_label_ : file_label_, remote);
        });
    return;
  }
  auto& browser = ui_->file_browsers[remote];
  if (browser && !browser->Tick()) browser.reset();
  if (!browser) {
    const bool controller = static_cast<bool>(FindRemoteSession(remote));
    browser = std::make_unique<FileBrowserWindow>(transfers_, remote, controller,
        localization_language_index_);
  }
  browser->SetPeerName(SessionDisplayName(remote));
  browser->Show();
  SyncFileTransferNotifications();
}

void GuiApplication::SyncClipboardFileNotification() {
  using Status = file_transfer::ReceiveStatus;
  const auto snapshot = clipboard_.FileReceiveSnapshot();
  const auto hide = [this] {
    if (ui_->clipboard_notification) (*ui_->clipboard_notification)->hide();
    ui_->clipboard_notification.reset();
    ui_->clipboard_notification_id = 0;
    ui_->clipboard_notification_display = 0;
  };
  if (!snapshot) { hide(); return; }
  const auto& progress = snapshot->transfer;
  const bool active = progress.status == Status::Receiving;
  const bool completed = progress.status == Status::Completed;
  const bool failed = progress.status == Status::Failed;
  using OfferError = Clipboard::FileOfferError;
  const bool unavailable = snapshot->offer_error != OfferError::NoError;
  const auto now = std::chrono::steady_clock::now();
  if (!active && now - snapshot->updated > (failed ? 6s : 3s)) {
    clipboard_.DismissFileReceive(snapshot->id); hide(); return;
  }
  if (ui_->clipboard_notification_id != snapshot->id) {
    hide();
    // Avoid flashing a progress window for tiny selections; they go straight
    // to the short completion confirmation on the receiving computer.
    if (active && now - snapshot->started < 250ms) return;
    ui_->clipboard_notification.emplace(ui::ClipboardFileNotification::create());
    ui_->clipboard_notification_id = snapshot->id;
    auto& component = *ui_->clipboard_notification;
    const auto action = [this, id = snapshot->id] {
      const auto current = clipboard_.FileReceiveSnapshot();
      if (!current || current->id != id) return;
      if (current->transfer.status == Status::Receiving) clipboard_.CancelFileReceive(id);
      else clipboard_.DismissFileReceive(id);
    };
    component->on_action_requested(action);
    component->window().on_close_requested([action] {
      action(); return slint::CloseRequestResponse::KeepWindowShown;
    });
    if (CanUseGlobalPointerPosition()) {
      float x = 0, y = 0;
      SDL_GetGlobalMouseState(&x, &y);
      const SDL_Point point{static_cast<int>(std::lround(x)), static_cast<int>(std::lround(y))};
      ui_->clipboard_notification_display = SDL_GetDisplayForPoint(&point);
    }
  }
  auto& component = *ui_->clipboard_notification;
  const auto text = [this](const char* key) {
    return UiText(localization::Literal(key, localization_language_index_));
  };
  component->set_unavailable(unavailable);
  component->set_heading(text(unavailable ? "文件粘贴暂不可用"
                                     : active ? "正在接收剪贴板文件" : completed ? "剪贴板文件接收完成"
                                     : failed ? "剪贴板文件接收失败" : "已取消文件接收"));
  component->set_detail(UiText(progress.name));
  auto count = localization::Literal("{0} / {1} 个文件", localization_language_index_);
  for (const auto& [key, value] : {std::pair{"{0}", std::to_string(progress.completed_files)},
                                  std::pair{"{1}", std::to_string(progress.files)}})
    if (const auto pos = count.find(key); pos != std::string::npos) count.replace(pos, 3, value);
  component->set_summary(UiText(count + " · " + FormatFileSize(progress.received) +
                                " / " + FormatFileSize(progress.total)));
  if (unavailable) {
    const bool fuse_error = snapshot->offer_error == OfferError::UnavailableRuntime ||
                           snapshot->offer_error == OfferError::MountFailed;
    component->set_detail(fuse_error ? text("请检查 FUSE 安装和挂载权限。")
                                    : text("剪贴板文件接收失败"));
    component->set_summary(text("可使用文件传输窗口发送文件。"));
  }
  const float fraction = completed ? 1.0f : progress.total
      ? static_cast<float>(static_cast<double>(progress.received) / progress.total)
      : progress.files ? static_cast<float>(progress.completed_files) / progress.files : 0.0f;
  component->set_progress(std::clamp(fraction, 0.0f, 1.0f));
  component->set_active(active); component->set_completed(completed); component->set_failed(failed);
  component->set_action_label(active ? UiText(localization::cancel[localization_language_index_])
                                     : text("关闭"));
  SDL_Rect bounds{};
  if (!SDL_GetDisplayUsableBounds(ui_->clipboard_notification_display, &bounds)) {
    ui_->clipboard_notification_display = SDL_GetPrimaryDisplay();
    if (!SDL_GetDisplayUsableBounds(ui_->clipboard_notification_display, &bounds)) return;
  }
#if defined(__APPLE__)
  const float scale = 1;
#else
  const float scale = std::max(0.01f, SDL_GetDisplayContentScale(ui_->clipboard_notification_display));
#endif
  auto& window = component->window();
  const float width = std::min(344.0f, std::max(1.0f, bounds.w / scale - 32));
  const float window_scale = std::max(0.01f, window.scale_factor());
  const auto size = window.size();
  if (std::abs(size.width / window_scale - width) > 0.5f ||
      std::abs(size.height / window_scale - 112) > 0.5f)
    window.set_size(slint::LogicalSize({width, 112}));
  if (CanUseGlobalPointerPosition()) {
    const float x = bounds.x / scale + std::max(0.0f, bounds.w / scale - width - 16);
    const float y = bounds.y / scale + std::max(0.0f, bounds.h / scale - 128);
#if defined(__APPLE__)
    const auto position = window.position();
    if (std::abs(position.x / window_scale - x) > 0.5f ||
        std::abs(position.y / window_scale - y) > 0.5f)
      window.set_position(slint::LogicalPosition({x, y}));
#else
    const slint::PhysicalPosition target({static_cast<int32_t>(std::lround(x * scale)),
                                         static_cast<int32_t>(std::lround(y * scale))});
    const auto position = window.position();
    if (position.x != target.x || position.y != target.y) window.set_position(target);
#endif
  }
  if (window.is_visible() || !NativeWindowReady(window)) return;
#if _WIN32
  const auto configure = [&] {
    if (const HWND hwnd = window.win32_hwnd()) {
      SetWindowLongPtr(hwnd, GWL_EXSTYLE,
          (GetWindowLongPtr(hwnd, GWL_EXSTYLE) | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE) & ~WS_EX_APPWINDOW);
      SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0,
          SWP_NOMOVE | SWP_NOSIZE | SWP_FRAMECHANGED | SWP_NOACTIVATE);
    }
  };
  configure();
#endif
#if defined(__APPLE__)
  ShowFileTransferNotification(window.appkit_view(), [&window] { window.show(); });
#else
  component->show();
#endif
#if _WIN32
  configure();
#endif
}

void GuiApplication::SyncFileTransferNotifications() {
  using Status = RemoteSession::FileTransferStatus;
  using namespace transfer_notification;
  std::map<uint32_t, RemoteSession::FileTransferInfo> files;
  const auto collect = [&](FileTransferState& state) {
    std::lock_guard lock(state.file_transfer_list_mutex_);
    for (const auto& info : state.file_transfer_list_)
      if (!info.receiving) files.emplace(info.file_id, info);
  };
  collect(transfers_.global_state());
  {
    std::shared_lock lock(remote_sessions_mutex_);
    for (const auto& [_, props] : remote_sessions_) {
      if (props) collect(props->file_transfer_);
    }
  }
  // DeskHub reserves each recipient's notification before a transfer slot is
  // available. Keep its queued window (and dismissal) alive until dispatched.
  std::set<uint32_t> pending_files;
  for (const auto& operation : ui_->batch_operations)
    if (operation.file_id &&
        operation.state != SlintUi::BatchOperation::State::Finished)
      pending_files.insert(operation.file_id);
  // Retain the last progress independently of session lifetime. Results stay
  // visible until dismissed or presented in the browser, even after disconnect.
  for (const auto& [id, info] : files)
    ui_->transfer_notifications[id].info = info;
  std::erase_if(ui_->transfer_notifications, [&](auto& item) {
    // Progress belongs to the sender. Remove any cached receive popup as well,
    // regardless of window visibility, peer version or final transfer status.
    if (item.second.info.receiving) {
      if (item.second.window) (*item.second.window)->hide();
      return true;
    }
    if ((!item.second.presentation.dismissed && !item.second.presentation.result_seen) || files.count(item.first) ||
        pending_files.count(item.first)) return false;
    if (item.second.window) (*item.second.window)->hide();
    return true;
  });
  if (ui_->transfer_notifications.empty()) {
    ui_->transfer_display = 0;
    return;
  }
  if (!ui_->transfer_display) {
    const auto* view = FindStreamView(ui_->transfer_notifications.begin()->second.info.remote_id);
    const auto& anchor = view && view->Visible()
        ? view->window->window()
        : ui_->gallery_shown ? ui_->wall->window() : ui_->main->window();
    ui_->transfer_display = DisplayForSlintWindow(anchor);
  }
  SDL_Rect bounds{};
  if (!SDL_GetDisplayUsableBounds(ui_->transfer_display, &bounds)) {
    ui_->transfer_display = SDL_GetPrimaryDisplay();
    if (!SDL_GetDisplayUsableBounds(ui_->transfer_display, &bounds)) return;
  }
#if defined(__APPLE__)
  const float desktop_scale = 1;
#else
  const float desktop_scale = std::max(0.01f, SDL_GetDisplayContentScale(ui_->transfer_display));
#endif
  const float screen_x = bounds.x / desktop_scale;
  const float screen_y = bounds.y / desktop_scale;
  const float screen_width = bounds.w / desktop_scale;
  const bool clipboard_visible = ui_->clipboard_notification &&
      (*ui_->clipboard_notification)->window().is_visible() &&
      ui_->clipboard_notification_display == ui_->transfer_display;
  const float screen_height = bounds.h / desktop_scale - (clipboard_visible ? 122.0f : 0.0f);
  const auto layout = Fit(screen_width, screen_height);
  size_t slot = 0;
  for (auto& transfer : ui_->transfer_notifications) {
    const auto& id = transfer.first;
    auto& notification = transfer.second;
    auto& info = notification.info;
    if (!files.count(id) && !pending_files.count(id) && info.status != Status::Completed &&
        info.status != Status::Failed && info.status != Status::Cancelled) {
      info.status = Status::Failed;
      info.rate_bps = 0;
    }
    const bool completed = info.status == Status::Completed;
    const bool failed = info.status == Status::Failed;
    const auto browser = ui_->file_browsers.find(info.remote_id);
    const bool in_browser = browser != ui_->file_browsers.end() && browser->second->PresentsTransfers();
    const bool result_presented = in_browser && browser->second->PresentsResult(id, info.status);
    if (!notification.presentation.ShowNotification(in_browser, result_presented) ||
        slot >= layout.capacity()) {
      if (notification.window) {
        (*notification.window)->hide();
        notification.window.reset();
      }
      continue;
    }
    const bool created = !notification.window;
    if (created) {
      notification.window.emplace(ui::FileTransferNotification::create());
      const auto dismiss = [this, id] {
        const auto found = ui_->transfer_notifications.find(id);
        if (found == ui_->transfer_notifications.end()) return;
        found->second.presentation.dismissed = true;
        if (found->second.window) (*found->second.window)->hide();
      };
      (*notification.window)->on_dismissed(dismiss);
      (*notification.window)->on_cancel_requested([this, id] { CancelFileTransfer(id); });
      (*notification.window)->window().on_close_requested([dismiss] {
        dismiss();
        return slint::CloseRequestResponse::KeepWindowShown;
      });
    }
    auto& component = *notification.window;
    ui::FileTransferEntry entry;
    entry.name = UiText(info.file_name);
    switch (info.status) {
      case Status::Queued: entry.status = UiText(localization::queued[localization_language_index_]); break;
      case Status::Sending: entry.status = UiText(localization::sending[localization_language_index_]); break;
      case Status::Receiving: entry.status = UiText(localization::receiving[localization_language_index_]); break;
      case Status::Completed: entry.status = UiText(localization::completed[localization_language_index_]); break;
      case Status::Failed: entry.status = UiText(localization::failed[localization_language_index_]); break;
      case Status::Cancelling: entry.status = UiText(localization::cancelling[localization_language_index_]); break;
      case Status::Cancelled: entry.status = UiText(localization::cancelled[localization_language_index_]); break;
    }
    entry.progress = completed ? 1.0f : info.file_size == 0 ? 0.0f
        : std::clamp(static_cast<float>(info.sent_bytes) / info.file_size, 0.0f, 1.0f);
    entry.speed = UiText(FormatTransferRate(info.rate_bps));
    entry.size = UiText(FormatFileSize(info.sent_bytes) + " / " + FormatFileSize(info.file_size));
    component->set_entry(entry);
    auto display_id = info.remote_id;
    std::erase_if(display_id, [](unsigned char c) { return c < '0' || c > '9'; });
    component->set_remote_id(UiText(display_id));
    component->set_heading(UiText(localization::file_sending_progress[localization_language_index_]));
    component->set_transferring(info.status == Status::Sending);
    component->set_completed(completed);
    component->set_failed(failed);
    component->set_cancelled(info.status == Status::Cancelled || info.status == Status::Cancelling);
    component->set_can_cancel(info.status == Status::Queued || info.status == Status::Sending);
    component->set_cancel_text(UiText(localization::cancel[localization_language_index_]));
    auto& window = component->window();
    const auto size = window.size();
    const float scale = std::max(window.scale_factor(), 0.01f);
    if (created || std::abs(size.width / scale - layout.width) > 0.5f ||
        std::abs(size.height / scale - layout.height) > 0.5f) {
      window.set_size(slint::LogicalSize({layout.width, layout.height}));
    }
    const auto position = Place(layout, screen_x, screen_y, screen_width, screen_height, slot++);
    if (CanUseGlobalPointerPosition()) {
      const auto current = window.position();
#if defined(__APPLE__)
      if (created || std::abs(current.x / scale - position.x) > 0.5f ||
          std::abs(current.y / scale - position.y) > 0.5f)
        window.set_position(slint::LogicalPosition({position.x, position.y}));
#else
      const auto x = static_cast<int32_t>(std::lround(position.x * desktop_scale));
      const auto y = static_cast<int32_t>(std::lround(position.y * desktop_scale));
      if (created || current.x != x || current.y != y)
        window.set_position(slint::PhysicalPosition({x, y}));
#endif
    }
    if (!window.is_visible()) {
      // Wait until native placement and focus restoration can be synchronous.
      if (!NativeWindowReady(window)) continue;
#if _WIN32
      // Tool windows stay out of Alt-Tab and must not interrupt remote input.
      const auto configure = [&] {
        const HWND hwnd = window.win32_hwnd();
        if (!hwnd) return;
        SetWindowLongPtr(hwnd, GWL_EXSTYLE,
            (GetWindowLongPtr(hwnd, GWL_EXSTYLE) | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE) & ~WS_EX_APPWINDOW);
        SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0,
            SWP_NOMOVE | SWP_NOSIZE | SWP_FRAMECHANGED | SWP_NOACTIVATE);
      };
      configure();
#endif
#if defined(__APPLE__)
      ShowFileTransferNotification(window.appkit_view(), [&window] { window.show(); });
#else
      component->show();
#endif
#if _WIN32
      configure();
#endif
    }
  }
  if (slot == 0) ui_->transfer_display = 0;
}

bool GuiApplication::ValidateSelfHostedSettingsFromUi(bool gallery_window) {
  auto& main = ui_->Window(gallery_window);
  const auto input = std::string(main->get_server_host());
  MiniRtcSignalServerAddress address{};
  if (MiniRtcParseSignalServerAddress(input.data(), input.size(), &address) != 0) {
    main->set_self_host_settings_error(UiText(
        localization::self_hosted_address_invalid[localization_language_index_]));
    return false;
  }
  const auto port = address.port ? std::optional<int>(address.port) : ParsePort(main->get_server_port());
  if (!port) {
    main->set_self_host_settings_error(UiText(
        localization::self_hosted_port_invalid[localization_language_index_]));
    return false;
  }
  main->set_server_host(UiText(std::string(address.host) + address.target));
  main->set_server_port(UiText(std::to_string(*port)));
  main->set_self_host_settings_error("");
  return true;
}

bool GuiApplication::SaveSettingsFromUi(bool gallery_window) {
#ifdef _WIN32
  // A later setter can fail after earlier values were persisted. Reconcile
  // with the host on the next status even when no config request was sent.
  if (managed_host_frontend_)
    local_host_status_.config_dirty = local_host_status_.identity_dirty = true;
#endif
  const auto previous_server = GetSignalServerSettings(*config_center_);
  const bool previous_ip_enabled = config_center_->IsIpDirectEnabled();
  const auto previous_connection_mode = config_center_->GetConnectionMode();
  auto& main = ui_->Window(gallery_window);
  main->set_settings_save_error("");
  if (main->get_trusted_devices_only() && !trusted_devices_) {
    main->set_settings_save_error(UiText(localization::Literal(
        "无法读取设备身份或可信列表，请修复后再启用。", localization_language_index_)));
    return false;
  }
  const bool has_endpoint = main->get_self_hosted_enabled() ||
      !std::string(main->get_server_host()).empty() ||
      !std::string(main->get_server_port()).empty();
  if (has_endpoint && !ValidateSelfHostedSettingsFromUi(gallery_window)) {
    main->set_settings_tab(0);
    main->set_self_host_settings_open(true);
    return false;
  }
  const auto wall_settings = gallery::StreamSettings::FromIndices(
      main->get_gallery_resolution_draft(), main->get_gallery_frame_rate_draft(),
      main->get_gallery_bandwidth_draft());
  const bool wall_changed = wall_settings &&
      (wall_settings->resolution != ui_->gallery.stream_settings.resolution ||
       wall_settings->frame_rate != ui_->gallery.stream_settings.frame_rate ||
       wall_settings->bandwidth_mbps != ui_->gallery.stream_settings.bandwidth_mbps);
  if (!wall_settings) {
    main->set_gallery_settings_error(UiText(
        localization::Literal("保存失败，请重试", localization_language_index_)));
    main->set_settings_tab(1);
    return false;
  }
  const bool privacy_cover_available = main->get_privacy_black_screen_available();
  const int privacy_cover_style = std::clamp(main->get_privacy_cover_index(), 0, 4);
  std::uint32_t privacy_cover_color_rgb = config_center_->GetPrivacyCoverColorRgb();
  const std::string privacy_cover_image_path(main->get_privacy_cover_image_path());
  if (privacy_cover_available) {
    const auto entered_color = ParsePrivacyCoverColorRgb(
        std::string(main->get_privacy_cover_color_rgb()));
    if (entered_color) {
      privacy_cover_color_rgb = *entered_color;
    } else if (privacy_cover_style ==
               static_cast<int>(PrivacyCoverStyle::kCustomColor)) {
      main->set_settings_save_error(UiText(
          localization::privacy_cover_color_invalid[localization_language_index_]));
      return false;
    }
    if (!privacy_cover_image_path.empty() &&
        !PrivacyCoverImagePathValid(privacy_cover_image_path)) {
      main->set_settings_save_error(UiText(
          localization::privacy_cover_image_invalid[localization_language_index_]));
      return false;
    }
    if (privacy_cover_style ==
        static_cast<int>(PrivacyCoverStyle::kCustomImage)) {
      if (privacy_cover_image_path.empty()) {
        main->set_settings_save_error(UiText(
            localization::privacy_cover_image_invalid[localization_language_index_]));
        return false;
      }
      std::error_code image_error;
      if (!std::filesystem::is_regular_file(
              PathFromUtf8(privacy_cover_image_path), image_error) || image_error) {
        main->set_settings_save_error(UiText(
            localization::privacy_cover_image_invalid[localization_language_index_]));
        return false;
      }
    }
  }
  if ((has_endpoint && config_center_->SetServerEndpoint(
          std::string(main->get_server_host()), *ParsePort(main->get_server_port())) != 0) ||
      config_center_->SetSelfHosted(main->get_self_hosted_enabled()) != 0) {
    main->set_self_host_settings_error(UiText(
        localization::self_hosted_save_failed[localization_language_index_]));
    main->set_settings_tab(0);
    main->set_self_host_settings_open(true);
    return false;
  }
  AccountEndpointChanged();
  if (config_center_->SetIpDirectEnabled(main->get_ip_direct_enabled_draft()) != 0) {
    main->set_settings_save_error(UiText(
        localization::Literal("无法保存 IP 连接设置，请重试。", localization_language_index_)));
    return false;
  }
  if (config_center_->SetPrivacyLocalUnlock(main->get_privacy_local_unlock_allowed()) != 0) {
    main->set_settings_save_error(UiText(
        localization::Literal("无法保存隐私屏解锁设置，请重试。", localization_language_index_)));
    return false;
  }
  if (privacy_cover_available) {
    // The cover selector is authoritative. SetPrivacyCoverStyle itself keeps
    // the legacy black-screen boolean in sync; custom payloads stay local.
    const auto save_cover_error = [&] {
      main->set_settings_save_error(UiText(
          localization::Literal("保存失败，请重试", localization_language_index_)));
      return false;
    };
    const int cover = privacy_cover_style;
    if (cover == static_cast<int>(PrivacyCoverStyle::kCustomImage)) {
      if (config_center_->SetPrivacyCoverImagePath(privacy_cover_image_path) != 0 ||
          config_center_->SetPrivacyCoverColorRgb(privacy_cover_color_rgb) != 0 ||
          config_center_->SetPrivacyCoverStyle(cover) != 0)
        return save_cover_error();
    } else if (config_center_->SetPrivacyCoverStyle(cover) != 0 ||
               config_center_->SetPrivacyCoverColorRgb(privacy_cover_color_rgb) != 0 ||
               config_center_->SetPrivacyCoverImagePath(privacy_cover_image_path) != 0) {
      return save_cover_error();
    }
  }
  if (config_center_->SetDesktopRealtimeRateControl(main->get_desktop_realtime_rate_control()) != 0) {
    main->set_settings_save_error(UiText(localization::Literal(
        "保存失败，请重试", localization_language_index_)));
    return false;
  }
  if (config_center_->SetPauseVideoWhenMinimized(main->get_pause_video_when_minimized()) != 0) {
    main->set_settings_save_error(UiText(
        localization::Literal("保存失败，请重试", localization_language_index_)));
    return false;
  }
  try {
    const bool listen_all = main->get_lan_listen_all_draft();
    if (LanAvailable() && main->get_ip_direct_enabled_draft()) {
      lan_->SetListenAll(listen_all);
    } else if (lan_) {
      // Persist the preference without rebinding a disabled/stopping listener.
      if (listen_all != lan_->identity().listen_all())
        lan_->identity().SaveListenerMode(listen_all, {});
    } else if (listen_all != main->get_lan_listen_all()) {
      // Do not open/create an inactive identity when this preference is unchanged.
      lan::Identity identity(path_manager_->GetConfigPath() / "lan");
      identity.Load();
      if (listen_all != identity.listen_all())
        identity.SaveListenerMode(listen_all, {});
    }
  } catch (const std::exception& error) {
    if (config_center_->SetIpDirectEnabled(previous_ip_enabled) != 0 ||
        config_center_->SetConnectionMode(previous_connection_mode) != 0)
      LOG_ERROR("Failed to restore IP availability after listener settings failure");
    main->set_settings_tab(0);
    main->set_settings_save_error(
        main->global<ui::LanStrings>().invoke_error_message(UiText(error.what())));
    return false;
  }
  language_button_value_ =
      std::clamp(main->get_language_index(), 0, localization::kSystemLanguage);
  video_encode_format_button_value_ = std::clamp(main->get_codec_index(), 0, static_cast<int>(MiniRtcVideoCodec::H265));
  enable_self_hosted_ = main->get_self_hosted_enabled();
#if !defined(__OHOS__)
  enable_autostart_ = main->get_autostart_enabled();
#endif
  enable_daemon_ = main->get_daemon_enabled();

  localization_language_ =
      static_cast<ConfigCenter::LANGUAGE>(language_button_value_);
  localization_language_index_ = localization::detail::ClampLanguageIndex(language_button_value_);
  config_center_->SetLanguage(localization_language_);
  SyncPrivacyScreenSettings();
  config_center_->SetVideoEncodeFormat(
      static_cast<ConfigCenter::VIDEO_ENCODE_FORMAT>(
          video_encode_format_button_value_));
  const auto bitrate = main->get_default_bitrate_values()->row_data(main->get_default_bitrate_index());
  const bool was_overlay_visible = config_center_->ShowNetworkOverlay();
  if (!bitrate || config_center_->SetDesktopPreferences({main->get_prefer_fast_lan(),
          main->get_discover_paired_shortcuts(), main->get_show_network_overlay(),
          main->get_silent_autostart(), main->get_auto_gap(),
          static_cast<ConfigCenter::TURN_MODE>(main->get_turn_mode_index()),
          *bitrate, main->get_default_cursor_index()}) != 0) {
    main->set_settings_tab(2);
    main->set_settings_save_error(UiText(localization::Literal("保存失败，请重试", localization_language_index_)));
    return false;
  }
  if (const bool visible = config_center_->ShowNetworkOverlay(); visible != was_overlay_visible)
    ApplyNetworkOverlayVisibility(visible);
#if !defined(__OHOS__)
  bool identity_ready = true;
#ifdef _WIN32
  // A portable/Debug save only writes the per-user login entry; never arm the
  // machine service from this path.
  identity_ready = !enable_autostart_ || !SupportsServiceAutostart() ||
                   PrepareSharedGuiIdentity(false);
#endif
  if (!identity_ready || config_center_->SetAutostart(enable_autostart_) != 0) {
    enable_autostart_ = config_center_->IsEnableAutostart();
    main->set_autostart_enabled(enable_autostart_);
    main->set_settings_save_error(UiText(
#ifdef _WIN32
        localization::Literal(SupportsServiceAutostart()
            ? "无法配置无人值守服务，请检查管理员权限和安装文件。"
            : "保存失败，请重试", localization_language_index_)));
#else
        localization::Literal("保存失败，请重试", localization_language_index_)));
#endif
    return false;
  }
#endif
  if (config_center_->SetDaemon(enable_daemon_) != 0) {
    enable_daemon_ = config_center_->IsEnableDaemon();
    main->set_daemon_enabled(enable_daemon_);
    main->set_settings_save_error(UiText(
        localization::Literal("保存失败，请重试", localization_language_index_)));
    return false;
  }
  if (config_center_->SetSaveRemotePreviews(main->get_save_remote_previews()) != 0) {
    LOG_ERROR("Failed to save remote preview preference");
  }
  if (thumbnail_->SetSavePreviews(config_center_->IsSaveRemotePreviews()) != 0) {
    LOG_ERROR("Failed to clear saved remote previews");
  }
  reload_recent_connections_ = true;
#if defined(_WIN32) || defined(__APPLE__) || (defined(__linux__) && !defined(__OHOS__))
  if (config_center_->SetPrivacyScreen(main->get_privacy_on_connect_enabled()) !=
      0) {
    main->set_privacy_on_connect_enabled(
        config_center_->IsEnablePrivacyScreen());
  }
#endif

  const std::string path(main->get_file_save_path());
  std::memset(file_transfer_save_path_buf_, 0,
              sizeof(file_transfer_save_path_buf_));
  std::strncpy(file_transfer_save_path_buf_, path.c_str(),
               sizeof(file_transfer_save_path_buf_) - 1);
  config_center_->SetFileTransferSavePath(path);

  if (wall_changed) {
    if (config_center_->SetDeskHubStreamSettings(*wall_settings) != 0) {
      main->set_gallery_settings_error(UiText(
          localization::Literal("保存失败，请重试", localization_language_index_)));
      main->set_settings_tab(1);
      return false;
    }
    ui_->gallery.stream_settings = *wall_settings;
    std::shared_lock lock(remote_sessions_mutex_);
    for (const auto& [_, props] : remote_sessions_)
      if (props && !props->closing_ && props->wall_managed_)
        props->preview_needs_sync_ = true;
    ui_->gallery_synced = {};
  }
  if (main->get_privacy_setting_available() &&
      SetHostFileTransferAllowed(main->get_host_file_transfer_allowed()) != 0) {
    main->set_host_file_transfer_allowed(config_center_->HostFileTransferAllowed());
    main->set_settings_save_error(UiText(localization::Literal("保存失败，请重试", localization_language_index_)));
    return false;
  }
  if (config_center_->SetTrustedDevicesOnly(main->get_trusted_devices_only()) != 0 ||
      (CanConfigureSameAccountControl() &&
       config_center_->SetAllowSameAccountControl(main->get_allow_same_account_control()) != 0) ||
      (main->get_remote_assist_available() &&
       config_center_->SetRemoteAssistAllowed(main->get_allow_remote_assist()) != 0)) {
    main->set_settings_save_error(UiText(localization::Literal(
        "无法保存可信设备设置，请重试。", localization_language_index_)));
    return false;
  }
  ApplyIncomingAssistancePolicy();
  if (!PublishSharedIdentity(true)) {
    main->set_settings_save_error(UiText(localization::Literal(
        "保存失败，请重试", localization_language_index_)));
    return false;
  }
  if (!SaveNetworkOverlayPresetsFromUi(gallery_window)) return false;
#ifndef __OHOS__
  if (config_center_->SetAutomaticUpdateChecks(main->get_automatic_update_checks()) != 0 ||
      main->get_update_channel_index() < 0 || main->get_update_channel_index() > 1 ||
      config_center_->SetUpdateChannel(
          main->get_update_channel_index() == 1
              ? ConfigCenter::UPDATE_CHANNEL::BETA
              : ConfigCenter::UPDATE_CHANNEL::STABLE) != 0) {
    main->set_settings_tab(0);
    main->set_settings_save_error(UiText(localization::Literal(
        "保存失败，请重试", localization_language_index_)));
    return false;
  }
#endif
  ApplySettingsFromConfig(previous_server !=
                          GetSignalServerSettings(*config_center_));
  ResetSettingsUi(gallery_window);
  ui_->gallery_synced = {};
  return true;
}

void GuiApplication::RefreshPortablePreferences() {
  language_button_value_ = static_cast<int>(config_center_->GetLanguage());
  localization_language_ = config_center_->GetLanguage();
  localization_language_index_ = localization::detail::ClampLanguageIndex(language_button_value_);
  video_encode_format_button_value_ = static_cast<int>(config_center_->GetVideoEncodeFormat());
  language_button_value_last_ = language_button_value_;
  video_encode_format_button_value_last_ = video_encode_format_button_value_;
  if (!ui_) return;
  UpdateLocalization();
  ResetSettingsUi();
  ResetSettingsUi(true);
  SyncBitrateTierModels();
  ApplyNetworkOverlayLayoutToStreams(config_center_->GetNetworkOverlayConfig());
  ApplyNetworkOverlayVisibility(config_center_->ShowNetworkOverlay());
  // Existing sessions keep their negotiated settings. Refresh the media
  // template and the live DeskHub defaults once sessions have drained.
  ui_->portable_media_refresh_pending = true;
}

void GuiApplication::ApplySettingsFromConfig(bool reconnect) {
  language_button_value_ = static_cast<int>(config_center_->GetLanguage());
  localization_language_index_ = localization::detail::ClampLanguageIndex(language_button_value_);
  localization_language_ = config_center_->GetLanguage();
  video_encode_format_button_value_ = static_cast<int>(config_center_->GetVideoEncodeFormat());
  enable_self_hosted_ = config_center_->IsSelfHosted();
  enable_autostart_ = config_center_->IsEnableAutostart();
  enable_daemon_ = config_center_->IsEnableDaemon();
  SyncPrivacyScreenSettings();
  const auto path = config_center_->GetFileTransferSavePath();
  std::snprintf(file_transfer_save_path_buf_, sizeof(file_transfer_save_path_buf_), "%s", path.c_str());
  const auto host = config_center_->GetSignalServerHost();
  std::snprintf(signal_server_ip_self_, sizeof(signal_server_ip_self_), "%s", host.c_str());
  const int port = config_center_->GetSignalServerPort();
  const auto port_text = port > 0 ? std::to_string(port) : std::string{};
  std::snprintf(signal_server_port_self_, sizeof(signal_server_port_self_), "%s", port_text.c_str());
  language_button_value_last_ = language_button_value_;
  video_encode_format_button_value_last_ = video_encode_format_button_value_;
  enable_self_hosted_last_ = enable_self_hosted_;
  enable_autostart_last_ = enable_autostart_;
  enable_daemon_last_ = enable_daemon_;
  file_transfer_save_path_last_ = path;
#if defined(__linux__) && !defined(__OHOS__)
  HeadlessConsole::Instance().SetLanguage(localization_language_index_);
#endif
  if (ui_) {
    ui_->localized_language = -1;
    for (const auto& window : {ui_->main, ui_->wall})
      window->set_ip_direct_enabled(config_center_->IsIpDirectEnabled());
    if (!ui_->main->get_settings_open()) ResetSettingsUi();
    if (!ui_->wall->get_settings_open()) ResetSettingsUi(true);
  }
  ApplyLanSettings();
  if (reconnect) AccountEndpointChanged();
  ApplyIncomingAssistancePolicy();
  if (reconnect && !HasActiveSession()) {
    // Tick recreates the peer after asynchronous cleanup, using the committed
    // configuration. Keep the application and its console running throughout.
    CloseAllRemoteSessions();
  } else {
    MiniRtcConnectionParams params{};
    params.video_codec = config_center_->GetVideoEncodeFormat();
    params.hardware_acceleration = true;
    params.turn_mode = static_cast<MiniRtcTurnMode>(config_center_->GetTurnMode());
    params.desktop_encoding_mode = config_center_->GetDesktopEncodingMode();
    if (params.video_codec != preferred_video_codec_ || params.turn_mode != params_.turn_mode ||
        params.desktop_encoding_mode != params_.desktop_encoding_mode) {
      // Keep the outgoing peer template in sync with the listener.
      if (!peer_ || PeerUpdateConnectionParams(peer_, params) == 0) {
        preferred_video_codec_ = params.video_codec;
        params_.turn_mode = params.turn_mode;
        params_.desktop_encoding_mode = params.desktop_encoding_mode;
      } else {
        LOG_ERROR("Failed to apply connection settings without reconnecting");
      }
    }
  }
}

void GuiApplication::ConnectFromUi(const std::string& input) {
  ui_->gallery_auth_id.clear();
  if (input.rfind("lan-", 0) == 0) {
    if (!LanAvailable()) return;
    if (auto existing = FindRemoteSession(input);
        existing && existing->connection_established_) {
      ShowStreamWindow(existing);
      return;
    }
    for (const auto& [_, recent] : recent_connections_)
      if (recent.remote_id == input && !recent.lan.device_id.empty()) {
        ui_->main->invoke_request_lan_connection(
            UiText(lan::FormatEndpoint(recent.lan.address, recent.lan.port)),
            UiText(recent.lan.device_id), !recent.auto_paired);
        return;
      }
    return;
  }

  const std::string remote_id = CompactPeerId(input);
  if (!gallery::Workspace::ValidId(remote_id)) {
    ui_->main->set_connection_input_error(
        UiText(localization::Literal("请输入有效的 9 位设备 ID", localization_language_index_)));
    return;
  }
  ui_->main->set_connection_input_error("");
  if (auto existing = FindRemoteSession(remote_id);
      existing && !existing->closing_ && existing->connection_established_) {
    ShowStreamWindow(existing);
    return;
  }

  for (const auto& [_, connection] : recent_connections_) {
    if (connection.remote_id == remote_id) {
      ConnectTo(remote_id, connection.password.c_str(),
                connection.remember_password);
      SampleSessionDisplayRefresh(remote_id);
      return;
    }
  }
  ConnectTo(remote_id, "", false);
  SampleSessionDisplayRefresh(remote_id);
}

void GuiApplication::SampleSessionDisplayRefresh(const std::string& remote_id) {
  auto props = FindRemoteSession(remote_id);
  if (!props) return;
  const double refresh_hz = RefreshRateForSlintWindow(ui_->main->window());
  props->display_refresh_hz_.store(refresh_hz > 0.0 ? refresh_hz : 0.0,
                                   std::memory_order_relaxed);
}

void GuiApplication::ProcessLanConnectLaunchOption() {
  const auto& options = GetLaunchOptions();
  if (!options.lan_connect) return;
  const std::string endpoint = Trim(options.lan_endpoint);
  // Validate with the same parser the UI dialog uses. Malformed input lands
  // in the same error surface instead of reaching the transport.
  try {
    lan::ParseEndpoint(endpoint, 52888);
  } catch (const std::exception& error) {
    LOG_WARN("--lan-connect rejected: {}", error.what());
    ui_->main->set_connection_input_error(UiText(error.what()));
    return;
  }
  if (!LanAvailable()) {
    LOG_WARN("--lan-connect for {} dropped: LAN transport unavailable", endpoint);
    ui_->main->set_connection_input_error(
        UiText(lan_error_.empty() ? "Busy" : lan_error_));
    return;
  }
  // The password never travels through argv. With FARLINK_LAN_PASSWORD set,
  // enter the same dialog state machine a typed password uses, so a failure
  // exposes the same Retry/Cancel lane and retry keeps the launch mode.
  const char* password = std::getenv("FARLINK_LAN_PASSWORD");
  if (password && password[0] != '\0') {
    LOG_INFO("--lan-connect {} (view-only={})", endpoint, options.view_only);
    ui_->main->invoke_request_lan_connection_credential(
        UiText(endpoint), UiText(password), slint::SharedString{});
    return;
  }
  // Without a password, open the ordinary dialog with the endpoint filled
  // in. This is the identical code path a user triggers by typing the
  // address into the main window: validation, remembered-password prefill
  // and retry-after display all come from the same callback.
  LOG_INFO("--lan-connect {}: no password in FARLINK_LAN_PASSWORD, opening the UI dialog", endpoint);
  ui_->main->invoke_request_lan_connection(UiText(endpoint), slint::SharedString{}, true);
}

void GuiApplication::ShowStreamWindow(const std::shared_ptr<RemoteSession>& session) {
  session->stream_window_open_ = true;
  if (auto* view = FindStreamView(session->remote_id_)) {
    auto& window = view->window->window();
    window.set_minimized(false);
    view->window->show();
#if defined(__APPLE__)
    MacActivateWindow(window.appkit_view());
#elif defined(_WIN32)
    SetForegroundWindow(window.win32_hwnd());
#elif defined(__linux__) && !defined(__OHOS__)
    if (window.wayland_surface()) {
      platform::ActivateWaylandWindow(window.wayland_display(), window.wayland_surface(), {});
    } else {
      if (!ui_->x11_focus_display) ui_->x11_focus_display = XOpenDisplay(nullptr);
      X11ActivateWindow(ui_->x11_focus_display, std::string(view->window->get_session_title()));
    }
#endif
  }
}

void GuiApplication::CloseDisconnectedSessions() {
  struct RestartSchedule {
    updates::RecoverableSession session;
    std::string saved_password;
    updates::HostRestartNotice notice;
  };
  std::vector<std::string> closed;
  std::vector<RestartSchedule> restart_schedules;
  {
    std::shared_lock lock(remote_sessions_mutex_);
    for (const auto& [id, props] : remote_sessions_) {
      if (props && props->remote_close_pending_.exchange(false)) {
        closed.push_back(id);
#ifndef __OHOS__
        if (props->host_restarting_.load(std::memory_order_acquire)) {
          RestartSchedule sched;
          sched.session.is_lan = (props->lan_session_ != nullptr);
          sched.session.remote_id = id;
          sched.session.lan_address = props->lan_endpoint_address_;
          sched.session.lan_port = props->lan_endpoint_port_;
          sched.session.lan_device_id = props->lan_device_id_;
          sched.session.remember_password = props->remember_password_;
          sched.session.watch_only = props->watch_only_;
          if (props->remember_password_ && props->remote_password_[0] != '\0') {
            sched.saved_password = props->remote_password_;
          }
          sched.notice.reason = "update";
          sched.notice.retry_after_ms =
              props->host_restart_retry_after_ms_.load(std::memory_order_relaxed);
          sched.notice.window_ms =
              props->host_restart_window_ms_.load(std::memory_order_relaxed);
          restart_schedules.push_back(std::move(sched));
        }
#endif
      }
    }
  }
  // CloseRemoteSession drains transport callbacks and takes the session map
  // lock. Do this on the UI thread, outside both the callback and map lock.
  for (const auto& id : closed) DisconnectSession(id);
#ifndef __OHOS__
  if (!restart_schedules.empty() && ui_) {
    const auto now = updates::HostReconnectScheduler::Clock::now();
    for (auto& sched : restart_schedules) {
      if (sched.session.is_lan &&
          (sched.session.lan_address.empty() || sched.session.lan_port == 0)) {
        for (const auto& [_, recent] : recent_connections_) {
          if (recent.remote_id == sched.session.remote_id) {
            sched.session.lan_address = recent.lan.address;
            sched.session.lan_port = recent.lan.port;
            if (sched.session.lan_device_id.empty())
              sched.session.lan_device_id = recent.lan.device_id;
            if (sched.saved_password.empty() && recent.remember_password)
              sched.saved_password = recent.password;
            break;
          }
        }
      } else if (!sched.session.is_lan && sched.saved_password.empty()) {
        for (const auto& [_, recent] : recent_connections_) {
          if (recent.remote_id == sched.session.remote_id && recent.remember_password) {
            sched.saved_password = recent.password;
            sched.session.remember_password = true;
            break;
          }
        }
      }
      LOG_INFO("Scheduling auto-reconnect after host update restart: id={}, lan={}",
               sched.session.remote_id, sched.session.is_lan);
      ui_->host_reconnects.Schedule(std::move(sched.session),
                                    std::move(sched.saved_password),
                                    sched.notice, now);
    }
  }
#endif
}

void GuiApplication::DisconnectSession(const std::string& remote_id) {
#ifndef __OHOS__
  if (ui_) ui_->host_reconnects.Cancel(remote_id);
#endif
  // A user disconnect also cancels work that could reconnect this device.
  // Mark in place: this can run while SyncGallery is iterating the queue.
  for (auto& operation : ui_->batch_operations) {
    if (operation.id == remote_id) {
      operation.state = SlintUi::BatchOperation::State::Finished;
      operation.password.reset();
    }
  }
  CancelPendingConnection(remote_id);
  if (ui_->gallery_requested_auth == remote_id)
    ui_->gallery_requested_auth.clear();
  if (ui_->gallery_auth_id == remote_id) {
    ui_->gallery_auth_id.clear();
    show_connection_status_window_ = false;
  }
  std::shared_ptr<RemoteSession> props;
  {
    std::shared_lock lock(remote_sessions_mutex_);
    if (const auto found = remote_sessions_.find(remote_id);
        found != remote_sessions_.end()) {
      props = found->second;
    }
  }
  if (!props) {
    return;
  }
  if (controlled_remote_id_ == remote_id) {
    ReleaseControl();
    devices_.ForceResetInputCapture();
  }
    ReleasePressedInput();
  keyboard_.ReleaseRemotePressedKeys(remote_id, "stream_window_closed");
  CloseRemoteSession(props);
  ResetRemoteSessionResources(props);
  {
    std::unique_lock lock(remote_sessions_mutex_);
    remote_sessions_.erase(remote_id);
  }
  if (connection_dialog_target_ == remote_id) connection_dialog_target_.clear();
}

void GuiApplication::SyncCursorMode(StreamView& view, int64_t connection_epoch) {
  auto& session = *view.session;
  const bool supported = view.SupportsCursorModes();
  auto& stream = view.window;
  stream->set_cursor_mode_supported(supported);
  stream->set_cursor_mode_index(supported ? view.cursor_preference : 0);
  const bool new_connection = connection_epoch != view.cursor_connection_epoch;
  if (new_connection) {
#if defined(_WIN32)
    stream->set_pointer_released(false);
#endif
    stream->invoke_reset_input_state();
    view.ResetPointerMotion();
  }
  if (!supported || new_connection) {
    view.cursor_request = -1;
    view.cursor_connection_epoch = connection_epoch;
    view.cursor_send_failed = false;
    view.applied_cursor_ack = kCursorModeAckNone;
    // Discard the previous connection/request's acknowledgement before the
    // next request is sent. Otherwise a repeated mode selection can accept a
    // stale ACK that still echoes the same mode.
    session.cursor_mode_ack_.store(kCursorModeAckNone, std::memory_order_release);
  }
  if (supported && session.control_mouse_ && view.cursor_request != view.cursor_preference) {
    // A request can be retransmitted without changing the enum. Clear the
    // last ACK first so it cannot be mistaken for the new request's result.
    session.cursor_mode_ack_.store(kCursorModeAckNone, std::memory_order_release);
    RemoteAction action{};
    action.type = ControlType::cursor_mode_request;
    action.cursor_mode = static_cast<CursorMode>(view.cursor_preference);
    const auto message = action.to_json();
    view.cursor_send_failed = MiniRtcSendReliableDataFrame(
        session.peer_, message.data(), message.size(), session.control_data_label_.c_str()) != 0;
    view.cursor_request_tick = SDL_GetTicks();
    view.cursor_request = view.cursor_preference;
  }
  const int ack = supported ? session.cursor_mode_ack_.load() : -1;
  const bool matches = ack >= 0 && ack / 2 == view.cursor_request;
  // Keep the applied mode until its replacement arrives within this connection.
  if (matches || !supported || new_connection) {
    if (matches && view.applied_cursor_ack != ack) {
      LOG_INFO("Cursor mode applied: request={}, embedded={}", view.cursor_request, (ack & 1) != 0);
      view.applied_cursor_ack = ack;
    }
    view.cursor_embedded = matches && (ack & 1);
    const bool relative = view.cursor_embedded && ack / 2 != static_cast<int>(CursorMode::controller);
    if (relative != view.relative_input) {
      if (ui_->gallery_control_id.empty() && controlled_remote_id_ == session.remote_id_) {
        if (!ui_->pressed_mouse_buttons.empty()) ReleasePressedInput(true);
        else ResetPointerMotion();
      } else {
        view.ResetPointerMotion();
      }
      view.align_next_absolute = matches && !relative && !new_connection;
      view.relative_input = relative;
    }
  }
  const char* status = "";
  if (view.cursor_save_failed) status = "保存失败，请重新选择";
  else if (supported && session.control_mouse_) {
    if (view.cursor_send_failed) status = "发送失败，请重新选择";
    else if (!matches) status = SDL_GetTicks() - view.cursor_request_tick < 5000
                                 ? "正在切换…" : "未收到确认，请重新选择";
    else if (view.cursor_embedded && view.cursor_request == static_cast<int>(CursorMode::controller))
      status = "共享画面已包含光标";
    else if (!view.cursor_embedded && view.cursor_request == static_cast<int>(CursorMode::host))
      status = "当前采集方式使用本地光标";
  }
  stream->set_cursor_mode_status(status);
}

void GuiApplication::ResetPointerMotion() {
  ui_->pointer_motion.Reset();
  ui_->wall->global<ui::RemoteCursor>().invoke_reset();
  for (auto& [_, stream] : ui_->streams) stream.pointer_motion.Reset();
  if (auto* view = FindStreamView(controlled_remote_id_); view && ui_->gallery_control_id.empty())
    view->ResetPointerMotion();
}

std::optional<VideoPoint> GuiApplication::MapRemotePointer(
    RemoteSession& session, float x, float y, VideoPoint* relative_delta) {
  const bool gallery = !ui_->gallery_control_id.empty();
  auto* view = gallery ? nullptr : FindStreamView(session.remote_id_);
  if (!gallery && !view) return std::nullopt;
  const auto width = gallery ? ui_->wall->get_gallery_video_width()
                             : view->window->get_video_area_width();
  const auto height = gallery ? ui_->wall->get_gallery_video_height()
                              : view->window->get_video_area_height();
  int video_width, video_height;
  {
    std::lock_guard lock(session.video_frame_mutex_);
    video_width = session.video_width_;
    video_height = session.video_height_;
  }
  const auto& cursor = gallery ? ui_->wall->global<ui::RemoteCursor>()
                               : view->window->global<ui::RemoteCursor>();
  const auto rect = VideoContentRect::Fit(width, height, video_width, video_height);
  if (!rect || !(x >= 0 && x <= width && y >= 0 && y <= height)) {
    if (view) view->relative_pointer.Reset();
    cursor.set_adjusted_x(-1);
    cursor.set_outside_video(true);
    return std::nullopt;
  }
  const int percent = config_center_->GetMouseSensitivityPercent();
  if (view && view->relative_input) {
    const auto point = rect->Normalize(x, y);
    cursor.set_outside_video(!point);
    if (!point) view->relative_pointer.Reset();
    else if (relative_delta) *relative_delta = view->relative_pointer.Update({x, y}, *rect, percent);
    return point;
  }
  PointerMotion& motion = gallery ? ui_->pointer_motion : view->pointer_motion;
  if (percent == 100) {
    if (view) view->align_next_absolute = false;
    motion.Reset();
    if (cursor.get_adjusted()) cursor.set_adjusted_x(-1);
  } else {
    if (!cursor.get_adjusted()) motion.Reset();
    if (view && view->align_next_absolute && rect->Normalize(x, y)) {
      std::lock_guard lock(session.remote_cursor_state_mutex_);
      const auto& state = session.remote_cursor_state_;
      const bool host_position_available =
          session.remote_cursor_state_received_ && state.position_valid &&
          state.display_id == session.selected_display_
#if defined(_WIN32)
          && state.render_mode == CursorRenderMode::separate &&
          session.cursor_presentation_.HasFreshSample(SDL_GetTicks())
#endif
          ;
      if (host_position_available) {
        const auto hotspot = rect->Local({state.x, state.y});
        motion.Align({x, y}, {width, height}, hotspot);
        cursor.set_adjusted_x(hotspot.x);
        view->align_next_absolute = false;
      }
    }
    const auto adjusted = motion.Update({x, y}, {width, height}, percent);
    x = adjusted.x;
    y = adjusted.y;
    cursor.set_adjusted_x(x);
    cursor.set_adjusted_y(y);
  }
  const auto point = rect->Normalize(x, y);
  cursor.set_outside_video(!point);
  // The stream takes over local hover after this callback. Do not send the
  // covered move, press or scroll to the peer.
  if (cursor.get_adjusted() && view && ui_->pressed_mouse_buttons.empty() &&
      view->window->invoke_is_local_control_area(x, y)) {
    return std::nullopt;
  }
  return point;
}

void GuiApplication::SendPointerInput(int button, int kind, float x, float y) {
  auto props = FindRemoteSession(controlled_remote_id_);
  if (!props || !props->peer_ || !props->control_mouse_) {
    return;
  }
  if (kind == 0) {
    ReleaseControl();
    return;
  }
  auto* view = ui_->gallery_control_id.empty() ? FindStreamView(props->remote_id_) : nullptr;
#if defined(__APPLE__)
  if (view && kind == 1) {
    view->mac_trackpad_bridge.SuppressMomentumScroll();
  }
#endif
#if defined(__APPLE__) || defined(_WIN32)
  using Press = StreamView::ExportGesture::SecondaryPress;
  if (view && view->shell_export && view->shell_export->outside) {
    // A fresh pointer press inside the stream window proves any prior edge drag
    // has already terminated (e.g. missed OS release callback at a hot corner).
    if (kind == 1) {
      if (view->shell_export->id)
        transfers_.FinishShellDrag(props->remote_id_, view->shell_export->id, {}, false);
      if (view->shell_drop) view->shell_drop->CancelExport();
      view->shell_export.reset();
    } else {
      return;
    }
  }
  if (view && view->shell_export && view->shell_export->deferred != Press::None) {
    if (kind == 3) {
      if (view->shell_export->deferred == Press::AwaitingSource) {
        view->shell_export->last_motion = VideoPoint{x, y};
      }
      return;
    }
    if (kind == 1 && button != 2) ForwardSecondaryPress(*view, false);
  }
#endif
  if (kind == 2 && !ui_->pressed_mouse_buttons.count(button)) {
#if defined(__APPLE__) || defined(_WIN32)
    if (button == 2 && view && view->shell_export && view->shell_export->deferred != Press::None) {
#ifdef __APPLE__
      // A quick secondary tap can reach Slint before the native drag monitor
      // observes the release. Whichever callback arrives first owns the click.
      if (x >= 0 && x < view->window->get_video_area_width() &&
          y >= 0 && y < view->window->get_video_area_height()) {
        ForwardSecondaryPress(*view, true);
        return;
      }
#endif
      view->shell_export->deferred = Press::AwaitingRelease;
    }
#endif
    return;
  }
  const bool relative = view && view->relative_input;
  VideoPoint delta{};
  auto point = MapRemotePointer(*props, x, y, &delta);
  if (!point) {
    if (kind != 2) return;
    point = VideoPoint{ui_->pointer_x, ui_->pointer_y};
  }
#if defined(__APPLE__) || defined(_WIN32)
  if (view && view->shell_drop && !view->window->get_game_mouse_active()) {
    if (kind == 1 && (button == 1 || button == 2) && ui_->pressed_mouse_buttons.empty() &&
        transfers_.ShellDragSupported(props->remote_id_)) {
      std::optional<VideoPoint> source = relative ? std::nullopt : point;
      if (relative) {
        std::lock_guard lock(props->remote_cursor_state_mutex_);
        const auto& cursor = props->remote_cursor_state_;
        if (props->remote_cursor_state_received_ && cursor.position_valid &&
            cursor.display_id == props->selected_display_) source = VideoPoint{cursor.x, cursor.y};
      }
      if (source) ArmShellExport(*view, *source, button == 2);
    } else if (kind == 3 && view->shell_export && !ui_->pressed_mouse_buttons.empty()) {
      BeginShellExport(*view);
    }
  }
#endif

  const uint64_t now_tick = SDL_GetTicks();
  bool resync_both_cursors = false;
  if (relative && view &&
      view->cursor_preference == static_cast<int>(CursorMode::smart) &&
      !view->window->get_game_mouse_active() &&
      config_center_->GetMouseSensitivityPercent() == 100 &&
      ui_->pressed_mouse_buttons.empty() && (kind == 1 || kind == 3)) {
    std::optional<VideoPoint> host_cursor;
    {
      std::lock_guard lock(props->remote_cursor_state_mutex_);
      const auto& cs = props->remote_cursor_state_;
      if (props->remote_cursor_state_received_ && cs.position_valid &&
          cs.display_id == props->selected_display_) {
        host_cursor = VideoPoint{cs.x, cs.y};
      }
    }
    if (host_cursor) {
      const float drift =
          std::hypot(host_cursor->x - point->x, host_cursor->y - point->y);
      if (kind == 1 && drift > 0.008f) {
        resync_both_cursors = true;
      } else if (kind == 3 && view->last_relative_move_tick != 0 &&
                 drift > 0.012f &&
                 now_tick - view->last_relative_move_tick >= 120 &&
                 now_tick - view->last_relative_resync_tick >= 250) {
        resync_both_cursors = true;
      }
    }
  }

  const bool send_relative = relative && !resync_both_cursors;
  RemoteAction action{};
  action.type = ControlType::mouse;
  action.m.x = point->x;
  action.m.y = point->y;
  action.m.position =
      send_relative ? MousePosition::current : MousePosition::absolute;
  // Slint enum order: Cancel=0, Down=1, Up=2, Move=3 and
  // Other=0, Left=1, Right=2, Middle=3.
  if (kind == 3) {
#ifdef __APPLE__
    // The capture tap owns motion in game mode; positional differencing
    // saturates at window edges and must never compete with raw deltas.
    if (game_mode_active_) return;
#endif
    if (send_relative && delta.x == 0 && delta.y == 0) return;
    action.m.flag =
        send_relative ? MouseFlag::move_relative : MouseFlag::move;
    action.m.dx = send_relative ? delta.x : 0.0f;
    action.m.dy = send_relative ? delta.y : 0.0f;
    if (relative && view) {
      view->last_relative_move_tick = now_tick;
    }
  } else if (kind == 1) {
    if (button == 1)
      action.m.flag = MouseFlag::left_down;
    else if (button == 2)
      action.m.flag = MouseFlag::right_down;
    else if (button == 3)
      action.m.flag = MouseFlag::middle_down;
    else
      return;
  } else if (kind == 2) {
    if (button == 1)
      action.m.flag = MouseFlag::left_up;
    else if (button == 2)
      action.m.flag = MouseFlag::right_up;
    else if (button == 3)
      action.m.flag = MouseFlag::middle_up;
    else
      return;
  } else {
    return;
  }
  if (resync_both_cursors && view) {
    view->relative_pointer.Reset();
    view->last_relative_resync_tick = now_tick;
  }
  // The click's reliable cumulative counters include movement since the last
  // hover event, even if that last unreliable packet never reaches the host.
  if (kind != 3 && send_relative && (delta.x != 0 || delta.y != 0)) {
    std::lock_guard lock(props->input_encoder_mutex_);
    props->input_encoder_.AddRelative(delta.x, delta.y);
  }
#if defined(__APPLE__) || defined(_WIN32)
  if (kind == 1 && button == 2 && view && view->shell_export && view->shell_export->deferred != Press::None)
    return;
#endif
  if (kind == 1) ui_->pressed_mouse_buttons.insert(button);
  if (kind == 2) ui_->pressed_mouse_buttons.erase(button);
  ui_->pointer_x = point->x;
  ui_->pointer_y = point->y;
  SendRemoteInput(action);
}

void GuiApplication::SendScrollInput(float delta_x, float delta_y, float x,
                                     float y) {
  auto props = FindRemoteSession(controlled_remote_id_);
  if (!props || !props->peer_ || !props->control_mouse_) {
    return;
  }
  const auto point = MapRemotePointer(*props, x, y);
  if (!point) {
    return;
  }
  RemoteAction action{};
  action.type = ControlType::mouse;
  action.m.x = point->x;
  action.m.y = point->y;
  // Hosts process each wheel action on its declared axis.
  ui_->pointer_x = point->x;
  ui_->pointer_y = point->y;
  ScrollAccumulator::ForEachAxis(delta_x, delta_y, [&](bool vertical, float delta) {
    action.m.flag = vertical ? MouseFlag::wheel_vertical : MouseFlag::wheel_horizontal;
    SendRemoteInput(action, delta);
  });
}

void GuiApplication::SwitchStreamDisplay(StreamView& view, int index) {
  const auto& props = view.session;
  if (!props->peer_ || index < 0) return;
  {
    std::lock_guard lock(props->remote_version_mutex_);
    if (index >= static_cast<int>(props->display_info_list_.size())) return;
  }
  props->selected_display_ = index;
  if (!props->device_preference_key_.empty()) {
    config_center_->SetSelectedDisplay(props->device_preference_key_, index);
  }
#ifdef __APPLE__
  // The capture scale and the host display bounds both change with the
  // peer's display; game mode re-enters deliberately, never implicitly.
  if (game_mode_active_ && game_mode_target_ == props->remote_id_)
    ExitGameMode();
#endif
  view.ResetPointerMotion();
  {
    std::lock_guard lock(props->remote_cursor_state_mutex_);
    props->cursor_presentation_ = {};
  }
  RemoteAction action{};
  action.type = ControlType::display_id;
  action.d = index;
  const std::string message = action.to_json();
  MiniRtcSendReliableDataFrame(props->peer_, message.c_str(), message.size(),
                        props->control_data_label_.c_str());
}

void GuiApplication::ToggleStreamFullscreen(StreamView& view) {
  auto& stream = view.window;
  view.ObserveWindowState();
  const bool enter_fullscreen = !stream->get_fullscreen_enabled();
  stream->set_fullscreen_enabled(enter_fullscreen);
  auto& window = stream->window();
  window.request_redraw();
  window.set_fullscreen(enter_fullscreen);
  view.last_observed_fullscreen = enter_fullscreen;
  if (!view.session->wall_managed_ &&
      !view.session->device_preference_key_.empty()) {
    config_center_->SetStreamFullscreenEnabled(
        view.session->device_preference_key_, enter_fullscreen);
  }
#if defined(__APPLE__)
  NotifyVideoFrameReady(*view.session);
#endif
}

void GuiApplication::FireStreamHotkey(StreamHotkey hotkey) {
  StreamView* view = FindStreamView(controlled_remote_id_);
  if (!view) return;
  const auto& props = view->session;
  switch (hotkey) {
    case StreamHotkey::kNextDisplay:
    case StreamHotkey::kPrevDisplay: {
      int display_count = 0;
      {
        std::lock_guard lock(props->remote_version_mutex_);
        display_count = static_cast<int>(props->display_info_list_.size());
      }
      const int next = StreamHotkeyMatcher::CycleDisplay(
          props->selected_display_, display_count,
          hotkey == StreamHotkey::kNextDisplay);
      if (next != props->selected_display_) SwitchStreamDisplay(*view, next);
      return;
    }
    case StreamHotkey::kToggleFullscreen:
      ToggleStreamFullscreen(*view);
      return;
    case StreamHotkey::kReleasePointer:
#if defined(_WIN32)
      ReleaseWindowsPointer(*view);
#endif
      return;
    case StreamHotkey::kNone:
      return;
  }
}

bool GuiApplication::ConsumeLocalKeyChord(const RemoteAction& action) {
  if (action.type != ControlType::keyboard) return false;
  const int vk = static_cast<int>(action.k.key_value);
  const bool is_down = action.k.flag == KeyFlag::key_down;

  // Inactive contexts feed nothing into the tracker: chords belong to a
  // focused, controlled stream session. Key edges are still tracked while
  // the window is open so a chord completed exactly at focus loss cannot
  // wedge the swallow state — ReleaseControl resets the matcher instead.
  const auto props = FindRemoteSession(controlled_remote_id_);
  const bool active = focus_on_stream_window_ && props && props->peer_ &&
      props->control_mouse_ && !props->closing_ &&
      props->connection_status_.load() ==
          MiniRtcConnectionStatus::MiniRtcConnectionConnected;
  if (!active) {
    stream_hotkey_matcher_.Reset();
    return false;
  }

  // Swallow-first ordering (see the matcher contract): the key-up ending
  // the swallow state is itself consumed locally.
  if (stream_hotkey_matcher_.SwallowsKey(vk)) {
    stream_hotkey_matcher_.Update(vk, is_down);
    return true;
  }
  bool can_release_pointer = false;
#if defined(_WIN32)
  if (is_down && vk == StreamHotkeyMatcher::kVkG && ui_->gallery_control_id.empty()) {
    auto* view = FindStreamView(controlled_remote_id_);
    can_release_pointer = view && !view->window->get_local_input_active() &&
                          view->CanReleasePointer();
  }
#endif
  const StreamHotkey hotkey = stream_hotkey_matcher_.Update(vk, is_down, can_release_pointer);
  if (hotkey == StreamHotkey::kNone) return false;
  FireStreamHotkey(hotkey);
  return true;
}

void GuiApplication::SendKeyInput(const std::string& text, bool pressed,
                                  bool control, bool alt, bool shift,
                                  bool meta) {
  (void)control;
  (void)alt;
  (void)meta;
  auto props = FindRemoteSession(controlled_remote_id_);
  if (!props || !props->peer_ || !props->control_mouse_ ||
      props->connection_status_.load() != MiniRtcConnectionStatus::MiniRtcConnectionConnected) {
    return;
  }


  // Native capture forwards the event independently. Slint keyboard events
  // are used only by platforms whose native capture backend is unavailable.
  if (keyboard_capturer_is_started_ && !keyboard_capturer_uses_window_events_) {
    return;
  }

  const int virtual_key = SlintKeyToWindowsVk(text);
  if (virtual_key >= 0) {
    keyboard_.SendWindowKey(virtual_key, pressed, shift);
  }
}

void GuiApplication::OpenFileDialog(const std::string& title,
                                   std::function<void(std::string)> completion) {
  if (!ui_ || exit_) return;
  if (ui_->file_dialog_open) {
    completion({});
    return;
  }
  ui_->file_dialog_open = true;
  std::weak_ptr<void> lifetime = ui_->file_dialog_lifetime;
  auto finished = [this, lifetime, completion = std::move(completion)](std::string path) {
    // Native callbacks can arrive after cancellation during application exit.
    if (lifetime.expired()) return;
    ui_->file_dialog_open = false;
    if (!exit_) completion(std::move(path));
  };
#if defined(__APPLE__)
  OpenNativeFileDialog(title, std::move(finished));
#else
  const char* path =
      tinyfd_openFileDialog(title.c_str(), "", 0, nullptr, nullptr, 0);
  finished(path ? path : "");
#endif
}

void GuiApplication::TransferPortablePreferences(bool importing, bool gallery_window) {
  if (!ui_ || exit_ || ui_->file_dialog_open) return;
  const std::string title(localization::Literal(importing ? "导入设置" : "导出设置",
                                                localization_language_index_));
  constexpr auto filename = "Farlink-settings.json";
  for (const auto& window : {ui_->main, ui_->wall})
    window->set_preferences_file_busy(true);
  ui_->Window(gallery_window)->set_preferences_file_status("");
  ui_->file_dialog_open = true;
  std::weak_ptr<void> lifetime = ui_->file_dialog_lifetime;
  auto finished = [this, lifetime, importing, gallery_window](std::string picked) {
    if (lifetime.expired()) return;
    ui_->file_dialog_open = false;
    for (const auto& window : {ui_->main, ui_->wall})
      window->set_preferences_file_busy(false);
    if (exit_ || picked.empty()) return;

    std::string error;
    auto path = PathFromUtf8(picked);
    if (!importing && !path.has_extension()) path += ".json";
    const bool saved = importing
        ? config_center_->ImportPortablePreferencesFile(path, error)
        : config_center_->ExportPortablePreferencesFile(path, error);
    if (!saved) LOG_WARN("Settings file operation failed: {}", error);
    if (saved && importing) RefreshPortablePreferences();
    const auto& window = ui_->Window(gallery_window);
    const char* message = importing
        ? (saved ? "设置已导入。" : "导入失败。请检查设置文件，或确认本机配置可写。")
        : (saved ? "设置已导出。" : "导出失败。请选择可写入的位置。");
    window->set_preferences_file_status(UiText(localization::Literal(message, localization_language_index_)));
    window->set_preferences_file_error(!saved);
  };
#if defined(__APPLE__)
  if (importing) OpenNativeFileDialog(title, std::move(finished));
  else SaveNativeFileDialog(title, filename, std::move(finished));
#else
  const char* filters[] = {"*.json"};
  if (importing) {
    const char* path = tinyfd_openFileDialog(title.c_str(), "", 1, filters, "JSON", 0);
    finished(path ? path : "");
  } else {
#if defined(__OHOS__)
    const char* folder = tinyfd_selectFolderDialog(title.c_str(), "");
    finished(folder ? std::string(folder) + "/" + filename : "");
#else
    const char* path = tinyfd_saveFileDialog(title.c_str(), filename, 1, filters, "JSON");
    finished(path ? path : "");
#endif
  }
#endif
}

void GuiApplication::ExportDiagnosticLogs() {
  if (!ui_ || exit_ || ui_->file_dialog_open || ui_->diagnostic_export.valid()) return;
  ui_->file_dialog_open = true;
  for (const auto& window : {ui_->main, ui_->wall}) {
    window->set_feedback_exporting(true);
    window->set_feedback_status("");
    window->set_feedback_saved_path("");
    window->set_feedback_succeeded(false);
  }
  for (auto& [_, view] : ui_->streams) {
    view.window->set_diagnostic_exporting(true);
    view.window->set_diagnostic_feedback(UiText(""));
  }
  const auto filename = feedback::DiagnosticFileName();
  const auto title = localization::Literal("导出诊断日志", localization_language_index_);
  std::weak_ptr<void> lifetime = ui_->file_dialog_lifetime;
  auto finished = [this, lifetime](std::string path) {
    if (lifetime.expired()) return;
    ui_->file_dialog_open = false;
    if (exit_) return;
    if (path.empty()) {
      for (const auto& window : {ui_->main, ui_->wall}) window->set_feedback_exporting(false);
      for (auto& [_, view] : ui_->streams) view.window->set_diagnostic_exporting(false);
      return;
    }
    try {
      auto destination = PathFromUtf8(path);
      auto extension = destination.extension().string();
      std::transform(extension.begin(), extension.end(), extension.begin(),
                     [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
      if (extension != ".zip") {
        destination += ".zip";
        path += ".zip";
        // The save dialog only confirms replacement of the original path.
        if (std::filesystem::exists(destination)) throw std::runtime_error("Destination exists");
      }
#ifdef __OHOS__
      // The folder picker cannot confirm replacement of an existing archive.
      if (std::filesystem::exists(destination)) throw std::runtime_error("Destination exists");
#endif
      ui_->diagnostic_saved_path = path;
      get_logger()->flush();
      // Snapshot the focused stream session (or the most recently focused
      // connected one) into plain data before the async worker starts: the
      // worker thread must not touch session state, so everything it needs
      // is captured here on the UI thread. TakeInterPresentGapStats is a
      // const copy-out, so exporting mid-session never disturbs the running
      // accumulator or the teardown summary.
      feedback::SessionSummaryFields session_summary{};
      bool have_session = false;
      {
        std::shared_lock lock(remote_sessions_mutex_);
        std::shared_ptr<RemoteSession> best;
        for (const auto& [id, props] : remote_sessions_) {
          if (!props || props->closing_) continue;
          if (props->connection_status_ != MiniRtcConnectionStatus::MiniRtcConnectionConnected)
            continue;
          if (id == controlled_remote_id_ && focus_on_stream_window_) { best = props; break; }
          if (!best || props->last_focused_stream_) best = props;
        }
        if (best) {
          have_session = true;
          session_summary.remote_id = best->remote_id_;
          const auto now = VideoLatencyFrame::Clock::now();
          session_summary.duration_s = std::chrono::duration<double>(
              now - best->session_observability_->connect_time).count();
          session_summary.codec = best->session_observability_->LoadCodec();
          session_summary.fps_tier = best->requested_video_frame_rate_;
          {
            std::lock_guard frame_lock(best->video_frame_mutex_);
            session_summary.width = best->video_width_;
            session_summary.height = best->video_height_;
          }
          session_summary.frames_presented = best->video_latency_->FramesPresentedTotal();
          const auto gaps = best->video_latency_->TakeInterPresentGapStats();
          const auto window = best->video_latency_->TakeInterPresentWindow();
          session_summary.intervals = gaps.intervals;
          session_summary.freeze_count = gaps.gap_count;
          session_summary.freeze_max_ms = gaps.gap_max_ms;
          session_summary.p95_max_ms = gaps.ApproxP95IntervalMs();
          double window_ms = 0;
          if (window.first && window.last && *window.last > *window.first)
            window_ms = std::chrono::duration<double, std::milli>(*window.last - *window.first).count();
          session_summary.freezes_per_min =
              window_ms > 0 ? gaps.gap_count * 60000.0 / window_ms : 0;
          const auto net = best->net_traffic_stats_.Load();
          session_summary.rtt_ms = net.rtt_ms;
          session_summary.video_in_loss = net.video_inbound_stats.loss_rate;
          // D8 per-stage attribution: copy the trailing-second decode/render
          // windows and classify the dominant bottleneck with the same
          // smoothed RTT and live jitter target the HUD uses, so the exported
          // bundle matches what the user saw on screen.
          const auto stage = best->video_latency_->TakeStageSnapshot();
          session_summary.decode_ms_avg = stage.decode.mean_ms;
          session_summary.decode_ms_p95 = stage.decode.p95_ms;
          session_summary.render_ms_avg = stage.render.mean_ms;
          session_summary.render_ms_p95 = stage.render.p95_ms;
          const auto smoothed_rtt = best->net_traffic_stats_.SmoothedRttMs();
          const auto media_timing = best->net_traffic_stats_.LoadMediaTiming();
          session_summary.dominant_bottleneck = LatencyBottleneckName(
              ClassifyLatencyBottleneck(smoothed_rtt.value_or(-1),
                                        media_timing.first,
                                        stage.decode.mean_ms,
                                        stage.render.mean_ms));
        }
      }
      ui_->diagnostic_export = std::async(std::launch::async,
          [logs = path_manager_->GetLogPath(), destination,
           summary = session_summary, have_session] {
            return feedback::ExportDiagnostics(logs, logs, destination, CROSSDESK_VERSION,
                std::time(nullptr), have_session ? &summary : nullptr);
          });
    } catch (...) {
      for (const auto& window : {ui_->main, ui_->wall}) {
        window->set_feedback_exporting(false);
        window->set_feedback_status(UiText(localization::Literal(
            "无法保存诊断包，请选择其他位置重试。", localization_language_index_)));
      }
      for (auto& [_, view] : ui_->streams) {
        view.window->set_diagnostic_exporting(false);
        view.window->set_diagnostic_feedback(UiText(localization::Literal(
            "无法保存诊断包，请选择其他位置重试。", localization_language_index_)));
      }
    }
  };
#if defined(__APPLE__)
  SaveNativeFileDialog(title, filename, std::move(finished));
#elif defined(__OHOS__)
  const char* folder = tinyfd_selectFolderDialog(title.c_str(), "");
  finished(folder ? std::string(folder) + "/" + filename : "");
#else
  const char* filters[] = {"*.zip"};
  const char* path = tinyfd_saveFileDialog(title.c_str(), filename.c_str(), 1,
                                         filters, "ZIP archive");
  finished(path ? path : "");
#endif
}

void GuiApplication::PollDiagnosticExport() {
  if (!ui_->diagnostic_export.valid() ||
      ui_->diagnostic_export.wait_for(0ms) != std::future_status::ready) return;
  feedback::ExportResult result{feedback::ExportError::write_failed};
  try { result = ui_->diagnostic_export.get(); } catch (...) {}
  const char* message = "无法保存诊断包，请选择其他位置重试。";
  switch (result.error) {
    case feedback::ExportError::none:
      message = "诊断日志已导出，请将 ZIP 附到 GitHub Issue。"; break;
    case feedback::ExportError::no_logs:
      message = "没有找到可导出的日志。"; break;
    case feedback::ExportError::read_failed:
      message = "无法读取日志，请稍后重试。"; break;
    case feedback::ExportError::too_large:
      message = "日志文件过大，无法导出。"; break;
    case feedback::ExportError::write_failed: break;
  }
  const bool succeeded = result.error == feedback::ExportError::none;
  for (const auto& window : {ui_->main, ui_->wall}) {
    window->set_feedback_exporting(false);
    window->set_feedback_succeeded(succeeded);
    window->set_feedback_status(UiText(localization::Literal(message, localization_language_index_)));
    window->set_feedback_saved_path(UiText(succeeded ? ui_->diagnostic_saved_path : ""));
  }
  for (auto& [_, view] : ui_->streams) {
    view.window->set_diagnostic_exporting(false);
    view.window->set_diagnostic_feedback(UiText(localization::Literal(
        message, localization_language_index_)));
  }
}

bool GuiApplication::OpenUrl(const std::string& url) {
  return SDL_OpenURL(url.c_str());
}

void GuiApplication::SyncAudioPlayback() {
  const bool wall_visible = ui_ && ui_->wall->window().is_visible() &&
      !ui_->wall->window().is_minimized();

  std::lock_guard delivery_lock(audio_delivery_mutex_);
  std::shared_lock lock(remote_sessions_mutex_);
  for (const auto& [id, props] : remote_sessions_) {
    const bool allowed = !props->closing_ &&
        props->connection_status_ == MiniRtcConnectionStatus::MiniRtcConnectionConnected &&
        props->audio_capture_button_pressed_ &&
        ((wall_visible && props->wall_managed_) ||
         (focus_on_stream_window_ && id == controlled_remote_id_ && props->stream_window_open_));
    if (props->audio_allowed_.exchange(allowed) != allowed)
      props->preview_needs_sync_ = true;
    if (!allowed) devices_.ClearAudio(id);
  }
}

#ifdef __APPLE__
void GuiApplication::EnterGameMode(StreamView& view) {
  const auto& props = view.session;
  if (!props || !props->peer_ || !props->control_mouse_ ||
      props->connection_status_.load() != MiniRtcConnectionStatus::MiniRtcConnectionConnected ||
      controlled_remote_id_ != props->remote_id_ || game_mode_active_) {
    return;
  }
  if (!props->supports_relative_mouse_.load(std::memory_order_acquire)) {
    // Stock hosts inject unknown flags as absolute moves; the capability
    // gate is the only thing keeping relative input off them.
    return;
  }
  GameModeScale scale;
  if (!ResolveGameModeScale(props, scale)) return;
  const double scale_x = scale.scale_x;
  const double scale_y = scale.scale_y;
  const double width = view.window->get_video_area_width();
  const double height = view.window->get_video_area_height();
  // Freeze at the centre of the video surface, not wherever the toolbar
  // toggle was: scroll events and the final release must keep landing on
  // the streamed content. The capturer warps back to the original position
  // on exit.
  const float scale_factor = view.window->window().scale_factor();
  double center_x = 0, center_y = 0;
  const float center_local_x = static_cast<float>(width) / 2 * scale_factor;
  const float center_local_y =
      (view.window->get_video_area_top() + static_cast<float>(height) / 2) *
      scale_factor;
  if (!MacStreamViewPointToScreen(view.window->window().appkit_view(),
                                  center_local_x, center_local_y, &center_x,
                                  &center_y)) {
    return;
  }
  if (devices_.StartMouseCapturer(scale_x, scale_y, center_x,
                                  center_y) != 0)
    return;
  game_mode_scale_x_ = scale_x;
  game_mode_scale_y_ = scale_y;
  // Quartz warps do not post AppKit events; this posts the move so the
  // Slint hit-testing state agrees with the hardware position underneath
  // the freeze.
  PlaceMacStreamControlPointer(view.window->window().appkit_view(),
                               center_local_x, center_local_y);
  {
    std::lock_guard lock(game_mode_mutex_);
    game_mode_pressed_buttons_.TakePressed();
    game_mode_scroll_ = ScrollAccumulator{};
    game_mode_wheel_percent_ =
        config_center_->GetWheelSensitivityPercent(props->device_preference_key_);
    game_mode_active_ = true;
    game_mode_target_ = props->remote_id_;
  }
  view.window->set_game_mouse_active(true);
}

// Single source of the game-mode scale math: the rendered video rect in
// points normalises captured device-point deltas into the resolution-
// independent wire unit, with the sensitivity setting folded in. Used both
// at entry and by the per-tick refresh in SyncGameMode — a letterbox change
// (window resize, fullscreen transition, remote resolution or aspect
// change) or a sensitivity change must not keep the old normalisation,
// which would skew the axes unequally. Returns false when the geometry is
// momentarily unusable; callers keep the previous scale in that case.
bool GuiApplication::ResolveGameModeScale(
    const std::shared_ptr<RemoteSession>& props, GameModeScale& out) {
  auto* view = FindStreamView(props->remote_id_);
  if (!view) return false;
  const double width = view->window->get_video_area_width();
  const double height = view->window->get_video_area_height();
  int video_width = 0, video_height = 0;
  {
    std::lock_guard lock(props->video_frame_mutex_);
    video_width = props->video_width_;
    video_height = props->video_height_;
  }
  return ComputeGameModeScale(width, height, video_width, video_height,
                              config_center_->GetMouseSensitivityPercent(),
                              out);
}


void GuiApplication::ExitGameMode() {
  // Ordering invariant: active flips first under the mutex, then the sender
  // thread is joined, and only then are the pressed buttons read and
  // released. The join is what makes the release ordering correct: a sender
  // preempted between its tracker update and its send would otherwise
  // complete that send AFTER the release, and the host would see up-then-
  // down — a stuck button. After the join no send is in flight and the
  // tracker is final, so every release ordered here lands after the last
  // possible down on the wire.
  //
  // The join cannot deadlock: the sender thread only ever takes
  // game_mode_mutex_ (briefly, released before its send) and the shared
  // session lock, and no ExitGameMode caller holds either — ReleaseControl,
  // the display-switch and control-toggle callbacks, SyncGameMode and
  // Cleanup all reach here lock-free; CloseRemoteSession takes the unique
  // session lock only afterwards in DisconnectSession.
  std::string target;
  {
    std::lock_guard lock(game_mode_mutex_);
    if (!game_mode_active_) return;
    game_mode_active_ = false;
    target = game_mode_target_;
    game_mode_target_.clear();
  }
  devices_.StopMouseCapturer();
  std::set<int> pressed;
  {
    std::lock_guard lock(game_mode_mutex_);
    pressed = game_mode_pressed_buttons_.TakePressed();
  }
  // Release buttons the capture tap reported as still pressed. This must
  // happen on every exit path — chord, focus loss, disconnect, capability
  // loss, quit — or the host is left with a stuck button. The send goes
  // directly to the captured target rather than through SendRemoteInput,
  // which derives its destination from controlled_remote_id_: on some exit
  // paths (display switch, SyncGameMode precondition failure) control has
  // conceptually already moved on, and the release must still reach the
  // session the buttons were pressed on. SendGameModeActionDirect checks
  // connectivity itself, so a session already closing simply drops the
  // release — exactly the documented "if the session is still connected".
  for (int button : pressed) {
    RemoteAction action{};
    action.type = ControlType::mouse;
    action.m.x = ui_->pointer_x;
    action.m.y = ui_->pointer_y;
    action.m.dx = 0;
    action.m.dy = 0;
    action.m.flag = button == 1   ? MouseFlag::left_up
                    : button == 2 ? MouseFlag::right_up
                                  : MouseFlag::middle_up;
    SendGameModeActionDirect(target, action, 0);
  }
  if (auto* view = FindStreamView(target)) {
    view->window->set_game_mouse_active(false);
  }
}
// Thread-safe game-mode send: invoked on the device manager's sender
// thread. Validates the target under game_mode_mutex_, then sends through
// the same MiniRtc entry points SendRemoteInput uses, holding the session
// map shared lock the whole time — the documented safe pattern, since the
// close path detaches peer_ under the unique lock. MiniRtcSendDataFrame /
// MiniRtcSendReliableDataFrame are safe for cross-thread use: every layer
// synchronizes internally (peer_connection_map shared_lock in
// peer_connection.cpp, data_streams_mutex_ shared_lock in
// datachannel_transport.cpp, libdatachannel's own thread-safe queueing).
void GuiApplication::SendGameModeActionDirect(const std::string& target,
                                              RemoteAction& action,
                                              float wheel_delta) {
  const bool move = action.m.flag == MouseFlag::move_relative;
  const bool wheel = action.m.flag == MouseFlag::wheel_vertical ||
                     action.m.flag == MouseFlag::wheel_horizontal;
  std::shared_lock lock(remote_sessions_mutex_);
  const auto it = remote_sessions_.find(target);
  if (it == remote_sessions_.end()) return;
  const auto& props = it->second;
  if (!props || !props->peer_ || props->closing_.load() ||
      props->connection_status_.load() != MiniRtcConnectionStatus::MiniRtcConnectionConnected) {
    return;
  }
  const bool binary =
      props->supports_binary_input_.load(std::memory_order_acquire);

  float effective_wheel_delta = wheel_delta;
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
    effective_wheel_delta = TransformTrackpadScrollDelta(
        action.m.flag == MouseFlag::wheel_vertical, wheel_delta, kLocalPlatform,
        props->remote_platform_atomic_.load(std::memory_order_relaxed),
        props->invert_scroll_enabled_.load(std::memory_order_relaxed));
  }

  std::string message;
  if (!binary) {
    if (!move) action.m.position = MousePosition::current;
    if (wheel) {
      // Consume before encoding: game_mode_mutex_ never nests inside
      // remote_sessions_mutex_, and the accumulator here is dedicated to
      // game mode — the Slint scroll path cannot fire while the cursor is
      // frozen, so the UI accumulator in props->scroll_ is never involved.
      // Binary-capable peers skip this entirely: their continuous pixel
      // stream never quantizes to notches.
      int steps = 0;
      {
        std::lock_guard game_lock(game_mode_mutex_);
        steps = game_mode_scroll_.Consume(
            action.m.flag == MouseFlag::wheel_vertical, effective_wheel_delta,
            game_mode_wheel_percent_);
      }
      if (steps == 0) return;
      action.m.s = steps;
    }
    message = action.to_json();
  }

  if (binary) {
    // Binary game-mode path. Relative motion accumulates into the session
    // encoder's loss-immune cumulative counters; clicks embed those same
    // counters, so the receiver's batch boundary flush guarantees a click
    // never lands before the flick that preceded it — even when the
    // unreliable motion packet just before the click was dropped.
    std::array<char, input_wire::kMaxPacketBytes> frame{};
    std::size_t frame_size = 0;
    const uint64_t now_us = input_wire::Encoder::NowMicroseconds();
    {
      std::lock_guard enc_lock(props->input_encoder_mutex_);
      auto& encoder = props->input_encoder_;
      if (move) {
        encoder.AddRelative(action.m.dx, action.m.dy);
        frame_size = encoder.EncodeRelative(frame.data(), now_us);
      } else if (wheel) {
        // Same continuous-pixel conversion as the Slint scroll path: game
        // mode never quantizes to notches on a binary-capable peer.
        const double scaled = static_cast<double>(effective_wheel_delta) *
                              game_mode_wheel_percent_ / 100.0;
        if (scaled == 0) return;
        const bool vertical = action.m.flag == MouseFlag::wheel_vertical;
        const int legacy_steps = std::max(-32767, std::min(32767,
            static_cast<int>(scaled / ScrollAccumulator::kPixelsPerNotch)));
        frame_size = encoder.EncodeScrollPixel(
            frame.data(), vertical ? 0.0f : static_cast<float>(scaled),
            vertical ? static_cast<float>(scaled) : 0.0f,
            static_cast<int16_t>(vertical ? 0 : legacy_steps),
            static_cast<int16_t>(vertical ? legacy_steps : 0), now_us);
      } else {
        // Click batch boundary: the reliable button frame carries the
        // cumulative counters at click time, making it self-synchronizing
        // against any lost unreliable motion.
        frame_size = encoder.EncodeMouseButtonCumulative(
            frame.data(), action.m.flag, 0, now_us);
      }
    }
    if (frame_size == 0) return;
    const int result =
        move ? MiniRtcSendDataFrame(props->peer_, frame.data(), frame_size,
                                    props->data_label_.c_str())
             : MiniRtcSendReliableDataFrame(props->peer_, frame.data(),
                                            frame_size,
                                            props->mouse_label_.c_str());
    if (result != 0) LOG_WARN("Game mode input send failed, ret={}", result);
    return;
  }

  const int result =
      move ? MiniRtcSendDataFrame(props->peer_, message.data(), message.size(),
                                  props->data_label_.c_str())
           : MiniRtcSendReliableDataFrame(props->peer_, message.data(),
                                          message.size(),
                                          props->mouse_label_.c_str());
  if (result != 0) LOG_WARN("Game mode input send failed, ret={}", result);
}


void GuiApplication::SendRelativeMouseInput(double dx, double dy) {
  std::string target;
  {
    std::lock_guard lock(game_mode_mutex_);
    if (!game_mode_active_ || game_mode_target_.empty()) return;
    target = game_mode_target_;
  }
  RemoteAction action{};
  action.type = ControlType::mouse;
  action.m.x = 0;
  action.m.y = 0;
  action.m.s = 0;
  action.m.flag = MouseFlag::move_relative;
  action.m.dx = static_cast<float>(dx);
  action.m.dy = static_cast<float>(dy);
  SendGameModeActionDirect(target, action, 0);
}

void GuiApplication::SendGameModeButtonInput(int button, bool down) {
  std::string target;
  {
    std::lock_guard lock(game_mode_mutex_);
    if (!game_mode_active_ || game_mode_target_.empty()) return;
    if (button < 1 || button > 3) return;
    target = game_mode_target_;
    game_mode_pressed_buttons_.Update(button, down);
  }
  RemoteAction action{};
  action.type = ControlType::mouse;
  action.m.x = 0;
  action.m.y = 0;
  action.m.dx = 0;
  action.m.dy = 0;
  if (down) {
    action.m.flag = button == 1   ? MouseFlag::left_down
                    : button == 2 ? MouseFlag::right_down
                                  : MouseFlag::middle_down;
  } else {
    action.m.flag = button == 1   ? MouseFlag::left_up
                    : button == 2 ? MouseFlag::right_up
                                  : MouseFlag::middle_up;
  }
  SendGameModeActionDirect(target, action, 0);
}

void GuiApplication::SendGameModeWheelInput(double line_dx, double line_dy,
                                            double point_dx, double point_dy) {
  std::string target;
  {
    std::lock_guard lock(game_mode_mutex_);
    if (!game_mode_active_ || game_mode_target_.empty()) return;
    target = game_mode_target_;
  }
  // The capture tap separates continuous points from discrete wheel lines.
  // Its queue may combine both before this batch reaches the sender.
  const float delta_x = static_cast<float>(point_dx + line_dx * ScrollAccumulator::kPixelsPerNotch);
  const float delta_y = static_cast<float>(point_dy + line_dy * ScrollAccumulator::kPixelsPerNotch);
  RemoteAction action{};
  action.type = ControlType::mouse;
  action.m.x = 0;
  action.m.y = 0;
  ScrollAccumulator::ForEachAxis(delta_x, delta_y, [&](bool vertical, float delta) {
    action.m.flag = vertical ? MouseFlag::wheel_vertical : MouseFlag::wheel_horizontal;
    SendGameModeActionDirect(target, action, delta);
  });
}

void GuiApplication::RequestGameModeExit() { ExitGameMode(); }

void GuiApplication::SyncGameMode() {
  if (!game_mode_active_) return;
  // The escape paths that cannot run the capturer's callbacks — focus loss,
  // window close, disconnect, peer display switch, privacy input block —
  // converge here through the single pure precondition check, so no scatter
  // of conditionals can drift out of sync.
  auto props = FindRemoteSession(game_mode_target_);
  GameModeCapturePreconditions pre;
  pre.requested = true;  // game_mode_active_ implies an active request.
  pre.stream_focused = focus_on_stream_window_ &&
                       controlled_remote_id_ == game_mode_target_;
  pre.connected = props && !props->closing_.load() &&
                  props->connection_status_.load() ==
                      MiniRtcConnectionStatus::MiniRtcConnectionConnected;
  pre.input_allowed = !privacy_.Snapshot().input_blocked;
  pre.peer_capable = props && props->supports_relative_mouse_.load(
                                  std::memory_order_acquire);
  pre.control_mouse = props && props->control_mouse_;
  pre.capturer_active = devices_.MouseCapturerActive();
  if (!GameModeCaptureShouldBeActive(pre)) {
    ExitGameMode();
    return;
  }
  // Refresh the capture scale against the live geometry: a letterbox change
  // (window resize, fullscreen transition, remote resolution or aspect
  // change) or a sensitivity change must not keep the entry-time
  // normalisation, which would skew the axes unequally. When the geometry
  // is momentarily unusable the previous scale stays — capture continues
  // with slightly stale scaling rather than ending.
  GameModeScale scale;
  if (props && ResolveGameModeScale(props, scale)) {
    if (scale.scale_x != game_mode_scale_x_ ||
        scale.scale_y != game_mode_scale_y_) {
      game_mode_scale_x_ = scale.scale_x;
      game_mode_scale_y_ = scale.scale_y;
      devices_.SetMouseCapturerScale(scale.scale_x, scale.scale_y);
    }
  }
  if (auto* view = FindStreamView(game_mode_target_)) {
    view->window->set_game_mouse_active(true);
    view->window->set_game_mouse_available(true);
  }
}
#endif

#if defined(_WIN32)
void GuiApplication::ReleaseWindowsPointer(StreamView& view) {
  if (!view.CanReleasePointer()) return;
  view.window->set_pointer_released(true);
  // Opening the control center already suspended and flushed this stream's
  // input. The keyboard chord can arrive with remote buttons still down.
  if (ui_->gallery_control_id.empty() && controlled_remote_id_ == view.session->remote_id_) {
    const bool was_dragging = !ui_->pressed_mouse_buttons.empty();
    ReleasePressedPointerInput(true);
    if (was_dragging) {
      auto& native = view.window->window();
      if (GetCapture() == native.win32_hwnd()) ReleaseCapture();
      native.dispatch_pointer_exit_event();
    }
  } else {
    view.ResetPointerMotion();
  }
}
#endif

void GuiApplication::ReleasePressedInput(bool preserve_local_ui) {
  keyboard_.ForceReleasePressedKeys();
  ReleasePressedPointerInput(preserve_local_ui);
}

void GuiApplication::ReleasePressedPointerInput(bool preserve_local_ui) {
  {
    std::shared_lock lock(remote_sessions_mutex_);
    for (const auto& [_, session] : remote_sessions_) session->scroll_ = {};
  }
  ResetPointerMotion();
  auto* stream = ui_->gallery_control_id.empty() ? FindStreamView(controlled_remote_id_) : nullptr;
  for (int button : ui_->pressed_mouse_buttons) {
    RemoteAction action{};
    action.type = ControlType::mouse;
    action.m.x = ui_->pointer_x;
    action.m.y = ui_->pointer_y;
    action.m.position = stream && stream->relative_input ? MousePosition::current : MousePosition::absolute;
    action.m.flag = button == 1   ? MouseFlag::left_up
                    : button == 2 ? MouseFlag::right_up
                                  : MouseFlag::middle_up;
    SendRemoteInput(action);
  }
  ui_->pressed_mouse_buttons.clear();
  if (stream) {
#if defined(__APPLE__) || defined(_WIN32)
    if (stream->shell_export) {
      if (!preserve_local_ui) {
        if (stream->shell_export->id) {
          transfers_.FinishShellDrag(stream->session->remote_id_,
                                     stream->shell_export->id, {}, false);
        }
        if (stream->shell_drop) stream->shell_drop->CancelExport();
        stream->shell_export.reset();
      } else {
        stream->shell_export->deferred = StreamView::ExportGesture::SecondaryPress::None;
      }
    }
#endif
    if (preserve_local_ui) stream->window->invoke_reset_pressed_input();
    else stream->window->invoke_reset_input_state();
  }
}

void GuiApplication::ReleaseControl(bool preserve_local_ui) {
  if (ui_->releasing_input) return;
  ui_->releasing_input = true;
  struct ReleaseGuard {
    bool& flag;
    ~ReleaseGuard() { flag = false; }
  } release_guard{ui_->releasing_input};
  focus_on_stream_window_ = false;
  // Edges stop flowing while unfocused, so the chord tracker would otherwise
  // keep a stale picture of physically released modifiers across the focus
  // loss and wedge the next chord after refocus.
  stream_hotkey_matcher_.Reset();
  const auto gallery_target = ui_->gallery_control_id;
#ifdef __APPLE__
  // Capture must end before the ordinary release pass runs: the capturer
  // owns button state while active, and focus loss is an automatic exit.
  ExitGameMode();
  if (auto* stream_view = FindStreamView(controlled_remote_id_)) {
    stream_view->mac_trackpad_bridge.SuppressMomentumScroll();
    stream_view->mac_trackpad_bridge.CancelActivePinch();
    stream_view->mac_cursor_sync.RestoreDefault();
  }
#endif
  devices_.StopKeyboardCapturer();
  ReleasePressedInput(preserve_local_ui);
  gallery_group_control_id_.clear();
  ui_->wall->set_gallery_group_controlling(false);
  ui_->wall->set_gallery_remote_cursor_shape(
      static_cast<int>(RemoteCursorShape::default_cursor));
  if (!ui_->gallery_control_id.empty()) {
    ui_->gallery_control_id.clear();
    ui_->wall->set_gallery_controlling(false);
  }
  SyncAudioPlayback();
  if (auto props = FindRemoteSession(controlled_remote_id_)) {
    ++props->input_generation_;
    props->clipboard_allowed_ = false;
    if (props->remote_id_ == gallery_target) {
      props->control_mouse_ = ui_->gallery_previous_mouse_control;
      props->enable_mouse_control_ = props->control_mouse_;
    }
  }
  controlled_remote_id_.clear();
  start_keyboard_capturer_ = false;
}

void GuiApplication::ShowGalleryWindow() {
  if (!ui_) return;
  auto& window = ui_->wall->window();
  if (!window.is_visible()) {
    ReleaseControl();
    std::vector<std::shared_ptr<RemoteSession>> sessions;
    {
      std::shared_lock lock(remote_sessions_mutex_);
      for (const auto& [_, props] : remote_sessions_)
        if (props && !props->closing_) sessions.push_back(props);
    }
    for (const auto& props : sessions) MuteRemoteAudio(props);
    if (!ui_->gallery_shown) {
      ui_->gallery_window.BeginRestore();
      RestoreWindowGeometry(true, true);
      ui_->gallery_shown = true;
    }
    need_to_send_recent_connections_ = true;
    ui_->wall->show();
  }
  window.set_minimized(false);
#if defined(__APPLE__)
  ConfigureMainWindowChrome(window.appkit_view(), true);
  MacActivateWindow(window.appkit_view());
  ui_->gallery_native_titlebar_attempts = 30;
#elif defined(_WIN32)
  ConfigureWindowsWindowIcons(window.win32_hwnd());
  SetForegroundWindow(window.win32_hwnd());
#elif defined(__linux__) && !defined(__OHOS__)
  if (!ui_->x11_focus_display) ui_->x11_focus_display = XOpenDisplay(nullptr);
  X11ActivateWindow(ui_->x11_focus_display, std::string(ui_->wall->get_window_title()));
#endif
  ui_->gallery_synced = {};
  SyncGallery();
}

void GuiApplication::CloseGalleryWindow() {
  if (!ui_) return;
  ReleaseControl();
  // Snapshot all receivers, not just the current wall page/group. Include
  // requests without a live session so no queued work can reconnect on close.
  std::set<std::string> disconnect_ids;
  {
    std::shared_lock lock(remote_sessions_mutex_);
    for (const auto& [id, _] : remote_sessions_) disconnect_ids.insert(id);
  }
  for (const auto& [id, _] : pending_reconnects_) disconnect_ids.insert(id);
  for (const auto& operation : ui_->batch_operations)
    disconnect_ids.insert(operation.id);
  {
    std::lock_guard lock(pending_presence_probe_mutex_);
    if (!pending_presence_remote_id_.empty())
      disconnect_ids.insert(pending_presence_remote_id_);
  }
  // Reuse explicit disconnect: cancel retries, release input/media resources,
  // and queue peer teardown without waiting for the transport on the UI thread.
  for (const auto& id : disconnect_ids) DisconnectSession(id);
  need_to_rejoin_ = false;
  ui_->wall->invoke_reset_gallery_transient();
  ui_->wall->set_alias_open(false);
  ui_->wall->set_delete_open(false);
  ui_->wall->set_device_group_open(false);
  ui_->wall->set_self_host_settings_open(false);
  ui_->wall->set_settings_open(false);
  ui_->wall->set_about_open(false);
  ResetSettingsUi(true);
  ui_->gallery_requested_auth.clear();
  ui_->gallery_auth_id.clear();
  show_connection_status_window_ = false;
  SyncConnectionDialog();
  SyncWindowGeometry(true);
  ui_->gallery_transition.Cancel();
  ui_->wall->set_gallery_transitioning(false);
  ui_->window_saved = {};
  SaveGalleryWindowState();
#if defined(__APPLE__)
  // Restore application presentation options while the wall is hidden. Its
  // remembered fullscreen preference is applied again on the next open.
  if (IsGalleryWindowFullscreen()) {
    SetGalleryWindowFullscreen(false);
    ui_->gallery_window.BeginRestore();
  }
#endif
  ui_->wall->hide();
  ui_->gallery_synced = {};
  SyncGallery();
  SyncStreamWindows();
}

void GuiApplication::ToggleGalleryFullscreen() {
  if (!ui_ || !ui_->wall->window().is_visible() ||
      ui_->gallery_transition.Active()) return;
#if defined(__APPLE__)
  const bool fullscreen = IsGalleryWindowFullscreen();
#else
  const bool fullscreen = ui_->wall->window().is_fullscreen();
#endif
  const bool target = !(ui_->gallery_window.Restoring()
                            ? ui_->gallery_window.wall_fullscreen : fullscreen);
  ui_->gallery_transition.Begin(target, std::chrono::steady_clock::now());
  // Fullscreen only changes presentation. End held gestures before blocking
  // input, but retain the controlled session and its keyboard focus.
  if (!ui_->gallery_control_id.empty()) ReleasePressedInput();
  ui_->wall->set_gallery_transitioning(true);
  ui_->gallery_synced = {};
}

void GuiApplication::SaveGalleryWindowState() {
  if (ui_->wall->get_gallery_resizing() || ui_->connection_window.Restoring() ||
      (ui_->wall->window().is_visible() && ui_->gallery_window.Restoring()) ||
      ui_->gallery_transition.Active()) return;
  const auto now = std::chrono::steady_clock::now();
  if (now - ui_->window_saved > 1s || exit_) {
#if !defined(_WIN32)
    const float scale = ui_->loaded_window_scale[1] > 0
        ? ui_->loaded_window_scale[1]
        : std::max(ui_->wall->window().scale_factor(), 1.0f);
    const float connection_scale = std::max(ui_->main->window().scale_factor(), 1.0f);
#endif
    nlohmann::json state{{"version", 2},
                         {"tile_width", ui_->wall->get_gallery_tile_width()},
                         {"focus_rail_height", ui_->wall->get_gallery_focus_rail_height()},
                         {"fullscreen", ui_->gallery_window.wall_fullscreen},
                         {"maximized", ui_->gallery_window.wall_maximized}};
#if defined(_WIN32)
    state["version"] = 3;  // Client size is logical, desktop position is physical.
#endif
    if (ui_->gallery_window.wall_size) {
      state["width"] = int(std::lround(ui_->gallery_window.wall_size->width));
      state["height"] = int(std::lround(ui_->gallery_window.wall_size->height));
    }
#if defined(_WIN32)
    if (const auto& position = ui_->gallery_window.wall_position) {
      state["wall_x"] = position->x;
      state["wall_y"] = position->y;
    }
    if (const auto& position = ui_->connection_window.connection_position) {
      state["connection_x"] = position->x;
      state["connection_y"] = position->y;
    }
#else
    if (ui_->gallery_window.wall_position) {
      state["wall_x"] = ui_->gallery_window.wall_position->x / scale;
      state["wall_y"] = ui_->gallery_window.wall_position->y / scale;
    }
    if (ui_->connection_window.connection_position) {
      state["connection_x"] =
          ui_->connection_window.connection_position->x / connection_scale;
      state["connection_y"] =
          ui_->connection_window.connection_position->y / connection_scale;
    }
#endif
    const auto text = state.dump();
    if (text != ui_->saved_window_signature &&
        config_center_->SetWindowLayout(text) == 0)
      ui_->saved_window_signature = text;
    ui_->window_saved = now;
  }
}

bool GuiApplication::AddGalleryDevice(const std::string& input,
                                      const std::string& password,
                                      const std::string& group,
                                      bool remember_password) {
  const auto error = [this](const char* zh) {
    ui_->wall->set_gallery_notice(UiText(
        localization::Literal(zh, localization_language_index_).c_str()));
    return false;
  };
  const auto id = gallery::Workspace::NormalizeId(input);
  if (!gallery::Workspace::ValidId(id))
    return error("请输入有效的 9 位设备 ID");
  if (!access_password::ValidEntry(password))
    return error("请输入 1–64 位可打印 ASCII 字符作为访问密码");
  if (!signal_connected_)
    return error("尚未连接服务器，请稍后重试");
  using State = SlintUi::BatchOperation::State;
  for (const auto& operation : ui_->batch_operations)
    if (operation.id == id && operation.action == "connect" &&
        (operation.state == State::Queued || operation.state == State::Running))
      return error("该设备正在连接，请稍候");

  auto updated = ui_->gallery;
  updated.Add(id, Trim(group));
  if (!updated.Save(*config_center_))
    return error("保存失败，请重试");
  ui_->gallery = std::move(updated);
  ui_->gallery_hidden_active_ids.erase(id);
  if (auto props = FindRemoteSession(id)) {
    props->wall_managed_ = true;
    MuteRemoteAudio(props);
  }
  for (auto& operation : ui_->batch_operations)
    if (operation.id == id && operation.action == "connect" &&
        operation.state == State::AwaitingPassword)
      operation.state = State::Finished;
  SlintUi::BatchOperation operation;
  operation.id = id;
  operation.action = "connect";
  operation.password = password;
  operation.remember_password = remember_password;
  ui_->batch_operations.push_back(std::move(operation));
  ui_->gallery_requested_auth = id;
  ui_->gallery_focus.clear();
  ui_->wall->set_gallery_group_index(0);
  const auto ids = ui_->gallery.Ids();
  ui_->gallery.page = (std::find(ids.begin(), ids.end(), id) - ids.begin()) /
                      ui_->gallery.capacity;
  ui_->gallery_synced = {};
  ui_->wall->set_gallery_notice("");
  return true;
}

bool GuiApplication::ImportGalleryRecent(const std::string& input_group) {
  std::vector<std::string> ids;
  for (size_t i = 0; i < ui_->gallery_recent_model->row_count(); ++i) {
    const auto device = ui_->gallery_recent_model->row_data(i);
    if (device && device->selected && !device->added &&
        !ui_->gallery.Contains(std::string(device->id)))
      ids.emplace_back(device->id);
  }
  if (ids.empty()) return false;
  const auto group = Trim(input_group);
  auto updated = ui_->gallery;
  updated.AddMany(ids, group);
  if (!updated.Save(*config_center_)) {
    ui_->wall->set_gallery_notice(UiText(
        localization::Literal("保存失败，请重试", localization_language_index_)));
    return false;
  }
  ui_->gallery = std::move(updated);
  // Import only membership. Existing recent credentials remain in their own
  // store and are looked up by the normal connect action when requested.
  for (const auto& id : ids) {
    ui_->gallery_hidden_active_ids.erase(id);
    if (auto props = FindRemoteSession(id)) {
      props->wall_managed_ = true;
      MuteRemoteAudio(props);
    }
  }
  ui_->gallery_focus.clear();
  ui_->gallery.selected.clear();
  ui_->wall->set_gallery_batch(false);
  const int group_index = group.empty() ? 0 :
      int(std::find(ui_->gallery.groups.begin(), ui_->gallery.groups.end(), group) -
          ui_->gallery.groups.begin()) + 1;
  ui_->wall->set_gallery_group_index(group_index);
  const auto visible = ui_->gallery.Ids(group);
  ui_->gallery.page = (std::find(visible.begin(), visible.end(), ids.front()) -
                      visible.begin()) / ui_->gallery.capacity;
  ui_->gallery_synced = {};
  ui_->wall->set_gallery_notice("");
  return true;
}

void GuiApplication::DeviceGroupAction(const std::string& action,
                                      const std::string& value,
                                      bool gallery_window) {
  auto& editor = ui_->group_editors[gallery_window];
  auto& main = ui_->Window(gallery_window);
  main->set_device_group_error("");
  if (action == "close") {
    editor.id.clear();
    editor.options->set_vector({});
  } else if (action == "open") {
    editor.id = value;
    std::vector<ui::DeviceGroupOption> options;
    options.push_back({"", true});
    for (const auto& name : ui_->gallery.groups) {
      const bool selected = std::any_of(
          ui_->gallery.members.begin(), ui_->gallery.members.end(),
          [&](const auto& m) { return m.id == value && m.group == name; });
      options.push_back({UiText(name), selected});
      if (selected) options.front().selected = false;
    }
    editor.options->set_vector(options);
    main->set_device_group_options(editor.options);
  } else if (action == "toggle" && !editor.id.empty()) {
    bool grouped = false;
    for (size_t i = 1; i < editor.options->row_count(); ++i) {
      auto option = *editor.options->row_data(i);
      if (value.empty()) option.selected = false;
      else if (std::string(option.name) == value) option.selected = !option.selected;
      grouped |= option.selected;
      editor.options->set_row_data(i, option);
    }
    editor.options->set_row_data(0, {"", !grouped});
    if (value.empty()) main->set_device_group_new_name("");
  }
}

bool GuiApplication::SaveDeviceGroups(const std::string& new_group,
                                      bool gallery_window) {
  auto& editor = ui_->group_editors[gallery_window];
  auto& main = ui_->Window(gallery_window);
  const auto& id = editor.id;
  if (!gallery::Workspace::ValidId(id)) return false;
  std::vector<std::string> names;
  for (size_t i = 0; i < editor.options->row_count(); ++i) {
    const auto option = *editor.options->row_data(i);
    if (option.selected && !option.name.empty()) names.emplace_back(option.name);
  }
  if (const auto name = Trim(new_group); !name.empty()) names.push_back(name);

  auto updated = ui_->gallery;
  if (!updated.SetGroups(id, names) || !updated.Save(*config_center_)) {
    main->set_device_group_error(UiText(
        localization::Literal("保存失败，请重试", localization_language_index_)));
    return false;
  }
  // Removing an empty group shifts indices. Retain the filter by name instead
  // of accidentally switching to a different group at the old index.
  const int index = ui_->wall->get_gallery_group_index();
  const auto current = index > 0 && index <= int(ui_->gallery.groups.size())
                           ? ui_->gallery.groups[index - 1] : std::string{};
  ui_->gallery = std::move(updated);
  const auto found = std::find(ui_->gallery.groups.begin(),
                               ui_->gallery.groups.end(), current);
  ui_->wall->set_gallery_group_index(
      found == ui_->gallery.groups.end() ? 0
      : int(found - ui_->gallery.groups.begin()) + 1);
  // Group edits never enroll or unhide a device, or take ownership of an
  // existing session. Only the explicit wall-add actions do that.
  ui_->gallery_synced = {};
  main->set_device_group_error("");
  SyncGallery();
  return true;
}

void GuiApplication::GalleryAction(const std::string& action,
                                   const std::string& value,
                                   bool gallery_window) {
  using OperationState = SlintUi::BatchOperation::State;
  auto& wall = ui_->gallery;
  ui_->gallery_synced = {};
  if (action == "settings-open") {
    ReleaseControl();
    ResetSettingsUi(gallery_window);
    return;
  }
  if (action == "network-open") {
    ReleaseControl();
    ui_->gallery_network_synced = {};
    return;
  }
  const auto tr = [this](const char* zh) {
    return UiText(localization::Literal(zh, localization_language_index_).c_str());
  };
  if (action == "recent-open") {
    ReleaseControl();
    need_to_send_recent_connections_ = true;
    ui_->wall->set_gallery_notice("");
    const int group_index = ui_->wall->get_gallery_group_index();
    ui_->wall->set_gallery_import_group(UiText(
        group_index > 0 && group_index <= int(wall.groups.size())
            ? wall.groups[group_index - 1] : ""));
    std::vector<ui::GalleryRecentDevice> devices;
    std::set<std::string> seen;
    int available = 0;
    for (const auto& [_, recent] : recent_connections_) {
      if (!recent.lan.device_id.empty()) continue;
      if (!gallery::Workspace::ValidId(recent.remote_id) ||
          !seen.insert(recent.remote_id).second)
        continue;
      ui::GalleryRecentDevice device{};
      device.id = UiText(recent.remote_id);
      device.name = UiText(settings_.RecentConnectionDisplayName(recent));
      device.online = IdPresence(recent.remote_id, FindRemoteSession(recent.remote_id).get(),
                                 std::chrono::steady_clock::now()).value_or(false);
      device.added = wall.Contains(recent.remote_id);
      device.selected = device.added;
      if (!device.added) ++available;
      devices.push_back(std::move(device));
    }
    ui_->gallery_recent_model->set_vector(std::move(devices));
    ui_->wall->set_gallery_recent_devices(ui_->gallery_recent_model);
    ui_->wall->set_gallery_recent_selected(0);
    ui_->wall->set_gallery_recent_available(available);
    return;
  }
  if (action == "recent-close") {
    ui_->gallery_recent_model->set_vector({});
    ui_->wall->set_gallery_recent_selected(0);
    ui_->wall->set_gallery_recent_available(0);
    ui_->wall->set_gallery_notice("");
    return;
  }
  if (action == "recent-select" || action == "recent-all") {
    const bool select_all = ui_->wall->get_gallery_recent_selected() <
                           ui_->wall->get_gallery_recent_available();
    int count = 0;
    for (size_t i = 0; i < ui_->gallery_recent_model->row_count(); ++i) {
      auto device = *ui_->gallery_recent_model->row_data(i);
      if (device.added) continue;
      if (action == "recent-all" || std::string(device.id) == value) {
        device.selected = action == "recent-all" ? select_all : !device.selected;
        ui_->gallery_recent_model->set_row_data(i, device);
      }
      if (device.selected) ++count;
    }
    ui_->wall->set_gallery_recent_selected(count);
    return;
  }
  if (action == "add-open") {
    ui_->wall->set_gallery_notice("");
    return;
  } else if (action == "group") {
    ReleaseControl();
    wall.page = 0;
    wall.selected.clear();
    ui_->gallery_focus.clear();
  } else if (action == "selection" || action == "view-mode") {
    ReleaseControl();
    wall.selected.clear();
    ui_->gallery_focus.clear();
  } else if (action == "select") {
    if (!wall.selected.erase(value)) wall.selected.insert(value);
  } else if (action == "all-select") {
    wall.ToggleSelectAll(ui_->gallery_ids);
  } else if (action == "page") {
    ReleaseControl();
    wall.page += value == "next" ? 1 : -1;
    ui_->gallery_focus.clear();
  } else if (action == "focus") {
    ReleaseControl();
    ui_->gallery_focus = value;
  } else if (action == "group-release") {
    // Flush releases to the old group before returning to single-device input.
    ReleasePressedInput();
    gallery_group_control_id_.clear();
    ui_->wall->set_gallery_group_controlling(false);
  } else if (action == "control" || action == "group-control") {
    ReleaseControl();
    auto props = FindRemoteSession(value);
    if (value != ui_->gallery_focus || !props || !props->peer_ ||
        props->closing_ || props->watch_only_ ||
        props->connection_status_ != MiniRtcConnectionStatus::MiniRtcConnectionConnected)
      return;
    {
      std::lock_guard lock(props->gallery_frame_mutex_);
      if (props->gallery_rgba_.empty() ||
          std::chrono::steady_clock::now() - props->gallery_frame_at_ > 5s)
        return;
    }
    ui_->gallery_previous_mouse_control = props->control_mouse_;
    ui_->gallery_control_id = value;
    controlled_remote_id_ = value;
    if (action == "group-control") gallery_group_control_id_ = value;
    ui_->wall->set_gallery_group_controlling(!gallery_group_control_id_.empty());
    props->control_mouse_ = true;
    props->enable_mouse_control_ = true;
    props->clipboard_allowed_ = true;
    // The gallery window FocusScope owns keyboard input. Native capture stays
    // off so local toolbar/menu events never leak into this remote session.
    start_keyboard_capturer_ = false;
    ui_->wall->set_gallery_controlling(true);
  } else if (action == "remove") {
    ReleaseControl();
    auto updated = wall;
    const int group_index = ui_->wall->get_gallery_group_index();
    const std::string group =
        group_index > 0 && group_index <= int(wall.groups.size())
            ? wall.groups[group_index - 1]
            : "";
    updated.Remove(value, group);
    if (updated.Save(*config_center_)) {
      wall = std::move(updated);
      const auto retained =
          std::find(wall.groups.begin(), wall.groups.end(), group);
      ui_->wall->set_gallery_group_index(
          retained == wall.groups.end() ? 0
          : int(retained - wall.groups.begin()) + 1);
      // Only removing from All devices hides an active session. Removing a
      // group assignment still leaves the device enrolled in the wall.
      if (group.empty())
        ui_->gallery_hidden_active_ids.insert(value);
      ui_->gallery_focus.clear();
    }
  } else if (action == "release") {
    ReleaseControl();
  } else if (action == "connect" || action == "disconnect" || action == "mute" ||
             action == "unmute" || action == "file") {
    std::vector<std::string> ids;
    if (!value.empty())
      ids.push_back(value);
    else
      for (const auto& id : ui_->gallery_ids)
        if (wall.selected.count(id)) ids.push_back(id);
    if (ids.empty()) return;
    if (action == "mute" || action == "unmute") {
      for (const auto& id : ids) {
        if (auto props = FindRemoteSession(id);
            props && !props->closing_ &&
            props->connection_status_ == MiniRtcConnectionStatus::MiniRtcConnectionConnected) {
          if (action == "mute") {
            MuteRemoteAudio(props);
          } else {
            UnmuteRemoteAudio(props);
          }
        }
      }
      SyncGallery();
      return;
    }
    if (action == "connect" && !value.empty())
      ui_->gallery_requested_auth = value;
    ReleaseControl();
    if (action == "disconnect") {
      // Disconnect must not wait for long-running file transfers to finish.
      for (const auto& id : ids) DisconnectSession(id);
      SyncGallery();
      return;
    }
    // Capture the selection before the asynchronous file picker opens.
    const auto enqueue = [this, ids, action, value](const std::string& file) {
      RemoteSession::FileTransferInfo queued_file;
      if (action == "file") {
        queued_file.file_path = PathFromUtf8(file);
        const auto name = queued_file.file_path.filename().u8string();
        queued_file.file_name.assign(name.begin(), name.end());
        std::error_code ec;
        if (std::filesystem::is_regular_file(queued_file.file_path, ec)) {
          const auto size = std::filesystem::file_size(queued_file.file_path, ec);
          if (!ec) queued_file.file_size = size;
        } else {
          queued_file.status = RemoteSession::FileTransferStatus::Failed;
        }
        if (ec) queued_file.status = RemoteSession::FileTransferStatus::Failed;
      }
      for (const auto& id : ids) {
        if (action == "connect" && !value.empty()) {
          if (auto props = FindRemoteSession(id);
              props && props->connection_auth_.Get().password_required) {
            ui_->gallery_auth_id = id;
            show_connection_status_window_ = true;
          }
        }
        const bool pending =
            std::any_of(ui_->batch_operations.begin(),
                        ui_->batch_operations.end(), [&](const auto& t) {
                          return t.id == id && t.action == action &&
                                 (t.state == OperationState::Queued ||
                                  t.state == OperationState::Running ||
                                  t.state == OperationState::AwaitingPassword);
                        });
        // Repeated file selections are distinct transfers, even to a busy peer.
        if (pending && action != "file") continue;
        SlintUi::BatchOperation operation;
        operation.id = id;
        operation.action = action;
        operation.file = file;
        if (action == "file") {
          operation.file_id = file_transfer::Session::NextFileId();
          auto& notification = ui_->transfer_notifications[operation.file_id];
          notification.info = queued_file;
          notification.info.file_id = operation.file_id;
          notification.info.remote_id = id;
          if (queued_file.status == RemoteSession::FileTransferStatus::Failed)
            operation.state = OperationState::Finished;
        }
        ui_->batch_operations.push_back(std::move(operation));
      }
      SyncGallery();
    };
    if (action == "file") {
      OpenFileDialog(std::string(tr("选择分发文件")),
          [enqueue](std::string file) {
            if (!file.empty()) enqueue(file);
          });
    } else {
      enqueue({});
    }
    return;
  }
  SyncGallery();
}

void GuiApplication::RestoreWindowGeometry(bool before_show,
                                           bool gallery_window) {
  if (!ui_) return;
  auto& placement = gallery_window ? ui_->gallery_window : ui_->connection_window;
  if (!placement.RestoringNormal()) return;
  auto& component = ui_->Window(gallery_window);
  auto& window = component->window();
  const auto current_size = window.size();
  const bool wall_mode = gallery_window;
  const float compact_width = component->get_minimum_window_width();
  const float compact_height = component->get_minimum_window_height();
  float geometry_scale = std::max(1.0f, window.scale_factor());
#if !defined(_WIN32)
  if (!before_show && ui_->loaded_window_scale[gallery_window] > 0) {
    const float ratio = window.scale_factor() / ui_->loaded_window_scale[gallery_window];
    if (placement.wall_position) {
      placement.wall_position->x *= ratio;
      placement.wall_position->y *= ratio;
    }
    if (placement.connection_position) {
      placement.connection_position->x *= ratio;
      placement.connection_position->y *= ratio;
    }
    ui_->loaded_window_scale[gallery_window] = 0;
  }
#endif
  const auto& position = gallery_window
                             ? placement.wall_position
                             : placement.connection_position;
  auto restore_position = position;
#if defined(_WIN32)
  auto display = DisplayForSlintWindow(before_show ? ui_->main->window() : window);
  if (before_show && position) {
    const SDL_Point point{position->x, position->y};
    if (const auto saved_display = SDL_GetDisplayForPoint(&point))
      display = saved_display;
  }
  if (before_show)
    geometry_scale = std::max(1.0f, SDL_GetDisplayContentScale(display));
#endif
  auto target_size = placement.RestoreSize(wall_mode, geometry_scale,
                                           compact_height, compact_width);
#if defined(_WIN32)
  SDL_Rect usable{};
  if (SDL_GetDisplayUsableBounds(display, &usable)) {
    const auto bounds = PhysicalDisplayBounds(usable);
    const auto minimum = placement.RestoreSize(false, geometry_scale,
                                              compact_height, compact_width);
    const auto fitted = window_geometry::FitSize({bounds.width, bounds.height},
        {static_cast<int>(target_size.width), static_cast<int>(target_size.height)},
        {static_cast<int>(minimum.width), static_cast<int>(minimum.height)});
    target_size = slint::PhysicalSize({static_cast<uint32_t>(fitted.width),
                                       static_cast<uint32_t>(fitted.height)});
    if (before_show && (position || wall_mode)) {
      const auto safe_position = position
          ? window_geometry::ClampPosition(bounds, fitted, {position->x, position->y})
          : window_geometry::CenteredPosition(bounds, fitted);
      restore_position = slint::PhysicalPosition({safe_position.x, safe_position.y});
    }
  }
#else
  if (position) {
    auto safe_position = *position;
    // Clamp the requested geometry, never a stale size read immediately
    // after set_size while the compositor is still applying constraints.
    auto safe_size = target_size;
    SDL_Rect available{};
    int display_count = 0;
    SDL_DisplayID* displays = SDL_GetDisplays(&display_count);
    bool found = false;
    for (int i = 0; displays && i < display_count; ++i) {
      SDL_Rect bounds{};
      if (!SDL_GetDisplayUsableBounds(displays[i], &bounds)) continue;
#if defined(__APPLE__)
      const float scale = window.scale_factor();
      bounds.x *= scale;
      bounds.y *= scale;
      bounds.w *= scale;
      bounds.h *= scale;
#endif
      if (i == 0) available = bounds;
      if (position->x < bounds.x + bounds.w - 60 &&
          position->x + int(safe_size.width) > bounds.x + 60 &&
          position->y >= bounds.y && position->y < bounds.y + bounds.h - 60) {
        available = bounds;
        found = true;
        break;
      }
    }
    SDL_free(displays);
    // Preserve a reachable window's anchor, including intentional edge
    // placement. Only recover coordinates when its display is unavailable.
    if (!found && available.w > 0 && available.h > 0) {
      const auto margin = uint32_t(32 * window.scale_factor());
      const auto minimum = placement.RestoreSize(false, window.scale_factor(),
                                               compact_height, compact_width);
      safe_size.width = std::max(minimum.width,
          std::min(safe_size.width, uint32_t(available.w)));
      safe_size.height = std::max(minimum.height, std::min(
          safe_size.height, uint32_t(std::max(1, available.h - int(margin)))));
      safe_position.x = std::clamp(
          safe_position.x, available.x,
          available.x + std::max(0, available.w - int(safe_size.width)));
      safe_position.y = std::clamp(
          safe_position.y, available.y,
          available.y +
              std::max(0, available.h - int(safe_size.height) - int(margin)));
      if (wall_mode) target_size = safe_size;
    }
    restore_position = safe_position;
  }
#endif
  if (before_show) {
    float initial_y_offset = 0;
#if defined(__APPLE__)
    initial_y_offset = MainWindowInitialPositionYOffset();
#endif
    placement.PrepareForShow(window, wall_mode,
        slint::LogicalSize({target_size.width / geometry_scale,
                            target_size.height / geometry_scale}),
        restore_position, initial_y_offset);
    return;
  }
  const bool normal_restored = placement.NormalSizeRestored(current_size, target_size);
  if (!normal_restored && (current_size.width != target_size.width ||
                           current_size.height != target_size.height))
    window.set_size(target_size);
#if !defined(_WIN32)
  if (restore_position) window.set_position(*restore_position);
#endif
  if (normal_restored && wall_mode) {
    if (placement.wall_maximized &&
        !placement.wall_fullscreen) {
#if defined(__APPLE__)
      MaximizeGalleryWindowWithoutAnimation();
#else
      window.set_maximized(true);
#endif
    }
    if (placement.wall_fullscreen) {
#if defined(__APPLE__)
      ConfigureMainWindowChrome(window.appkit_view(), true);
      SetGalleryWindowFullscreen(true);
#else
      window.set_fullscreen(true);
#endif
    }
  }
}

void GuiApplication::SyncWindowGeometry(bool gallery_window) {
  auto& component = ui_->Window(gallery_window);
  auto& window = component->window();
  if (!window.is_visible() || window.is_minimized()) return;
  const auto current_size = window.size();
#if defined(_WIN32)
  // WM_DPICHANGED can precede Slint's resized event. Keep the last stable
  // logical dimensions until the native and cached client sizes agree.
  RECT client{};
  if (const HWND hwnd = window.win32_hwnd(); hwnd && GetClientRect(hwnd, &client) &&
      (current_size.width != static_cast<uint32_t>(client.right) ||
       current_size.height != static_cast<uint32_t>(client.bottom)))
    return;
#endif
  auto& placement = gallery_window ? ui_->gallery_window : ui_->connection_window;
  const bool wall_mode = gallery_window;
  const bool transitioning = gallery_window && ui_->gallery_transition.Active();
  const float compact_width = component->get_minimum_window_width();
  const float compact_height = component->get_minimum_window_height();
#if defined(__APPLE__)
  const bool fullscreen = gallery_window && IsGalleryWindowFullscreen();
  const bool maximized = gallery_window && IsGalleryWindowMaximized();
#else
  const bool fullscreen = window.is_fullscreen();
  const bool maximized = window.is_maximized();
#endif
  if (!transitioning && placement.RecoverSizeMismatch(wall_mode, window.position(), current_size,
                                 window.scale_factor(), window.is_visible(),
                                 window.is_minimized(), fullscreen, maximized,
                                 compact_height, compact_width)) {
    ui_->restore_ticks[gallery_window] = 0;
    const auto target = placement.RestoreSize(wall_mode, window.scale_factor(),
                                               compact_height, compact_width);
    LOG_WARN("DeskHub window size mismatch: wall={} client={}x{} scale={}; restoring={}x{}",
             wall_mode, current_size.width, current_size.height,
             window.scale_factor(), target.width, target.height);
  }
  if (placement.Restoring() && ++ui_->restore_ticks[gallery_window] == 120) {
    const auto target = placement.RestoreSize(wall_mode, window.scale_factor(),
                                            compact_height, compact_width);
    LOG_WARN("DeskHub window restore delayed: wall={} client={}x{} target={}x{} scale={} fullscreen={} maximized={}",
             wall_mode, current_size.width, current_size.height, target.width,
             target.height, window.scale_factor(), fullscreen, maximized);
  }
  if (placement.RestoringNormal()) {
    RestoreWindowGeometry(false, gallery_window);
  } else if (placement.Restoring()) {
    if (placement.FinishRestore(wall_mode, current_size, fullscreen, maximized))
      LOG_INFO("DeskHub window restored: {}; client={}x{} scale={} fullscreen={} maximized={}",
               wall_mode ? "wall" : "connection", current_size.width,
               current_size.height, window.scale_factor(), fullscreen, maximized);
  } else if (window.is_visible() && !window.is_minimized() && !transitioning) {
    placement.Observe(wall_mode, window.position(), current_size, window.scale_factor(),
                      fullscreen, maximized, compact_height, compact_width);
  }
}

void GuiApplication::SyncGallery() {
  using OperationState = SlintUi::BatchOperation::State;
  if (!ui_) return;
  SyncAudioPlayback();
  SyncWindowGeometry(false);
  SyncWindowGeometry(true);
  auto& window = ui_->wall->window();
  const auto current_size = window.size();
  if (ui_->observed_gallery_size &&
      (current_size.width != ui_->observed_gallery_size->width ||
       current_size.height != ui_->observed_gallery_size->height)) {
    if (!ui_->gallery_control_id.empty() && !ui_->gallery_transition.Active())
      ReleaseControl();
    // Native resize can redraw before the usual 200ms preview refresh.
    ui_->gallery_synced = {};
  }
  ui_->observed_gallery_size = current_size;
  const bool wall_mode = window.is_visible();
  const bool visible = wall_mode && !window.is_minimized();
  auto& placement = ui_->gallery_window;
  auto& transition = ui_->gallery_transition;
  if (!visible) transition.Cancel();
#if defined(__APPLE__)
  const bool fullscreen = IsGalleryWindowFullscreen();
#else
  const bool fullscreen = window.is_fullscreen();
#endif
  if (wall_mode && !placement.Restoring()) {
    if (fullscreen != ui_->wall->get_gallery_fullscreen() && !transition.Active())
      ReleaseControl();
    ui_->wall->set_gallery_fullscreen(fullscreen);
  }
  auto cursor_shape = RemoteCursorShape::default_cursor;
  if (!ui_->gallery_control_id.empty()) {
    // Only the selected control source owns the wall cursor, including group
    // control. Followers can report different shapes without replacing it.
    auto controlled = FindRemoteSession(ui_->gallery_control_id);
    if (!visible || !controlled || controlled->closing_ ||
        controlled->connection_status_ != MiniRtcConnectionStatus::MiniRtcConnectionConnected) {
      ReleaseControl();
    } else {
      HostPlatform platform;
      {
        std::lock_guard lock(controlled->remote_version_mutex_);
        platform = controlled->remote_platform_;
      }
      std::lock_guard lock(controlled->remote_cursor_state_mutex_);
      if (controlled->remote_cursor_state_received_)
        cursor_shape = controlled->cursor_presentation_.Resolve(
            SDL_GetTicks(), platform);
    }
  }
  ui_->wall->set_gallery_remote_cursor_shape(static_cast<int>(cursor_shape));
  const auto now = std::chrono::steady_clock::now();
  const auto action = transition.Advance(now, current_size.width, current_size.height,
                                         window.scale_factor(), fullscreen, placement.Restoring());
  if (action == gallery::FullscreenTransition::Action::Apply) {
    // Keep previews visible while native resizing and the gallery model catch
    // up. Only input and geometry persistence wait for the window to settle.
    ui_->wall->set_gallery_fullscreen(transition.Target());
#if defined(__APPLE__)
    if (!SetGalleryWindowFullscreen(transition.Target())) {
      ui_->wall->set_gallery_fullscreen(fullscreen);
      transition.Cancel();
    } else
#else
    window.set_fullscreen(transition.Target());
#endif
    {
      placement.wall_fullscreen = transition.Target();
    }
    ui_->gallery_synced = {};
  }
  ui_->wall->set_gallery_transitioning(transition.Active());
  if (!transition.Active() && now - ui_->gallery_synced <
      (visible ? 16ms : 200ms))
    return;
  ui_->gallery_synced = now;
  // Track every group, including devices that have never connected, without
  // replacing the recent-device subscription or starting an interactive probe.
  const auto presence_ids = ui_->gallery.Ids();
  if (gallery_presence_ids_ != presence_ids) {
    gallery_presence_ids_ = presence_ids;
    need_to_send_recent_connections_ = true;
  }
  if (ui_->wall->get_gallery_importing()) {
    // Keep the picker selection and ordering stable when presence changes.
    int available = 0, selected = 0;
    for (size_t i = 0; i < ui_->gallery_recent_model->row_count(); ++i) {
      auto device = *ui_->gallery_recent_model->row_data(i);
      const std::string id(device.id);
      const bool online = IdPresence(id, FindRemoteSession(id).get(), now).value_or(false);
      const bool added = ui_->gallery.Contains(id);
      if (device.online != online || device.added != added) {
        device.online = online;
        if (device.added != added) device.selected = added;
        device.added = added;
        ui_->gallery_recent_model->set_row_data(i, device);
      }
      if (!device.added) {
        ++available;
        if (device.selected) ++selected;
      }
    }
    ui_->wall->set_gallery_recent_available(available);
    ui_->wall->set_gallery_recent_selected(selected);
  }
  const auto tr = [this](const char* zh) -> std::string {
    return localization::Literal(zh, localization_language_index_).c_str();
  };
  const auto name = [this](const std::string& id) {
    for (const auto& [_, recent] : recent_connections_)
      if (recent.lan.device_id.empty())
        if (recent.remote_id == id)
          return settings_.RecentConnectionDisplayName(recent);
    Thumbnail::RecentConnection device{};
    device.remote_id = id;
    if (auto props = FindRemoteSession(id)) {
      std::lock_guard lock(props->remote_version_mutex_);
      device.remote_host_name = props->remote_host_name_;
    }
    return settings_.RecentConnectionDisplayName(device);
  };
  if (visible && ui_->wall->get_gallery_network_open() &&
      now - ui_->gallery_network_synced >= 1s) {
    ui_->gallery_network_synced = now;
    // This list follows live connections, independently of the wall's current
    // group and page. Never show saved, queued or still-connecting devices.
    std::vector<std::string> connected_ids;
    {
      std::shared_lock lock(remote_sessions_mutex_);
      for (const auto& [id, props] : remote_sessions_)
        if (props && !props->lan_session_ && !props->closing_ &&
            props->connection_status_ == MiniRtcConnectionStatus::MiniRtcConnectionConnected)
          connected_ids.push_back(id);
    }
    std::sort(connected_ids.begin(), connected_ids.end());
    std::vector<ui::GalleryNetworkDevice> devices;
    for (const auto& id : connected_ids) {
      const auto props = FindRemoteSession(id);
      if (!props || props->closing_ ||
          props->connection_status_ != MiniRtcConnectionStatus::MiniRtcConnectionConnected)
        continue;
      ui::GalleryNetworkDevice device{};
      device.name = UiText(name(id));
      device.id = UiText(FormatPeerId(id.c_str()));
      const auto mode = props->traversal_mode_.load();
      device.mode = UiText(mode == MiniRtcTraversalMode::MiniRtcTraversalP2P
          ? tr("直连")
          : mode == MiniRtcTraversalMode::MiniRtcTraversalUnknown
              ? tr("等待统计")
              : tr("中继"));
      device.inbound = device.outbound = device.loss = "—";
      device.video_latency = "—";
      // Prefer the wall's own frame path. An independently displayed stream
      // may still supply a measurement for a device outside the current page.
      auto video_latency = props->gallery_video_latency_->Get(now);
      if (!video_latency) video_latency = props->video_latency_->Get(now);
      if (video_latency) {
        const auto ms = video_latency->average_ms;
        device.video_latency = UiText(ms < 1 ? "<1 ms"
            : std::to_string(static_cast<int>(std::lround(ms))) + " ms");
      }
      const auto video = props->received_video_stats_.Get(now);
      device.resolution = video.width > 0 && video.height > 0
          ? UiText(FormatResolution(video.width, video.height))
          : UiText("—");
      const auto* active_stream = FindStreamView(id);
      const std::optional<int> display_fps =
          (active_stream && props->fps_ > 0) ? std::optional<int>(props->fps_)
                                             : video.fps;
      device.fps =
          display_fps ? UiText(std::to_string(*display_fps) + " FPS") : UiText("—");
      const auto codecs = props->net_traffic_stats_.LoadVideoCodecs();
      device.encoder = UiText(codecs.remote_encoder.empty() ? "—" : codecs.remote_encoder);
      device.decoder = UiText(codecs.local_decoder.empty() ? "—" : codecs.local_decoder);
      const bool has_report = props->net_traffic_stats_.HasRecentReport(now);
      const auto stats = props->net_traffic_stats_.Load();
      if (mode == MiniRtcTraversalP2P && has_report) {
        device.local_endpoint = UiText(stats.local_endpoint);
        device.remote_endpoint = UiText(stats.remote_endpoint);
      }
      // Use negotiated transport state, never the local encryption preference.
      // Missing/stale reports cannot confirm either encrypted or plaintext.
      device.encryption_known = has_report;
      device.encryption_enabled = has_report && stats.srtp_active;
      if (mode != MiniRtcTraversalMode::MiniRtcTraversalUnknown && has_report) {
        device.inbound = UiText(FormatBitrate(stats.total_inbound_stats.bitrate));
        device.outbound = UiText(FormatBitrate(stats.total_outbound_stats.bitrate));
        // MiniRTC's total loss is a sum of media fractions, not an aggregate.
        // Report video loss explicitly, and only after receiving video packets.
        if (stats.video_inbound_stats.rtp_packet_count > 0 &&
            std::isfinite(stats.video_inbound_stats.loss_rate)) {
          char loss[24];
          std::snprintf(loss, sizeof(loss), "%.1f%%",
              std::clamp(stats.video_inbound_stats.loss_rate, 0.0f, 1.0f) * 100.0f);
          device.loss = UiText(loss);
        }
      }
      devices.push_back(std::move(device));
    }
    if (ui_->gallery_network_model->row_count() != devices.size())
      ui_->gallery_network_model->set_vector(std::move(devices));
    else
      for (size_t i = 0; i < devices.size(); ++i)
        ui_->gallery_network_model->set_row_data(i, devices[i]);
  }
  // Limit simultaneous operations without keeping a user-facing operation list
  // or operation history. Targets stay fixed when the selection changes.
  int running = std::count_if(
      ui_->batch_operations.begin(), ui_->batch_operations.end(),
      [](const auto& t) { return t.state == OperationState::Running; });
  for (auto& operation : ui_->batch_operations) {
    if (operation.state == OperationState::Queued && running < 4) {
      if (operation.action == "connect" &&
          session_cleanup_tasks_.count(operation.id))
        continue;
      operation.started = now;
      operation.state = OperationState::Running;
      ++running;
      auto props = FindRemoteSession(operation.id);
      if (operation.action == "connect") {
        if (props && !props->closing_) {
          // A wall connect can reuse an already connected/connecting peer.
          props->wall_managed_ = true;
          MuteRemoteAudio(props);
        }
        const auto status = props ? props->connection_status_.load()
                                  : MiniRtcConnectionStatus::MiniRtcConnectionClosed;
        const bool usable = props && props->peer_ && !props->closing_;
        const bool connecting = usable &&
            (status == MiniRtcConnectionStatus::MiniRtcConnectionConnecting ||
             status == MiniRtcConnectionStatus::MiniRtcConnectionGathering);
        if (!signal_connected_)
          operation.state = OperationState::Finished;
        else if (!(usable && status == MiniRtcConnectionStatus::MiniRtcConnectionConnected) &&
                 (!connecting || operation.password)) {
          std::string password = operation.password.value_or("");
          bool remember = operation.remember_password;
          if (!operation.password)
            for (const auto& [_, recent] : recent_connections_)
              if (recent.lan.device_id.empty())
                if (recent.remote_id == operation.id) {
                  password = recent.password;
                  remember = recent.remember_password;
                  break;
                }
          // Join itself determines availability. Background probes must never
          // overwrite the interactive page's single pending presence probe.
          ConnectTo(operation.id, password.c_str(), remember, true, true);
          props = FindRemoteSession(operation.id);
          if (props && props->closing_) {
            // ConnectTo retained these credentials in pending_reconnects_.
            operation.password.reset();
            operation.state = OperationState::Queued;
            --running;
            continue;
          }
          operation.password.reset();
        }
      } else if (!props || !props->peer_ ||
                 props->connection_status_ != MiniRtcConnectionStatus::MiniRtcConnectionConnected) {
        operation.state = OperationState::Finished;
      } else if (operation.action == "file") {
        if (!transfers_.ProcessSelectedFile(operation.file, props,
                                            props->file_label_, {}, operation.file_id))
          operation.state = OperationState::Finished;
      }
      operation.session = props;
    }
    auto props = operation.session.lock();
    if (props && ui_->gallery_requested_auth == operation.id &&
        props->connection_auth_.Get().password_required) {
      ui_->gallery_auth_id = operation.id;
      ui_->gallery_requested_auth.clear();
      show_connection_status_window_ = true;
    }
    if (operation.state == OperationState::Running ||
        operation.state == OperationState::AwaitingPassword) {
      if (!props || props->closing_)
        operation.state = OperationState::Finished;
      else if (operation.action == "connect") {
        const auto status = props->connection_status_.load();
        const auto auth = props->connection_auth_.Get();
        if (status == MiniRtcConnectionStatus::MiniRtcConnectionConnected)
          operation.state = OperationState::Finished;
        else if (auth.password_required && !auth.validating)
          operation.state = OperationState::AwaitingPassword;
        else if (status != MiniRtcConnectionStatus::MiniRtcConnectionConnecting &&
                 status != MiniRtcConnectionStatus::MiniRtcConnectionGathering && !auth.validating)
          operation.state = OperationState::Finished;
        else if (operation.state == OperationState::AwaitingPassword) {
          operation.state = OperationState::Running;
          operation.started = now;
        } else if (now - operation.started > 30s) {
          operation.state = OperationState::Finished;
          DisconnectSession(operation.id);
        }
      } else if (props->connection_status_ != MiniRtcConnectionStatus::MiniRtcConnectionConnected)
        operation.state = OperationState::Finished;
      else if (operation.action == "file") {
        std::lock_guard lock(props->file_transfer_.file_transfer_list_mutex_);
        const auto& files = props->file_transfer_.file_transfer_list_;
        const auto file = std::find_if(files.begin(), files.end(), [&](const auto& info) {
          return info.file_id == operation.file_id;
        });
        if (file == files.end() ||
            file->status == RemoteSession::FileTransferStatus::Completed ||
            file->status == RemoteSession::FileTransferStatus::Failed ||
            file->status == RemoteSession::FileTransferStatus::Cancelled)
          operation.state = OperationState::Finished;
      }
    }
  }
  std::erase_if(ui_->batch_operations, [](const auto& operation) {
    return operation.state == OperationState::Finished;
  });
  SaveGalleryWindowState();

  auto& wall = ui_->gallery;
  std::unordered_map<std::string, std::string> group_labels;
  for (const auto& member : wall.members) {
    if (member.group.empty()) continue;
    auto& label = group_labels[member.id];
    if (!label.empty()) label += " · ";
    label += member.group;
  }
  std::vector<slint::SharedString> groups{
      UiText(tr("全部设备"))};
  for (const auto& group : wall.groups) groups.push_back(UiText(group));
  const auto old_groups = ui_->wall->get_gallery_groups();
  bool changed_groups = !old_groups || old_groups->row_count() != groups.size();
  if (!changed_groups)
    for (size_t i = 0; i < groups.size(); ++i)
      changed_groups |= old_groups->row_data(i) != groups[i];
  if (changed_groups)
    ui_->wall->set_gallery_groups(
        std::make_shared<slint::VectorModel<slint::SharedString>>(groups));
  const int group_index = std::clamp(ui_->wall->get_gallery_group_index(), 0,
                                     int(wall.groups.size()));
  auto ids = wall.Ids(group_index == 0 ? "" : wall.groups[group_index - 1]);
  if (group_index == 0) {
    std::shared_lock lock(remote_sessions_mutex_);
    std::vector<std::string> active;
    for (const auto& [id, props] : remote_sessions_)
      if (props && !props->closing_ && !ui_->gallery_hidden_active_ids.count(id) &&
          std::find(ids.begin(), ids.end(), id) == ids.end())
        active.push_back(id);
    std::sort(active.begin(), active.end());
    ids.insert(ids.end(), active.begin(), active.end());
  }
  ids = wall.OrderIds(ids);
  ui_->gallery_ids = ids;
  std::erase_if(wall.selected, [&](const auto& id) {
    return std::find(ids.begin(), ids.end(), id) == ids.end();
  });
  const int columns = std::max(1, ui_->wall->get_gallery_columns());
  const int rows = std::max(1, ui_->wall->get_gallery_rows());
  wall.ResizePage(columns * rows, ids.size());
  // Resizing/fullscreen changes page capacity. Keep the focused device in
  // the page model so the rail shows the other devices on the same page.
  if (!ui_->gallery_focus.empty()) {
    const auto focused = std::find(ids.begin(), ids.end(), ui_->gallery_focus);
    if (focused != ids.end())
      wall.page = std::distance(ids.begin(), focused) / wall.capacity;
    else {
      ReleaseControl();
      ui_->gallery_focus.clear();
    }
  }
  ui_->wall->set_gallery_page(wall.page);
  ui_->wall->set_gallery_pages(
      std::max(1, (int(ids.size()) + wall.capacity - 1) / wall.capacity));
  ui_->wall->set_gallery_count(ids.size());
  int connected = 0, selected_on_page = 0;
  const auto gallery_viewport = visible && !ui_->gallery_focus.empty()
      ? gallery::PreviewResolution::Viewport(
            ui_->wall->get_gallery_video_width(),
            ui_->wall->get_gallery_video_height(), window.scale_factor())
      : gallery::PreviewResolution{};
  const auto gallery_preview_viewport = visible
      ? gallery::PreviewResolution::Viewport(
            ui_->wall->get_gallery_preview_width(),
            ui_->wall->get_gallery_preview_height(), window.scale_factor())
      : gallery::PreviewResolution{};
  std::set<std::string> preview_ids;
  std::vector<ui::GalleryTile> tiles;
  std::vector<VideoLatencyFrame> submitted_previews;
  const auto make_tile = [&](const std::string& id, bool preview) {
    ui::GalleryTile tile{};
    tile.id = UiText(id);
    tile.name = UiText(name(id));
    tile.group_names = UiText(group_labels[id]);
    tile.selected = wall.selected.count(id);
    auto props = FindRemoteSession(id);
    for (const auto& [_, recent] : recent_connections_) {
      if (!recent.lan.device_id.empty()) continue;
      if (recent.remote_id != id) continue;
      tile.host_name = UiText(recent.remote_host_name);
      break;
    }
    if (props && tile.host_name.empty()) {
      std::lock_guard lock(props->remote_version_mutex_);
      tile.host_name = UiText(props->remote_host_name_);
    }
    tile.connected = props &&
                     props->connection_status_ == MiniRtcConnectionStatus::MiniRtcConnectionConnected &&
                     !props->closing_;
    const auto online = IdPresence(id, props.get(), now);
    tile.online = online.value_or(false);
    tile.presence_known = online.has_value();
    tile.status = UiText(
        tile.connected ? tr("等待画面")
                       : tr("未连接"));
    const bool queued = !tile.connected && std::any_of(
        ui_->batch_operations.begin(), ui_->batch_operations.end(),
        [&](const auto& operation) {
          return operation.id == id && operation.action == "connect" &&
                 operation.state == OperationState::Queued;
        });
    // A queued retry takes precedence over errors from the previous session.
    if (queued)
      tile.status = UiText(tr("队列中"));
    else if (props && props->connection_auth_.Get().password_required)
      tile.status = UiText(tr("需要密码"));
    else if (props && !tile.connected)
      tile.status = UiText(ConnectionStatusText(
          props->connection_status_.load(), localization_language_index_));
    if (preview && visible && tile.connected) {
      preview_ids.insert(id);
      const auto viewport = ui_->gallery_focus == id
          ? gallery_viewport : gallery_preview_viewport;
      props->gallery_preview_width_.store(
          std::max({320, viewport.width, viewport.height}),
          std::memory_order_release);
      std::lock_guard lock(props->gallery_frame_mutex_);
      if (!props->gallery_rgba_.empty()) {
        auto& cached = ui_->gallery_previews[id];
        if (cached.sequence != props->gallery_sequence_ ||
            cached.session.lock() != props) {
          slint::SharedPixelBuffer<slint::Rgba8Pixel> pixels(
              props->gallery_width_, props->gallery_height_);
          std::memcpy(pixels.begin(), props->gallery_rgba_.data(),
                      props->gallery_rgba_.size());
          cached.image = slint::Image(std::move(pixels));
          cached.sequence = props->gallery_sequence_;
          cached.session = props;
          submitted_previews.push_back(props->gallery_frame_timing_);
        }
        tile.frame = cached.image;
        tile.has_frame = true;
        tile.stale = now - props->gallery_frame_at_ > 5s;
        tile.status =
            UiText(tile.stale ? tr("画面已停留")
                              : tr("只读预览"));
      }
    }
    return tile;
  };
  for (size_t i = 0; i < ids.size(); ++i) {
    const auto props = FindRemoteSession(ids[i]);
    if (props && props->connection_status_ == MiniRtcConnectionStatus::MiniRtcConnectionConnected &&
        !props->closing_) {
      ++connected;
    }
    if (i >= size_t(wall.page * wall.capacity) &&
        i < size_t((wall.page + 1) * wall.capacity)) {
      if (wall.selected.count(ids[i])) ++selected_on_page;
      tiles.push_back(make_tile(ids[i], true));
    }
  }
  if (ui_->gallery_model->row_count() != tiles.size())
    ui_->gallery_model->set_vector(std::move(tiles));
  else
    for (size_t i = 0; i < tiles.size(); ++i)
      ui_->gallery_model->set_row_data(i, tiles[i]);
  ui_->wall->set_gallery_focused(ui_->gallery_focus.empty()
                                     ? ui::GalleryTile{}
                                     : make_tile(ui_->gallery_focus, true));
  // Count each newly submitted image once, including conversion and UI queue
  // time. Slint image submission does not confirm physical screen presentation.
  for (const auto& timing : submitted_previews) timing.MarkSubmitted();
  ui_->wall->set_gallery_connected(connected);
  if (!ui_->wall->get_gallery_adding() && !ui_->wall->get_gallery_importing())
    ui_->wall->set_gallery_notice("");
  ui_->wall->set_gallery_selected(wall.selected.size());
  ui_->wall->set_gallery_hidden_selected(wall.selected.size() -
                                         selected_on_page);
  std::vector<ui::GalleryActionDevice> selected_devices;
  bool selected_audio_available = false, selected_audio_muted = true;
  for (const auto& id : ids)
    if (wall.selected.count(id)) {
      ui::GalleryActionDevice device{};
      device.id = UiText(id);
      device.name = UiText(name(id));
      const auto props = FindRemoteSession(id);
      device.connected = props && !props->closing_ &&
                         props->connection_status_ == MiniRtcConnectionStatus::MiniRtcConnectionConnected;
      if (device.connected) {
        selected_audio_available = true;
        selected_audio_muted &= !props->audio_capture_button_pressed_;
      }
      selected_devices.push_back(std::move(device));
    }
  ui_->wall->set_gallery_selected_audio_available(selected_audio_available);
  ui_->wall->set_gallery_selected_audio_muted(selected_audio_available &&
                                             selected_audio_muted);
  if (ui_->gallery_selected_model->row_count() != selected_devices.size())
    ui_->gallery_selected_model->set_vector(std::move(selected_devices));
  else
    for (size_t i = 0; i < selected_devices.size(); ++i) {
      const auto old = *ui_->gallery_selected_model->row_data(i);
      const auto& device = selected_devices[i];
      if (old.id != device.id || old.name != device.name ||
          old.connected != device.connected)
        ui_->gallery_selected_model->set_row_data(i, device);
    }
  auto& pending_previews = ui_->gallery_pending_previews;
  auto& bandwidth_demands = ui_->gallery_bandwidth_demands;
  pending_previews.clear();
  bandwidth_demands.clear();
  {
    std::shared_lock lock(remote_sessions_mutex_);
    pending_previews.reserve(remote_sessions_.size());
    bandwidth_demands.reserve(remote_sessions_.size());
    for (const auto& [id, props] : remote_sessions_) {
      if (!props || props->closing_) continue;
      if (!preview_ids.count(id)) {
        props->gallery_preview_width_.store(0, std::memory_order_release);
        std::unique_lock conversion_lock(props->gallery_conversion_mutex_,
                                         std::try_to_lock);
        if (conversion_lock.owns_lock()) {
          std::vector<unsigned char>().swap(props->gallery_nv12_);
          std::vector<unsigned char>().swap(props->gallery_scaled_);
          std::vector<unsigned char>().swap(props->gallery_rgba_back_);
        }
        std::lock_guard frame_lock(props->gallery_frame_mutex_);
        std::vector<unsigned char>().swap(props->gallery_rgba_);
        props->gallery_width_ = 0;
        props->gallery_height_ = 0;
      }
      if (props->preview_subscription_supported_ &&
          props->connection_status_ == MiniRtcConnectionStatus::MiniRtcConnectionConnected) {
        if (wall_mode && !ui_->gallery_hidden_active_ids.count(id))
          props->wall_managed_ = true;
        // Keep session quality and audio; wall bandwidth, resolution and
        // cadence requests never overwrite session preferences.
        const auto preset = ClampVideoQualityPreset(props->video_quality_preset_.load());
        const bool adaptive_resolution = props->adaptive_resolution_.load();
        PreviewSubscription demand;
        {
          std::lock_guard settings_lock(props->video_settings_mutex_);
          const int quality = props->wall_managed_
              ? props->video_settings_.quality
              : VideoQualityPresetWireQuality(preset);
          const int preference = EffectiveDegradationPreference(
              props->video_settings_.frame_rate,
              std::optional<bool>(adaptive_resolution));
          demand = PreviewSubscription::Interactive(
              quality, props->video_settings_.frame_rate,
              preference, props->audio_allowed_.load());
          demand.adaptive_resolution = adaptive_resolution;
        }
        if (props->wall_managed_)
          wall.stream_settings.ApplyFrameRate(demand, props->preview_fps15_supported_);
        const bool needs_sync = props->preview_needs_sync_.exchange(false);
        const auto* view = FindStreamView(id);
        const bool stream_visible = view && view->Visible() && props->stream_window_open_;
        const bool stream_needs_video = view && props->stream_window_open_ &&
            (stream_visible || !config_center_->IsPauseVideoWhenMinimized());
        if (props->preview_resolution_supported_) {
          const auto wall_viewport = !preview_ids.count(id)
              ? gallery::PreviewResolution{}
              : ui_->gallery_focus == id ? gallery_viewport
                                        : gallery_preview_viewport;
          gallery::PreviewResolution desired;
          if (props->wall_managed_) {
            desired = wall.stream_settings.Resolution(true, wall_viewport,
                stream_visible ? gallery::PreviewResolution::Viewport(
                    view->window->get_video_area_width(), view->window->get_video_area_height(),
                    view->window->window().scale_factor()) : gallery::PreviewResolution{});
          } else if (stream_needs_video) {
            const auto& display = view->resolution_choices;
            const bool have_display = display.display_id == props->selected_display_ &&
                                      display.current.width > 0 &&
                                      display.current.height > 0;
            const int source_width = have_display ? display.current.width : 0;
            const int source_height = have_display ? display.current.height : 0;
            int interactive_limit = 0;
            const bool past_startup_grace =
                props->session_observability_ &&
                now - props->session_observability_->connect_time >= 5s;
            if (adaptive_resolution && past_startup_grace &&
                config_center_->VideoGapCompensationEnabled()) {
              const int source_edge = std::max(source_width, source_height);
              interactive_limit =
                  props->net_traffic_stats_.InteractiveVideoLongEdge(source_edge);
            }
            const auto bound = ResolveStreamResolutionBound(
                preset, source_width, source_height,
                adaptive_resolution, interactive_limit);
            desired = {bound.first, bound.second};
          }
          const auto resolution = props->preview_resolution_.Update(desired, now, needs_sync);
          demand.version = 2;
          demand.width = resolution.width;
          demand.height = resolution.height;
        }
        if (!preview_ids.count(id) && !stream_needs_video)
          demand.fps = 0;
        // The host only encodes high frame rates when it advertised support;
        // clamp here so a stock peer never sees a tier it rejects.
        demand.frame_rate = NegotiatedVideoFrameRate(
            demand.frame_rate, props->high_fps_supported_.load());
        gallery::PreviewBandwidthDemand bandwidth;
        if (props->preview_bandwidth_supported_) {
          demand.max_bitrate_bps = 0;
          if (props->wall_managed_ && demand.fps > 0) {
            bandwidth = {
                gallery::PreviewBandwidthDemand::Estimate(
                    demand.width, demand.height,
                    demand.fps == 60 ? demand.frame_rate : demand.fps),
                stream_visible || (visible && ui_->gallery_focus == id)};
          }
        }
        bandwidth_demands.push_back(bandwidth);
        pending_previews.push_back({props, demand, needs_sync});
      }
    }
  }
  const auto& allocations = ui_->gallery_bandwidth_allocator.Allocate(
      bandwidth_demands, wall.stream_settings.bandwidth_mbps * 1'000'000);
  for (size_t i = 0; i < pending_previews.size(); ++i) {
    if (bandwidth_demands[i].desired_bps == 0) continue;
    auto& demand = pending_previews[i].demand;
    // Quantize down to avoid resending subscriptions for sub-kbit rounding.
    const int bitrate = allocations[i] / 1000 * 1000;
    demand.max_bitrate_bps = bitrate;
    if (!bitrate) demand.fps = 0;
  }
  // Fold the per-session bitrate cap into the wire demand. The subscription
  // max_bitrate_bps already reaches MiniRtcUpdateVideoBitrateLimit on capable
  // hosts, so the cap applies live without reconnecting. When the gallery
  // allocator also produced a budget, the stricter of the two wins: the cap
  // is the user's hard ceiling, the allocator only ever borrows below it.
  for (auto& pending : pending_previews) {
    auto& props = pending.props;
    auto& demand = pending.demand;
    if (!props->preview_bandwidth_supported_) continue;
    const int cap = BitrateCapPreset::WireCapBpsForPeer(
        props->video_bitrate_cap_bps_.load(),
        props->high_bitrate_supported_.load());
    if (cap <= 0) continue;
    const int current = demand.max_bitrate_bps.value_or(0);
    demand.max_bitrate_bps = current <= 0 ? cap : std::min(current, cap);
  }
  for (auto& pending : pending_previews) {
    auto& props = pending.props;
    auto& demand = pending.demand;
    const bool acknowledged =
        props->preview_ack_.load() == props->preview_request_ &&
        props->preview_accepted_.load();
    if (pending.needs_sync || !demand.SameSettings(props->preview_requested_) ||
        (!acknowledged && now - props->preview_request_at_ > 5s)) {
      demand.request_id = ++props->preview_request_;
      if (!demand.request_id) demand.request_id = ++props->preview_request_;
      const auto message = demand.ToJson().dump();
      if (MiniRtcSendReliableDataFrame(props->peer_, message.data(), message.size(),
                                props->control_data_label_.c_str()) == 0)
        props->preview_requested_ = demand;
      props->preview_request_at_ = now;
    }
  }
  // Reuse capacity without retaining disconnected sessions between refreshes.
  pending_previews.clear();
  std::erase_if(ui_->gallery_previews, [&](const auto& item) {
    return !preview_ids.count(item.first);
  });
}

void GuiApplication::Cleanup() {
  // Deactivate queued presentation work before sessions/renderers are released.
  // This covers every platform: the wakeup may be invoked from a decoder thread
  // that outlives the window.
  std::atomic_store_explicit(&video_frame_wakeup_,
      std::shared_ptr<const std::function<void()>>{}, std::memory_order_release);
#if defined(__APPLE__)
  if (ui_) ui_->video_scheduler.Stop();
#endif
#if defined(__APPLE__)
  // Capture must end before session teardown: the capturer swallows mouse
  // input system-wide, and quitting with it live would strand the user on a
  // frozen cursor until process death released it.
  ExitGameMode();
#endif
  BeginShutdown();
  while (!ShutdownDrained())
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  remote_input_.Stop();
#if _WIN32
  windows_rdp_handoff_allowed_->store(false, std::memory_order_relaxed);
  windows_rdp_handoff_connected_->store(false, std::memory_order_relaxed);
  if (windows_service_worker_) windows_service_worker_->Reset();
#endif
#if defined(__linux__) && !defined(__OHOS__)
  HeadlessConsole::Instance().BindSettings(nullptr, {}, {});
#endif
  if (!ui_) {
    SDL_Quit();
    return;
  }
  ui_->file_dialog_lifetime.reset();
#if defined(__APPLE__)
  CancelNativeFileDialog();
#endif
  SaveGalleryWindowState();
#if defined(__APPLE__)
  SetGalleryWindowFullscreen(false);
#endif
  ui_->wall->hide();
  for (auto& [_, notification] : ui_->transfer_notifications)
    if (notification.window) (*notification.window)->hide();
  ui_->transfer_notifications.clear();
  if (ui_->clipboard_notification) (*ui_->clipboard_notification)->hide();
  ui_->clipboard_notification.reset();
  ui_->timer.stop();
  ui_->video_timer.stop();
#if _WIN32 && CROSSDESK_PORTABLE
  JoinPortableWindowsServiceInstallThread();
#endif
  privacy_.Disable();
  clipboard_.Shutdown();
  ReleaseControl();
  keyboard_.ReleaseAllRemotePressedKeys("application_exit");
  devices_.DestroyDevices();
  privacy_.Shutdown();
  devices_.DestroyFactories();
  CloseAllRemoteSessions();
  WaitForSessionCleanup();
  devices_.DestroyAudioOutput();
  for (auto& [_, view] : ui_->streams) view.SaveSize(*config_center_);
  ui_->streams.clear();
#if defined(_WIN32) || defined(__APPLE__) || defined(__linux__)
  if (ui_->tray) {
    ui_->tray->RemoveTrayIcon();
    ui_->tray.reset();
  }
#endif
  ui_.reset();
  SDL_Quit();
}

#ifndef __OHOS__
bool GuiApplication::BeginUpdateInstallRestart(
    const std::filesystem::path& asset_path, int asset_kind,
    const std::string& target_tag, std::string* error_out) {
  const auto kind = static_cast<updates::UpdateAssetKind>(asset_kind);
  if (!updates::CanAutoInstall(kind)) {
    if (error_out) *error_out = "当前安装方式不支持自动更新";
    return false;
  }
  std::error_code ec;
  if (!std::filesystem::is_regular_file(asset_path, ec)) {
    if (error_out) *error_out = "更新文件不存在";
    return false;
  }

  updates::RecoveryManifest manifest;
  manifest.created_epoch_sec = static_cast<int64_t>(
      std::chrono::duration_cast<std::chrono::seconds>(
          std::chrono::system_clock::now().time_since_epoch())
          .count());
  manifest.target_version = target_tag;
  {
    std::shared_lock lock(remote_sessions_mutex_);
    for (const auto& [id, props] : remote_sessions_) {
      if (!props || props->closing_) continue;
      if (!props->connection_established_ && !props->was_connected_) continue;
      updates::RecoverableSession entry;
      entry.is_lan = (props->lan_session_ != nullptr);
      entry.remote_id = id;
      entry.lan_address = props->lan_endpoint_address_;
      entry.lan_port = props->lan_endpoint_port_;
      entry.lan_device_id = props->lan_device_id_;
      entry.remember_password = props->remember_password_;
      entry.watch_only = props->watch_only_;
      if (entry.is_lan && (entry.lan_address.empty() || entry.lan_port == 0)) {
        for (const auto& [_, recent] : recent_connections_) {
          if (recent.remote_id == id) {
            entry.lan_address = recent.lan.address;
            entry.lan_port = recent.lan.port;
            if (entry.lan_device_id.empty())
              entry.lan_device_id = recent.lan.device_id;
            break;
          }
        }
      }
      manifest.sessions.push_back(std::move(entry));
    }
  }
  if (!manifest.sessions.empty()) {
    const auto manifest_path = path_manager_->GetConfigPath() / "update_resume.json";
    if (updates::SaveRecoveryManifest(manifest_path, manifest)) {
      LOG_INFO("Saved {} active session(s) for post-update recovery",
               manifest.sessions.size());
    }
  }

  const auto controllers = ConnectedControllers();
  if (!controllers.empty()) {
    const std::string notice = updates::BuildHostRestartingMessage();
    for (const auto& ctrl_id : controllers) {
      SendControllerData(ctrl_id, notice.data(), notice.size(),
                         control_data_label_.c_str());
    }
    LOG_INFO("Notified {} connected controller(s) of host update restart",
             controllers.size());
  }

  ui_->pending_update_install = SlintUi::PendingUpdateInstall{
      .asset_path = asset_path,
      .kind = kind,
      .target_tag = target_tag,
      .launch_at = std::chrono::steady_clock::now() +
                   std::chrono::milliseconds(controllers.empty() ? 50 : 350),
  };
  return true;
}

void GuiApplication::LoadStartupUpdateRecovery() {
  if (!ui_ || !path_manager_) return;
  const auto now_epoch = static_cast<int64_t>(
      std::chrono::duration_cast<std::chrono::seconds>(
          std::chrono::system_clock::now().time_since_epoch())
          .count());
  const auto manifest_path = path_manager_->GetConfigPath() / "update_resume.json";
  auto manifest = updates::ConsumeRecoveryManifest(manifest_path, now_epoch);
  if (!manifest || manifest->sessions.empty()) return;
  LOG_INFO("Loaded {} session(s) from post-update recovery manifest (target={})",
           manifest->sessions.size(), manifest->target_version);
  ui_->startup_recovery_sessions = std::move(manifest->sessions);
  ui_->startup_recovery_deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(20);
}

void GuiApplication::TickUpdateRecovery() {
  if (!ui_) return;
  const auto now = std::chrono::steady_clock::now();

  // 1. Restore controller sessions saved right before local update restart.
  if (!ui_->startup_recovery_sessions.empty()) {
    if (now >= ui_->startup_recovery_deadline) {
      ui_->startup_recovery_sessions.clear();
    } else if (!reload_recent_connections_) {
      for (auto it = ui_->startup_recovery_sessions.begin();
           it != ui_->startup_recovery_sessions.end();) {
        if (FindRemoteSession(it->remote_id)) {
          it = ui_->startup_recovery_sessions.erase(it);
          continue;
        }
        if (!it->is_lan) {
          if (!signal_connected_) {
            ++it;
            continue;
          }
          ConnectFromUi(it->remote_id);
          it = ui_->startup_recovery_sessions.erase(it);
        } else {
          if (!LanAvailable() || (lan_connecting_ && !lan_connecting_->closing)) {
            ++it;
            continue;
          }
          std::string saved_pw;
          bool auto_paired = false;
          for (const auto& [_, recent] : recent_connections_) {
            if (recent.remote_id == it->remote_id ||
                (!it->lan_device_id.empty() &&
                 recent.lan.device_id == it->lan_device_id)) {
              if (recent.remember_password) saved_pw = recent.password;
              auto_paired = recent.auto_paired;
              break;
            }
          }
          if (!saved_pw.empty() || auto_paired) {
            ConnectLan(it->lan_address, it->lan_port, saved_pw,
                       !saved_pw.empty(), it->lan_device_id);
          } else {
            ui_->main->invoke_request_lan_connection(
                UiText(lan::FormatEndpoint(it->lan_address, it->lan_port)),
                UiText(it->lan_device_id), true);
          }
          it = ui_->startup_recovery_sessions.erase(it);
        }
      }
    }
  }

  // 2. Reconnect to remote hosts that announced an update restart.
  if (ui_->host_reconnects.Size() > 0) {
    std::vector<std::string> established;
    {
      std::shared_lock lock(remote_sessions_mutex_);
      for (const auto& [id, props] : remote_sessions_) {
        if (props && !props->closing_ && props->connection_established_) {
          established.push_back(id);
        }
      }
    }
    for (const auto& id : established) ui_->host_reconnects.Cancel(id);

    const auto due = ui_->host_reconnects.PollDue(now);
    for (const auto& entry : due) {
      if (auto existing = FindRemoteSession(entry.session.remote_id);
          existing && !existing->closing_) {
        continue;
      }
      if (!entry.session.is_lan) {
        if (!signal_connected_) continue;
        LOG_INFO("Auto-reconnecting cloud session {} after host restart (attempt {})",
                 entry.session.remote_id, entry.attempts);
        ConnectTo(entry.session.remote_id, entry.saved_password.c_str(),
                  entry.session.remember_password);
        SampleSessionDisplayRefresh(entry.session.remote_id);
      } else {
        if (!LanAvailable() || (lan_connecting_ && !lan_connecting_->closing)) {
          continue;
        }
        LOG_INFO("Auto-reconnecting LAN session {} after host restart (attempt {})",
                 entry.session.remote_id, entry.attempts);
        ConnectLan(entry.session.lan_address, entry.session.lan_port,
                   entry.saved_password, entry.session.remember_password,
                   entry.session.lan_device_id);
      }
    }
  }
}
#endif

}  // namespace crossdesk
