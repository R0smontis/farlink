#include "crossdesk_ui.h"
#include "features/gallery/gallery_window_state.h"
#include "ui/ui_localization.h"

#include <slint-platform.h>

#include <algorithm>
#include <cassert>
#include <charconv>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {

// Set the CROSSDESK_*_UI_SNAPSHOT variables while using Slint's software
// renderer to export deterministic active and inactive visual-check images.
bool WriteWindowSnapshot(const slint::Window &window, const char *path) {
  const auto snapshot = window.take_snapshot();
  if (!snapshot) {
    return false;
  }

  std::ofstream output(path, std::ios::binary);
  output << "P6\n"
         << snapshot->width() << ' ' << snapshot->height() << "\n255\n";
  for (const auto &pixel : *snapshot) {
    output.put(static_cast<char>(pixel.r));
    output.put(static_cast<char>(pixel.g));
    output.put(static_cast<char>(pixel.b));
  }
  return output.good();
}

// The recent-card presence dot and label use WorkbenchStyle.success (#18835a)
// only when C++ has confirmed the device online. The first card's badge sits
// near (34..72, 309..329) at the minimum window size; map those logical bounds
// through the actual snapshot size so native display scaling cannot skew them.
bool RecentBadgeShowsOnline(slint::Window &window) {
  const auto snapshot = window.take_snapshot();
  const auto logical = window.size();
  if (!snapshot || logical.width <= 0 || logical.height <= 0) {
    return false;
  }
  const float scale_x =
      static_cast<float>(snapshot->width()) / logical.width;
  const float scale_y =
      static_cast<float>(snapshot->height()) / logical.height;
  const int snapshot_width = static_cast<int>(snapshot->width());
  const int snapshot_height = static_cast<int>(snapshot->height());
  // In SplitHome vertical DeviceListView, the first row sits at y=114..178
  // and its online badge sits right of the thumbnail/name near x=310..520.
  const int left = std::max(0, static_cast<int>(300.0f * scale_x));
  const int right = std::min(snapshot_width, static_cast<int>(540.0f * scale_x));
  const int top = std::max(0, static_cast<int>(116.0f * scale_y));
  const int bottom =
      std::min(snapshot_height, static_cast<int>(160.0f * scale_y));
  const auto *pixels = snapshot->begin();
  for (int y = top; y < bottom; ++y) {
    for (int x = left; x < right; ++x) {
      const auto &pixel = pixels[y * snapshot_width + x];
      // Success green dominates both other channels; muted and offline
      // surfaces do not, even after native color management.
      if (pixel.g > 80 && pixel.g > pixel.r + 40 &&
          pixel.g > pixel.b + 20) {
        return true;
      }
    }
  }
  return false;
}

struct CaptureOptions {
  bool enabled = false;
  std::string page;
  int language = 0;
  std::string snapshot_path;
  std::string demo_assets_path;
};

// Compatibility entry point for the former application-level debug capture
// mode. CROSSDESK_UI_CAPTURE keeps the interactive workflow, while
// CROSSDESK_UI_CAPTURE_SNAPSHOT writes a deterministic PPM and exits so every
// page can be exercised in automation. The legacy /tmp overrides still win.
std::string ReadFirstLine(const char *path) {
  std::ifstream input(path);
  std::string value;
  std::getline(input, value);
  return value;
}

CaptureOptions LoadCaptureOptions() {
  CaptureOptions options;
  if (const char *capture = std::getenv("CROSSDESK_UI_CAPTURE")) {
    options.enabled = std::string_view(capture) != "0";
  }
  if (!options.enabled) {
    return options;
  }

  if (const char *page = std::getenv("CROSSDESK_UI_CAPTURE_PAGE")) {
    options.page = page;
  }
  if (const std::string page_override =
          ReadFirstLine("/tmp/crossdesk-ui-capture-page");
      !page_override.empty()) {
    options.page = page_override;
  }

  std::string language_value =
      ReadFirstLine("/tmp/crossdesk-ui-capture-language");
  if (language_value.empty()) {
    if (const char *language =
            std::getenv("CROSSDESK_UI_CAPTURE_LANGUAGE")) {
      language_value = language;
    }
  }
  if (!language_value.empty()) {
    int language = 0;
    const auto [end, error] = std::from_chars(
        language_value.data(), language_value.data() + language_value.size(),
        language);
    if (error == std::errc{} &&
        end == language_value.data() + language_value.size()) {
      options.language =
          crossdesk::localization::detail::ClampLanguageIndex(language);
    }
  }
  if (const char *snapshot =
          std::getenv("CROSSDESK_UI_CAPTURE_SNAPSHOT")) {
    options.snapshot_path = snapshot;
  }
  if (const char *assets = std::getenv("CROSSDESK_UI_CAPTURE_DEMO_ASSETS")) {
    options.demo_assets_path = assets;
  }
  return options;
}

// Opt-in documentation data, separate from the smoke test's baseline state.
// The images are public page captures, never a user's cached remote desktops.
bool ConfigureDocumentationDemo(
    const slint::ComponentHandle<crossdesk::ui::MainWindow> &window,
    const CaptureOptions &options) {
  if (options.demo_assets_path.empty()) {
    return true;
  }
  struct DemoDevice {
    const char *id;
    const char *name;
    const char *thumbnail;
  };
  const DemoDevice devices[] = {
      {"987654321", "Dev Workstation", "fixtures/source.png"},
      {"246813579", "Office PC", "fixtures/website.png"},
      {"135792468", "Home Laptop", "web-client.png"},
      {"864209753", "Studio Mac", "fixtures/source.png"},
      {"753198642", "Build Server", "fixtures/website.png"},
      {"642087531", "Test Device", "web-client.png"},
  };
  std::vector<crossdesk::ui::RecentConnection> connections;
  for (const auto &device : devices) {
    if (connections.size() == 3 && options.page != "main-recent-overflow" &&
        options.page != "main-recent-scrolled") {
      break;
    }
    const std::string path = options.demo_assets_path + "/" + device.thumbnail;
    const auto thumbnail =
        slint::Image::load_from_path(slint::SharedString(path.c_str()));
    if (thumbnail.size().width == 0 || thumbnail.size().height == 0) {
      std::cerr << "Missing documentation thumbnail: " << path << '\n';
      return false;
    }
    crossdesk::ui::RecentConnection connection{};
    connection.remote_id = device.id;
    connection.display_name = device.name;
    connection.host_name = device.name;
    connection.online = true;
    connection.presence_known = true;
    connection.thumbnail = thumbnail;
    connection.has_thumbnail = true;
    connections.emplace_back(std::move(connection));
  }
  window->set_recent_connections(
      std::make_shared<slint::VectorModel<crossdesk::ui::RecentConnection>>(
          std::move(connections)));
  window->set_signal_connected(true);
#if defined(_WIN32) || defined(__APPLE__) || defined(__linux__)
  window->set_privacy_setting_available(true);
#endif
  if (options.page == "about") {
    window->set_current_version("v1.5.2");
  }
  return true;
}

bool HasNonEmptyEnvironmentVariable(const char *name) {
  const char *value = std::getenv(name);
  return value != nullptr && value[0] != '\0';
}

void ResetMainCaptureState(
    const slint::ComponentHandle<crossdesk::ui::MainWindow> &window) {
  window->set_settings_open(false);
  window->set_self_host_settings_open(false);
  window->set_about_open(false);
  window->set_reset_password_open(false);
  window->set_reset_password_invalid(false);
  window->set_new_password_input("");
  window->set_alias_open(false);
  window->set_alias_input("");
  window->set_delete_open(false);
  window->set_offline_warning("");
  window->set_connection_dialog_open(false);
  window->set_connection_status_text("");
  window->set_connection_pending(false);
  window->set_connection_password_required(false);
  window->set_connection_validating(false);
  window->set_permission_dialog_open(false);
  window->set_screen_recording_granted(true);
  window->set_accessibility_granted(true);
  window->set_wayland_notice_open(false);
  window->set_settings_session_active(false);
  window->set_portable_service_settings_visible(false);
  window->set_portable_service_dialog_open(false);
  window->set_portable_service_suppressed_notice_open(false);
}

void ConfigureMainCapturePage(
    const slint::ComponentHandle<crossdesk::ui::MainWindow> &window,
    const CaptureOptions &options) {
  const int language = crossdesk::ui_localization::ApplyMainWindowStrings(
      window, options.language);
  crossdesk::ui_localization::ApplyStreamWindowStrings(window, language);
  window->set_language_index(language);
  ResetMainCaptureState(window);

#if _WIN32
  window->set_custom_titlebar(true);
  window->set_wayland_titlebar(false);
#if CROSSDESK_PORTABLE
  window->set_portable_service_settings_visible(true);
#endif
#elif defined(__linux__)
  const bool has_x11 = HasNonEmptyEnvironmentVariable("DISPLAY");
  const bool use_xwayland =
      has_x11 && HasNonEmptyEnvironmentVariable("WAYLAND_DISPLAY");
  window->set_custom_titlebar(has_x11);
  window->set_wayland_titlebar(use_xwayland);
#else
  window->set_custom_titlebar(false);
  window->set_wayland_titlebar(false);
#endif

  if (options.page == "settings" || options.page == "settings-scroll-hover" ||
      options.page == "settings-scrolled" || options.page == "settings-scroll-drag") {
    window->set_settings_open(true);
  } else if (options.page == "settings-deskhub" ||
             options.page == "settings-deskhub-error") {
    window->set_settings_open(true);
    window->set_settings_tab(1);
    if (options.page == "settings-deskhub-error") {
      window->set_gallery_settings_error(
          window->global<crossdesk::ui::GalleryStrings>().invoke_tr(
              "无法保存设置，请重试。", "Unable to save settings. Please try again.",
              "Не удалось сохранить настройки. Повторите попытку."));
    }
  } else if (options.page == "self-hosted") {
    window->set_settings_open(true);
    window->set_self_host_settings_open(true);
  } else if (options.page == "about") {
    window->set_about_open(true);
  } else if (options.page == "reset-password") {
    window->set_reset_password_open(true);
  } else if (options.page == "reset-password-invalid") {
    window->set_reset_password_open(true);
    window->set_reset_password_invalid(true);
    window->set_new_password_input("123");
  } else if (options.page == "alias") {
    window->set_alias_input("Office workstation");
    window->set_alias_open(true);
  } else if (options.page == "delete") {
    window->set_delete_open(true);
  } else if (options.page == "offline") {
    window->set_offline_warning(crossdesk::ui_localization::Text(
        crossdesk::localization::device_offline[language]));
  } else if (options.page == "connection") {
    window->set_connection_status_text(crossdesk::ui_localization::Text(
        crossdesk::localization::p2p_connecting[language]));
    window->set_connection_pending(true);
    window->set_connection_dialog_open(true);
  } else if (options.page == "connection-password") {
    window->set_connection_status_text(crossdesk::ui_localization::Text(
        crossdesk::localization::reinput_password[language]));
    window->set_connection_password_required(true);
    window->set_connection_dialog_open(true);
  } else if (options.page == "connection-failed") {
    // Production failure view: no password input, exactly Retry and Cancel.
    window->set_connection_status_text(crossdesk::ui_localization::Text(
        crossdesk::localization::p2p_failed[language]));
    window->set_connection_pending(false);
    window->set_connection_password_required(false);
    window->set_connection_validating(false);
    window->set_connection_dialog_open(true);
  } else if (options.page == "service") {
    window->set_portable_service_settings_visible(true);
    window->set_portable_service_dialog_open(true);
  } else if (options.page == "service-notice") {
    window->set_portable_service_settings_visible(true);
    window->set_portable_service_suppressed_notice_open(true);
  } else if (options.page == "permission") {
    window->set_permission_dialog_open(true);
    window->set_screen_recording_granted(false);
    window->set_accessibility_granted(false);
  } else if (options.page == "wayland-notice") {
    window->set_wayland_notice_open(true);
  }
}

slint::Image CreateStreamPreviewImage() {
  constexpr int preview_width = 640;
  constexpr int preview_height = 360;
  slint::SharedPixelBuffer<slint::Rgb8Pixel> pixels(preview_width,
                                                    preview_height);
  auto *data = reinterpret_cast<uint8_t *>(pixels.begin());
  for (int y = 0; y < preview_height; ++y) {
    for (int x = 0; x < preview_width; ++x) {
      const bool border = x < 8 || y < 8 || x >= preview_width - 8 ||
                          y >= preview_height - 8;
      const size_t offset = (static_cast<size_t>(y) * preview_width + x) * 3;
      data[offset] =
          border ? 240 : static_cast<uint8_t>(35 + 150 * x / preview_width);
      data[offset + 1] =
          border ? 70 : static_cast<uint8_t>(35 + 150 * y / preview_height);
      data[offset + 2] = border ? 70 : 90;
    }
  }
  return slint::Image(std::move(pixels));
}

void ConfigureStreamCapturePage(
    const slint::ComponentHandle<crossdesk::ui::StreamWindow> &stream,
    int language) {
  language = crossdesk::ui_localization::ApplyStreamWindowStrings(
      stream, language);
#if defined(__linux__)
  stream->set_custom_titlebar(
      HasNonEmptyEnvironmentVariable("DISPLAY") &&
      HasNonEmptyEnvironmentVariable("WAYLAND_DISPLAY"));
#else
  stream->set_custom_titlebar(false);
#endif
  stream->set_native_video_enabled(false);
  stream->set_window_maximized(false);
  stream->set_fullscreen_enabled(false);
  stream->set_stats_visible(false);
  stream->set_file_transfer_visible(false);
  stream->set_receiving_text("");
  stream->set_status_text("");

  stream->set_session_title("Mac (589173341)");
  stream->set_displays(
      std::make_shared<slint::VectorModel<slint::SharedString>>(
          std::vector{slint::SharedString("Display 1")}));
  stream->set_frame(CreateStreamPreviewImage());
  stream->set_has_frame(true);
  const float height = stream->get_custom_titlebar() ? 752.0f : 720.0f;
  stream->window().set_size(
      slint::LogicalSize(slint::Size<float>{1280.0f, height}));
}

void ConfigureServerCapturePage(
    const slint::ComponentHandle<crossdesk::ui::ServerWindow> &server,
    int language) {
  language = crossdesk::localization::detail::ClampLanguageIndex(language);
  crossdesk::ui::ControllerEntry controller;
  controller.remote_id = "589173341";
  controller.display_name = "Mac";
  server->set_controllers(
      std::make_shared<slint::VectorModel<crossdesk::ui::ControllerEntry>>(
          std::vector{controller}));
  crossdesk::ui_localization::ApplyServerStrings(server, language);
  server->set_file_transfer_visible(false);
  server->set_sending_file(false);
  server->window().set_size(slint::LogicalSize(
      slint::Size<float>{225.0f, server->get_content_height()}));
}

int RunCaptureMode(
    const CaptureOptions &options,
    slint::ComponentHandle<crossdesk::ui::MainWindow> &window,
    slint::ComponentHandle<crossdesk::ui::StreamWindow> &stream,
    slint::ComponentHandle<crossdesk::ui::ServerWindow> &server) {
  window->on_format_remote_id([](slint::SharedString id) { return id; });
  ConfigureMainCapturePage(window, options);
  if (!ConfigureDocumentationDemo(window, options)) {
    return 8;
  }
  // Preview DeskHub with the same demo images, without opening any sessions.
  if (options.page.starts_with("gallery")) {
    window->set_gallery_mode(true);
    std::vector<crossdesk::ui::GalleryTile> tiles;
    const auto recent = window->get_recent_connections();
    for (size_t index = 0; index < recent->row_count(); ++index) {
      const auto device = recent->row_data(index).value();
      crossdesk::ui::GalleryTile tile{};
      tile.id = device.remote_id;
      tile.name = device.display_name;
      tile.online = tile.presence_known = tile.connected = true;
      tile.has_frame = device.has_thumbnail;
      tile.frame = device.thumbnail;
      tile.selected = options.page == "gallery-batch";
      tiles.push_back(tile);
    }
    window->set_gallery_tiles(
        std::make_shared<slint::VectorModel<crossdesk::ui::GalleryTile>>(tiles));
    window->set_gallery_count(static_cast<int>(tiles.size()));
    window->set_gallery_connected(static_cast<int>(tiles.size()));
    window->set_gallery_groups(
        std::make_shared<slint::VectorModel<slint::SharedString>>(
            std::vector{window->global<crossdesk::ui::GalleryStrings>().invoke_tr(
                "全部设备", "All devices", "Все устройства")}));
    window->set_gallery_batch(options.page == "gallery-batch");
    window->set_gallery_selected(options.page == "gallery-batch"
                                    ? static_cast<int>(tiles.size()) : 0);
    window->set_gallery_adding(options.page == "gallery-add");
    if (options.page == "gallery-focus" && !tiles.empty())
      window->set_gallery_focused(tiles.front());
    // A 960 x 720 preview includes the native 22px macOS titlebar.
    const float client_height =
#if defined(__APPLE__)
        698.0f;
#else
        720.0f;
#endif
    window->window().set_size(
        slint::LogicalSize(slint::Size<float>{960.0f, client_height}));
  }
  // Workbench states use the same rendered components and demo-only data.
  if (options.page == "main-lan") {
    auto device = window->get_recent_connections()->row_data(0).value_or(
        crossdesk::ui::RecentConnection{});
    device.lan = true;
    device.display_name = "Workstation";
    device.platform = "windows";
    device.endpoint = "192.0.2.40:52888";
    window->set_ip_direct_enabled(true);
    window->set_lan_mode(true);
    window->set_recent_connections(
        std::make_shared<slint::VectorModel<crossdesk::ui::RecentConnection>>(
            std::vector{std::move(device)}));
  } else if (options.page == "main-empty" || options.page == "main-empty-group") {
    window->set_recent_connections(
        std::make_shared<slint::VectorModel<crossdesk::ui::RecentConnection>>());
    window->set_recent_group_index(options.page == "main-empty-group" ? 1 : 0);
  } else if (options.page == "main-error") {
    window->set_remote_id_input("123");
    window->set_connection_input_error(
        window->global<crossdesk::ui::GalleryStrings>().invoke_tr(
            "请输入完整的 9 位设备 ID", "Enter a complete 9-digit device ID",
            "Введите полный ID устройства из 9 цифр"));
  } else if (options.page == "main-offline") {
    window->set_signal_connected(false);
    window->set_password_visible(false);
    const auto connections = window->get_recent_connections();
    for (size_t index = 0; index < connections->row_count(); ++index) {
      auto device = connections->row_data(index).value();
      device.online = false;
      device.presence_known = true;
      connections->set_row_data(index, device);
    }
  }
  stream->hide();
  server->hide();

  slint::Window *capture_window = &window->window();
  const bool capture_stream = options.page == "stream" ||
      options.page == "stream-video-settings" ||
      options.page == "stream-overlay";
  if (capture_stream) {
    ConfigureStreamCapturePage(stream, options.language);
    if (!options.demo_assets_path.empty()) {
      // Reuse a public page capture as an explicitly illustrative remote frame.
      const auto frame = slint::Image::load_from_path(slint::SharedString(
          (options.demo_assets_path + "/fixtures/website.png").c_str()));
      if (frame.size().width == 0 || frame.size().height == 0) {
        return 8;
      }
      stream->set_frame(frame);
      stream->set_session_title("Office PC (246813579)");
      stream->set_privacy_can_toggle(true);
      stream->set_privacy_off(true);
      stream->window().set_size(
          slint::LogicalSize(slint::Size<float>{960.0f, 600.0f}));
    }
    if (options.page == "stream-video-settings") {
      stream->set_video_settings_enabled(true);
    }
    if (options.page == "stream-overlay") {
      // Deterministic overlay fixture for visual checks and move/resize
      // coverage; no peer or host setting is involved.
      stream->set_stats_visible(true);
      stream->set_overlay_editable(true);
      stream->set_cursor_mode_supported(true);
      stream->set_cursor_mode_index(2);
      stream->set_network_overlay_text("60 fps\n18 ms");
    }
    window->hide();
    stream->show();
    capture_window = &stream->window();
  } else if (options.page == "server") {
    ConfigureServerCapturePage(server, options.language);
    window->hide();
    server->show();
    capture_window = &server->window();
  } else {
    window->show();
  }

  if (!options.snapshot_path.empty()) {
    // Let the native backend apply its window size and display scale before
    // taking the snapshot; capturing immediately after show() can yield 1x.
    bool snapshot_written = false;
    slint::Timer snapshot_timer;
    slint::Timer capture_settle_timer;
    slint::Timer pointer_move_timer;
    snapshot_timer.start(slint::TimerMode::SingleShot,
                         std::chrono::milliseconds(250), [&] {
      if (options.page == "main-device-tooltip" ||
          options.page == "main-device-tooltip-moved" ||
          options.page == "main-device-tooltip-edge" ||
          options.page == "main-device-tooltip-exit") {
        const float titlebar = window->get_minimum_window_height() - 472.0f;
        window->window().dispatch_pointer_move_event(
            slint::LogicalPosition(slint::Point<float>{90.0f, titlebar + 330.0f}));
        if (options.page != "main-device-tooltip") {
          // A second event in the same card verifies hover movement without
          // pressing the mouse or relying on another enter/leave event.
          pointer_move_timer.start(slint::TimerMode::SingleShot,
                                   std::chrono::milliseconds(50), [&, titlebar] {
            const bool edge = options.page == "main-device-tooltip-edge";
            const bool leave = options.page == "main-device-tooltip-exit";
            window->window().dispatch_pointer_move_event(slint::LogicalPosition(
                slint::Point<float>{leave ? 2.0f : edge ? window->get_minimum_window_width() - 40.0f : 170.0f,
                    leave ? 2.0f : titlebar + 340.0f}));
          });
        }
      } else if (options.page == "stream-video-settings" || options.page == "stream-overlay") {
        const auto width = stream->get_video_area_width();
        stream->invoke_toggle_control_center_at(width);
        stream->window().dispatch_pointer_move_event(slint::LogicalPosition(
            {width - 120, stream->get_video_area_top() + (options.page == "stream-overlay" ? 203 : 91)}));
      } else if (options.page == "settings-scroll-hover" ||
                 options.page == "settings-scrolled" ||
                 options.page == "settings-scroll-drag") {
        const float dialog_x = (window->get_minimum_window_width() - 400.0f) / 2;
        const float dialog_y = (window->get_minimum_window_height() - 446.0f) / 2;
        const auto scrollbar_position = slint::LogicalPosition(
            slint::Point<float>{dialog_x + 389.0f, dialog_y + 150.0f});
        if (options.page == "settings-scrolled") {
          window->window().dispatch_pointer_scroll_event(
              slint::LogicalPosition(slint::Point<float>{320.0f, 260.0f}),
              0.0f, -2000.0f);
        }
        window->window().dispatch_pointer_move_event(scrollbar_position);
        if (options.page == "settings-scroll-drag") {
          window->window().dispatch_pointer_press_event(
              scrollbar_position, slint::PointerEventButton::Left);
          const auto drag_end = slint::LogicalPosition(
              slint::Point<float>{dialog_x + 389.0f, dialog_y + 340.0f});
          window->window().dispatch_pointer_move_event(drag_end);
          window->window().dispatch_pointer_release_event(
              drag_end, slint::PointerEventButton::Left);
        }
      } else if (options.page == "main-recent-scrolled") {
        window->window().dispatch_pointer_scroll_event(
            slint::LogicalPosition(slint::Point<float>{
                400.0f, window->get_minimum_window_height() - 472.0f + 360.0f}),
            -400.0f, 0.0f);
        window->window().dispatch_pointer_move_event(
            slint::LogicalPosition(slint::Point<float>{2.0f, 2.0f}));
      } else if (options.page == "main-menu") {
        const auto menu_position = slint::LogicalPosition(
            slint::Point<float>{window->get_minimum_window_width() - 38.0f,
                window->get_minimum_window_height() - 472.0f + 20.0f});
        window->window().dispatch_pointer_press_event(
            menu_position, slint::PointerEventButton::Left);
        window->window().dispatch_pointer_release_event(
            menu_position, slint::PointerEventButton::Left);
        window->window().dispatch_pointer_move_event(
            slint::LogicalPosition(slint::Point<float>{2.0f, 2.0f}));
      } else if (options.page == "main-copy-tooltip" ||
                 options.page == "main-password-tooltip") {
        const bool copy = options.page == "main-copy-tooltip";
        window->window().dispatch_pointer_move_event(slint::LogicalPosition(
            slint::Point<float>{window->get_minimum_window_width() / 2 - (copy ? 48.0f : 42.0f),
                window->get_minimum_window_height() - 472.0f +
                    (copy ? 150.0f : 216.0f)}));
      } else if (options.page == "main-copy-released" ||
                 options.page == "main-copy-released-outside" ||
                 options.page == "main-keyboard-tab") {
        const auto copy_position = slint::LogicalPosition(slint::Point<float>{
            window->get_minimum_window_width() / 2 - 48.0f,
            window->get_minimum_window_height() - 472.0f + 150.0f});
        window->window().dispatch_pointer_move_event(copy_position);
        window->window().dispatch_pointer_press_event(
            copy_position, slint::PointerEventButton::Left);
        window->window().dispatch_pointer_release_event(
            copy_position, slint::PointerEventButton::Left);
        if (options.page != "main-copy-released") {
          window->window().dispatch_pointer_move_event(
              slint::LogicalPosition(slint::Point<float>{2.0f, 2.0f}));
        }
        if (options.page == "main-keyboard-tab") {
          // Traverse the remote ID input and focus the Connect button.
          for (int index = 0; index < 2; ++index) {
            window->window().dispatch_key_press_event("\t");
            window->window().dispatch_key_release_event("\t");
          }
        }
      }
      // Let settings scroll animations settle as well as hover/focus feedback.
      capture_settle_timer.start(slint::TimerMode::SingleShot,
                                std::chrono::milliseconds(
                                    options.page.rfind("settings", 0) == 0 ? 350 : 150), [&] {
        snapshot_written =
            WriteWindowSnapshot(*capture_window, options.snapshot_path.c_str());
        slint::quit_event_loop();
      });
    });
    slint::run_event_loop();
    return snapshot_written ? 0 : 7;
  }

  if (capture_stream || options.page == "server") {
    slint::run_event_loop();
  } else {
    window->run();
  }
  return 0;
}

// Sample the native window while the same restoration used by the application
// runs. A component-only screenshot used to miss the conflicting restore width.
bool VerifyMainWindowGeometry() {
  for (bool restore : {false, true}) {
    auto component = crossdesk::ui::MainWindow::create();
    auto &window = component->window();
    crossdesk::gallery::WindowState placement;
    const float width = component->get_minimum_window_width();
    const float height = component->get_minimum_window_height();
    if (width != 760.0f || height != 500.0f) return false;
    if (restore) {
      placement.BeginRestore();
      placement.PrepareForShow(window, false, slint::LogicalSize({width, height}),
                               std::nullopt);
    } else {
      // SplitHome is resizable (preferred 920x580, min 760x500); anchor at minimum size.
      window.set_size(slint::LogicalSize({width, height}));
    }
    window.show();
    bool stable = true;
    int samples = 0;
    slint::Timer timer;
    timer.start(slint::TimerMode::Repeated, std::chrono::milliseconds(16), [&] {
      const auto actual = window.size();
      const auto expected = placement.RestoreSize(
          false, window.scale_factor(), height, width);
      if (actual.width != expected.width || actual.height != expected.height) {
        std::cerr << "Startup geometry changed: restore=" << restore
                  << " sample=" << samples << " actual=" << actual.width
                  << 'x' << actual.height << " expected=" << expected.width
                  << 'x' << expected.height << '\n';
        stable = false;
      }
      if (placement.RestoringNormal()) {
        if (!placement.NormalSizeRestored(actual, expected))
          window.set_size(expected);
      } else if (placement.Restoring()) {
        // Match the application's fixed connection-window role. AppKit can
        // report a fixed-size window as zoomed even at its normal dimensions.
        placement.FinishRestore(false, actual, false, false);
      }
      if (++samples == 20) slint::quit_event_loop();
    });
    slint::run_event_loop();
    timer.stop();
    window.hide();
    if (!stable || placement.Restoring()) return false;
  }
  return true;
}

// Exercise hit targets after the workbench layout change, rather than calling
// callbacks directly: overlapping surfaces must not swallow these actions.
bool VerifyWorkbenchActions() {
  auto window = crossdesk::ui::MainWindow::create();
  const float width = window->get_minimum_window_width();
  window->window().set_size(
      slint::LogicalSize(slint::Size<float>{width, window->get_minimum_window_height()}));
  auto click = [&](float x, float y) {
    const auto position = slint::LogicalPosition(slint::Point<float>{x, y});
    window->window().dispatch_pointer_press_event(
        position, slint::PointerEventButton::Left);
    window->window().dispatch_pointer_release_event(
        position, slint::PointerEventButton::Left);
  };
  int copies = 0, visibility_changes = 0, refreshes = 0, connections = 0;
  bool gallery_opened = false;
  window->on_copy_local_id([&] { ++copies; return true; });
  window->on_toggle_password_visibility([&] { ++visibility_changes; });
  window->on_refresh_password([&] { ++refreshes; });
  window->on_open_gallery([&] { gallery_opened = true; });
  window->set_remote_id_input("987 654 321");
  window->on_connect_requested([&](slint::SharedString id) {
    if (id == "987 654 321") ++connections;
  });
  const float height = window->get_minimum_window_height();
  // Copy local ID via toolbar local-pill copy button, then open LocalIdentityPopover
  // via the key button and exercise visibility, refresh, and edit password actions.
  click(width - 136, 26);
  click(width - 106, 26);
  if (!window->get_local_info_open()) return false;
  click(width - 119, 217);
  click(width - 85, 217);
  click(width - 51, 217);
  if (copies != 1 || visibility_changes != 1 || refreshes != 1 ||
      !window->get_reset_password_open()) return false;
  window->set_reset_password_open(false);
  window->set_local_info_open(true);
  window->set_password_change_pending(true);
  click(width - 85, 217);
  click(width - 51, 217);
  if (refreshes != 1 || window->get_reset_password_open()) return false;
  window->set_local_info_open(false);
  // Quick Connect button in right pane (x=width-74, y=82).
  click(width - 74, 82);
  // Space activates the focused primary button; pending state blocks repeats.
  window->window().dispatch_key_press_event(" ");
  window->window().dispatch_key_release_event(" ");
  if (connections != 2) return false;
  window->set_connection_pending(true);
  click(width - 74, 82);
  if (connections != 2) return false;
  window->set_connection_pending(false);
  // Open Settings from sidebar bottom settings gear button (x=135, y=height-29).
  click(135, height - 29);
  if (!window->get_settings_open()) return false;
  // Both tabs must remain at the same position, including with a save error.
  const float settings_y = (height - 446.0f) / 2.0f;
  const float settings_tab_step =
      (std::min(400.0f, width - 40.0f) - 56.0f) / 3.0f;
  const auto settings_tab_x = [&](int index) {
    return width / 2 + (index - 1) * settings_tab_step;
  };
  click(settings_tab_x(1), settings_y + 76);
  if (window->get_settings_tab() != 1) return false;
  click(settings_tab_x(0), settings_y + 76);
  if (window->get_settings_tab() != 0) return false;
  click(settings_tab_x(1), settings_y + 76);
  window->set_gallery_settings_error("Unable to save settings. Please try again.");
  click(settings_tab_x(0), settings_y + 76);
  if (window->get_settings_tab() != 0) return false;
  window->set_gallery_settings_error("");
  window->set_settings_open(false);
  // DeskHub ("设备墙") sits directly in the SplitHome sidebar.
  click(100, window->get_ip_direct_enabled() ? 218 : 181);
  if (!gallery_opened) return false;
  crossdesk::ui::RecentConnection device{};
  device.remote_id = "987654321";
  device.display_name = "Workstation";
  device.online = true;
  window->set_recent_connections(
      std::make_shared<slint::VectorModel<crossdesk::ui::RecentConnection>>(
          std::vector{device}));
  bool recent_connected = false;
  window->on_recent_connect([&](slint::SharedString id) {
    recent_connected = id == "987654321";
  });
  click(340, 146);
  if (!recent_connected) return false;
  bool password_submitted = false, cancelled = false;
  const std::string long_password = " passphrase! " + std::string(51, 'Z');
  window->on_connection_submit_password([&](slint::SharedString value, bool) {
    password_submitted = std::string_view(value) == long_password;
  });
  window->on_connection_cancel([&] { cancelled = true; });
  window->set_connection_password(slint::SharedString(long_password));
  window->set_connection_password_required(true);
  window->set_connection_dialog_open(true);
  const float prompt_pw_btn_y = height / 2.0f + 82.0f;
  click(width / 2 + 62, prompt_pw_btn_y);
  click(width / 2 - 62, prompt_pw_btn_y);
  if (!password_submitted || !cancelled) return false;
  window->set_connection_dialog_open(false);

  // Generic failures show ConnectErrorAlertView (probable causes + Retry & Cancel).
  bool retried = false;
  window->on_connection_retry([&] { retried = true; });
  window->set_connection_password("");
  window->set_connection_password_required(false);
  window->set_connection_pending(false);
  window->set_connection_validating(false);
  window->set_connection_status_text("Connection failed");
  window->set_connection_dialog_open(true);
  if (!window->get_connection_failed()) {
    std::cerr << "Failure dialog state was not classified as a failure\n";
    return false;
  }
  const float prompt_fail_btn_y = height / 2.0f + 98.0f;
  click(width / 2 + 62, prompt_fail_btn_y);
  if (!retried) {
    std::cerr << "Failure Retry button did not invoke its callback\n";
    return false;
  }
  window->set_connection_retrying(true);
  retried = false;
  cancelled = false;
  click(width / 2 + 62, prompt_fail_btn_y);
  click(width / 2 - 62, prompt_fail_btn_y);
  if (retried || !cancelled) {
    std::cerr << "Failure Retry must be disabled during teardown; Cancel must work\n";
    return false;
  }
  window->set_connection_retrying(false);
  window->set_connection_retry_after(1);
  retried = false;
  click(width / 2 + 62, prompt_fail_btn_y);
  if (retried) {
    std::cerr << "Failure Retry must stay disabled during the auth cooldown\n";
    return false;
  }
  window->set_connection_retry_after(0);
  window->set_connection_dialog_open(false);

  int lan_attempts = 0;
  bool same_credential = true;
  window->on_lan_connect([&](auto, auto, slint::SharedString password, bool remember, auto) {
    ++lan_attempts;
    same_credential &= std::string_view(password) == long_password && !remember;
  });
  window->invoke_request_lan_connection_credential("192.0.2.1:52888", slint::SharedString(long_password), "");
  window->set_lan_message("AuthenticationRateLimited");
  window->set_lan_retry_after(1);
  click(width / 2 + 62, prompt_fail_btn_y);
  if (!window->get_lan_failed() || lan_attempts != 1) {
    std::cerr << "LAN throttling must keep the failure dialog open until the cooldown expires\n";
    return false;
  }
  window->set_lan_retry_after(0);
  click(width / 2 + 62, prompt_fail_btn_y);
  if (lan_attempts != 2 || !same_credential) {
    std::cerr << "LAN retry must reuse the submitted credential and its remember choice\n";
    return false;
  }
  window->set_lan_message("InvalidCredentials");
  if (window->get_lan_failed() || !window->get_lan_access_password().empty()) {
    std::cerr << "A rejected LAN password must reopen authentication with an empty field\n";
    return false;
  }
  click(width / 2 - 62, prompt_pw_btn_y);
  if (window->get_lan_open()) return false;

  // Rounded frames must preserve editor focus, text bindings and Enter actions.
  auto type = [&](std::string_view text) {
    for (char character : text) {
      const slint::SharedString key(std::string(1, character).c_str());
      window->window().dispatch_key_press_event(key);
      window->window().dispatch_key_release_event(key);
    }
  };
  bool renamed = false;
  window->on_recent_edit_alias([&](slint::SharedString, slint::SharedString name) {
    renamed = name == "Office";
  });
  window->set_alias_input("");
  window->set_alias_open(true);
  click(width / 2, height / 2.0f);
  type("Office\n");
  if (!renamed || window->get_alias_open()) {
    std::cerr << "Alias editor did not accept the typed name; text="
              << std::string(window->get_alias_input()) << '\n';
    return false;
  }

  bool added = false;
  window->on_gallery_add_device([&](slint::SharedString id,
      slint::SharedString password, slint::SharedString group, bool) {
    added = id == "123456789" && password == "123456" && group == "Lab";
    return added;
  });
  window->set_gallery_mode(true);
  window->window().set_size(slint::LogicalSize(slint::Size<float>{width, 448.0f}));
  window->set_gallery_adding(true);
  click(width / 2, 142);
  type("123456789\n123456\nLab\n");
  if (!added || window->get_gallery_adding()) {
    std::cerr << "Add-device editors did not retain Enter focus traversal\n";
    return false;
  }
  return true;
}

bool VerifySystemShortcutMenu() {
  auto stream = crossdesk::ui::StreamWindow::create();
  stream->window().set_size(slint::LogicalSize(slint::Size<float>{1280, 720}));
  stream->show();
  std::vector<std::string> commands;
  stream->on_send_shortcut([&](slint::SharedString command) { commands.emplace_back(command); });
  const auto settle = [] {
    for (int i = 0; i < 20; ++i) {
      std::this_thread::sleep_for(std::chrono::milliseconds(16));
      slint::platform::update_timers_and_animations();
    }
  };
  const auto click = [&](float x, float y) {
    const slint::LogicalPosition point({x, stream->get_video_area_top() + y});
    stream->window().dispatch_pointer_move_event(point);
    stream->window().dispatch_pointer_press_event(point, slint::PointerEventButton::Left);
    stream->window().dispatch_pointer_release_event(point, slint::PointerEventButton::Left);
  };
  const auto open_peripherals = [&] {
    stream->invoke_toggle_control_center_at(1280);
    stream->window().dispatch_pointer_move_event(
        slint::LogicalPosition({1100, stream->get_video_area_top() + 203}));
    settle();
  };
  stream->set_keyboard_shortcut_row_visible(true);
  stream->set_secure_attention_supported(true);
  settle();
  open_peripherals();
  click(770, 301);
  if (commands != std::vector<std::string>{"Ctrl+Alt+Del"}) return false;
  open_peripherals();
  stream->set_keyboard_shortcut_row_visible(false);
  stream->set_secure_attention_supported(false);
  settle();
  if (stream->get_control_center_open()) return false;
  click(770, 329);
  if (commands.size() != 1) return false;
  stream->set_keyboard_shortcut_row_visible(true);
  stream->set_secure_attention_supported(true);
  settle();
  open_peripherals();
  click(770, 329);
  return commands == std::vector<std::string>{"Ctrl+Alt+Del", "Win+L"};
}

bool VerifyRemoteIdEditing() {
  auto window = crossdesk::ui::MainWindow::create();
  window->window().set_size(slint::LogicalSize(slint::Size<float>{
      window->get_minimum_window_width(), window->get_minimum_window_height()}));
  window->on_format_remote_id([](slint::SharedString text) { return text; });
  window->invoke_reset_remote_id();
  const auto key = [&](const slint::SharedString& text) {
    window->window().dispatch_key_press_event(text);
    window->window().dispatch_key_release_event(text);
  };
  const auto settle = [] {
    for (int i = 0; i < 10; ++i) {
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
      slint::platform::update_timers_and_animations();
    }
  };
  settle(); // Let the initial timer state settle before the first user edit.
  for (char digit : std::string("1234")) {
    key(slint::SharedString(std::string(1, digit)));
    settle(); // Separate edits must not leave the formatter repeating.
  }
  if (std::string(window->get_remote_id_input()) != "1234") return false;
  window->window().dispatch_key_press_event(slint::platform::key_codes::Control);
  key("a");
  window->window().dispatch_key_release_event(slint::platform::key_codes::Control);
  settle(); // Formatting must not repeatedly collapse the selection.
  key("5");
  settle();
  return std::string(window->get_remote_id_input()) == "5";
}

// A LAN-addressed row with a live session can still lose its confirmed
// presence. The badge must go from online to the subdued state, while the
// card's connect action stays available.
bool VerifyRecentPresenceTransition() {
  auto window = crossdesk::ui::MainWindow::create();
  const float width = window->get_minimum_window_width();
  window->window().set_size(slint::LogicalSize(
      slint::Size<float>{width, window->get_minimum_window_height()}));
  crossdesk::ui_localization::ApplyMainWindowStrings(window, 0);
  crossdesk::ui::RecentConnection connection{};
  connection.remote_id = "987654321";
  connection.display_name = "Workstation";
  connection.host_name = "workstation";
  connection.lan = true;
  connection.endpoint = "192.0.2.40:52888";
  connection.connected = true;
  connection.online = true;
  connection.presence_known = true;
  auto model = std::make_shared<
      slint::VectorModel<crossdesk::ui::RecentConnection>>(
      std::vector<crossdesk::ui::RecentConnection>{connection});
  window->set_recent_connections(model);
  window->show();
  const auto settle = [] {
    for (int i = 0; i < 12; ++i) {
      std::this_thread::sleep_for(std::chrono::milliseconds(4));
      slint::platform::update_timers_and_animations();
    }
  };
  settle();
  if (!RecentBadgeShowsOnline(window->window())) {
    std::cerr << "Confirmed recent presence must render the online badge\n";
    window->hide();
    return false;
  }

  // Keep LAN addressing and the connected session, but withdraw the fresh
  // confirmation; the badge must stop claiming online.
  auto row = model->row_data(0).value();
  row.online = false;
  row.presence_known = true;
  model->set_row_data(0, row);
  settle();
  if (RecentBadgeShowsOnline(window->window())) {
    std::cerr << "LAN and connected state alone must not render online\n";
    window->hide();
    return false;
  }

  // With no presence snapshot at all the badge must stay subdued and the
  // localized unknown label must render without breaking the card.
  row.presence_known = false;
  model->set_row_data(0, row);
  settle();
  if (RecentBadgeShowsOnline(window->window())) {
    std::cerr << "Unknown recent presence must not render online\n";
    window->hide();
    return false;
  }

  bool connect_requested = false;
  window->on_recent_connect([&](slint::SharedString id) {
    connect_requested = id == "987654321";
  });
  const auto point =
      slint::LogicalPosition(slint::Point<float>{340.0f, 146.0f});
  window->window().dispatch_pointer_press_event(point,
                                                slint::PointerEventButton::Left);
  window->window().dispatch_pointer_release_event(point,
                                                  slint::PointerEventButton::Left);
  settle();
  window->hide();
  if (!connect_requested) {
    std::cerr << "Unconfirmed recent cards must still open a connection\n";
    return false;
  }
  return true;
}

} // namespace

int main() {
  if (!VerifySystemShortcutMenu()) {
    std::cerr << "Shortcut menu must dispatch Windows shortcuts and hide for unsupported hosts\n";
    return 13;
  }
  if (!VerifyRemoteIdEditing()) {
    std::cerr << "Remote ID editor must preserve Ctrl+A selection after formatting\n";
    return 12;
  }
  const CaptureOptions capture_options = LoadCaptureOptions();
  if (!VerifyMainWindowGeometry()) {
    std::cerr << "Main window dimensions must stay stable through startup\n";
    return 11;
  }
  if (!VerifyWorkbenchActions()) {
    std::cerr << "Workbench controls must retain their pointer and keyboard actions\n";
    return 10;
  }
  if (!VerifyRecentPresenceTransition()) {
    std::cerr << "Recent presence must follow confirmed online state only\n";
    return 14;
  }
  auto window = crossdesk::ui::MainWindow::create();
  auto stream = crossdesk::ui::StreamWindow::create();
  auto server = crossdesk::ui::ServerWindow::create();
#if defined(_WIN32)
  stream->set_overlay_font_family("Consolas");
#endif
  window->set_local_id("123 456 789");
  window->set_local_password("123456");
  window->set_connection_dialog_open(true);
  window->set_connection_password_required(true);
  window->set_custom_titlebar(true);
  window->set_wayland_titlebar(true);
  window->set_settings_session_active(true);
  window->set_portable_service_settings_visible(true);
  assert(std::string(window->get_local_id()) == "123 456 789");
  assert(window->get_connection_dialog_open());
  assert(window->get_connection_password_required());
  assert(window->get_custom_titlebar());
  assert(window->get_wayland_titlebar());
  assert(window->get_settings_session_active());
  assert(window->get_portable_service_settings_visible());
  if (const char *snapshot_path =
          std::getenv("CROSSDESK_MAIN_UI_SNAPSHOT")) {
    window->show();
    const bool snapshot_written =
        WriteWindowSnapshot(window->window(), snapshot_path);
    window->hide();
    if (!snapshot_written) {
      return 2;
    }
  }
  if (const char *snapshot_path =
          std::getenv("CROSSDESK_MAIN_INACTIVE_UI_SNAPSHOT")) {
    window->set_window_active(false);
    window->show();
    const bool snapshot_written =
        WriteWindowSnapshot(window->window(), snapshot_path);
    window->hide();
    window->set_window_active(true);
    if (!snapshot_written) {
      return 3;
    }
  }
  window->set_settings_open(true);
  window->set_about_open(true);
  assert(window->get_settings_open());
  assert(window->get_about_open());
  if (const char *snapshot_path =
          std::getenv("CROSSDESK_SETTINGS_UI_SNAPSHOT")) {
    window->set_about_open(false);
    window->set_connection_dialog_open(false);
    window->show();
    const bool snapshot_written =
        WriteWindowSnapshot(window->window(), snapshot_path);
    window->hide();
    if (!snapshot_written) {
      return 6;
    }
    window->set_connection_dialog_open(true);
    window->set_about_open(true);
  }
  window->set_remote_id_input("987654321");
  window->invoke_reset_remote_id();
  assert(std::string(window->get_remote_id_input()).empty());

  std::vector<crossdesk::ui::RecentConnection> connections;
  crossdesk::ui::RecentConnection connection{};
  connection.remote_id = "987654321";
  connection.display_name = "Office PC";
  connection.host_name = "office-pc";
  connection.online = true;
  connections.emplace_back(std::move(connection));
  window->set_recent_connections(
      std::make_shared<slint::VectorModel<crossdesk::ui::RecentConnection>>(
          std::move(connections)));
  assert(window->get_recent_connections()->row_count() == 1);

  bool connect_requested = false;
  window->on_connect_requested([&](slint::SharedString remote_id) {
    connect_requested = std::string(remote_id) == "987654321";
  });
  window->invoke_connect_requested("987654321");
  assert(connect_requested);

  bool password_submitted = false;
  window->on_connection_submit_password(
      [&](slint::SharedString password, bool remember) {
        password_submitted = std::string(password) == "654321" && remember;
      });
  window->invoke_connection_submit_password("654321", true);
  assert(password_submitted);

  stream->set_session_title("Remote host (123456789)");
  stream->set_custom_titlebar(true);
  stream->set_native_video_enabled(true);
  stream->set_window_maximized(true);
  assert(stream->get_session_title() == "Remote host (123456789)");
  assert(stream->get_custom_titlebar());
  assert(stream->get_native_video_enabled());
  assert(stream->get_window_maximized());
  // Keep snapshots on the CPU-rendered UI path; the native Metal video view
  // is intentionally outside Slint's component snapshot.
  stream->set_native_video_enabled(false);
  if (const char *snapshot_path =
          std::getenv("CROSSDESK_STREAM_UI_SNAPSHOT")) {
    stream->set_window_maximized(false);
    stream->show();
    const bool snapshot_written =
        WriteWindowSnapshot(stream->window(), snapshot_path);
    stream->hide();
    stream->set_window_maximized(true);
    if (!snapshot_written) {
      return 4;
    }
  }
  if (const char *snapshot_path =
          std::getenv("CROSSDESK_STREAM_INACTIVE_UI_SNAPSHOT")) {
    stream->set_window_maximized(false);
    stream->set_window_active(false);
    stream->show();
    const bool snapshot_written =
        WriteWindowSnapshot(stream->window(), snapshot_path);
    stream->hide();
    stream->set_window_active(true);
    stream->set_window_maximized(true);
    if (!snapshot_written) {
      return 5;
    }
  }

  bool maximize_requested = false;
  stream->on_toggle_maximize_stream_window(
      [&] { maximize_requested = true; });
  stream->invoke_toggle_maximize_stream_window();
  assert(maximize_requested);

  bool keyboard_focus_changed = false;
  bool keyboard_input_received = false;
  stream->on_keyboard_focus_changed(
      [&](bool focused) { keyboard_focus_changed = focused; });
  stream->on_key_input(
      [&](slint::SharedString text, bool pressed, bool, bool, bool, bool) {
        keyboard_input_received = std::string(text) == "a" && pressed;
      });
  stream->window().set_size(
      slint::LogicalSize(slint::Size<float>{1280.0f, 720.0f}));
  stream->window().dispatch_pointer_press_event(
      slint::LogicalPosition(slint::Point<float>{640.0f, 360.0f}),
      slint::PointerEventButton::Left);
  stream->window().dispatch_pointer_release_event(
      slint::LogicalPosition(slint::Point<float>{640.0f, 360.0f}),
      slint::PointerEventButton::Left);
  stream->window().dispatch_key_press_event("a");
  assert(keyboard_focus_changed);
  assert(keyboard_input_received);

  stream->window().dispatch_key_release_event("a");

  // The modal owns keyboard and pointer input. Complete a gesture that was
  // already sent to the peer before showing it, then block new gestures.
  int remote_key_events = 0;
  int remote_pointer_presses = 0;
  int remote_pointer_releases = 0;
  int notice_dismissals = 0;
  stream->on_key_input(
      [&](slint::SharedString, bool, bool, bool, bool, bool) {
        ++remote_key_events;
      });
  stream->on_pointer_input(
      [&](slint::PointerEventButton, slint::PointerEventKind kind, float, float) {
        if (kind == slint::PointerEventKind::Down) ++remote_pointer_presses;
        if (kind == slint::PointerEventKind::Up) ++remote_pointer_releases;
      });
  stream->on_dismiss_privacy_unlock([&] {
    ++notice_dismissals;
    stream->set_privacy_unlock_visible(false);
  });
  const auto outside_notice =
      slint::LogicalPosition(slint::Point<float>{640.0f, 500.0f});
  stream->window().dispatch_pointer_press_event(
      outside_notice, slint::PointerEventButton::Left);
  stream->set_privacy_unlock_visible(true);
  stream->window().dispatch_pointer_release_event(
      outside_notice, slint::PointerEventButton::Left);
  if (remote_pointer_presses != 1 || remote_pointer_releases != 1) {
    std::cerr << "Showing a modal must finish an active remote gesture\n";
    return 9;
  }
  if (!stream->invoke_is_local_control_area(640.0f, 500.0f)) {
    std::cerr << "The privacy prompt must consume pointer input\n";
    return 9;
  }
  stream->window().dispatch_pointer_press_event(
      outside_notice, slint::PointerEventButton::Left);
  stream->window().dispatch_pointer_release_event(
      outside_notice, slint::PointerEventButton::Left);
  stream->window().dispatch_key_press_event("a");
  stream->window().dispatch_key_release_event("a");
  if (remote_pointer_presses != 1 || remote_pointer_releases != 1 ||
      remote_key_events != 0 || notice_dismissals != 0) {
    std::cerr << "Input must stay local while the privacy prompt is open\n";
    return 9;
  }
  stream->window().dispatch_key_press_event("\x1b");
  stream->window().dispatch_key_release_event("\x1b");
  if (stream->get_privacy_unlock_visible() || notice_dismissals != 1 ||
      remote_key_events != 0) {
    std::cerr << "Escape must dismiss the dialog without forwarding the key\n";
    return 9;
  }
  if (stream->invoke_is_local_control_area(640.0f, 500.0f)) {
    std::cerr << "Dismissing the privacy prompt must release its input area\n";
    return 9;
  }
  stream->window().dispatch_key_press_event("a");
  stream->window().dispatch_key_release_event("a");
  stream->window().dispatch_pointer_press_event(
      outside_notice, slint::PointerEventButton::Left);
  stream->window().dispatch_pointer_release_event(
      outside_notice, slint::PointerEventButton::Left);
  if (remote_key_events != 2 || remote_pointer_presses != 2 ||
      remote_pointer_releases != 2) {
    std::cerr << "Dismissing the privacy prompt must restore remote input\n";
    return 9;
  }

  crossdesk::ui::FileTransferEntry transfer;
  transfer.name = "archive.zip";
  transfer.status = "Sending";
  transfer.progress = 0.5f;
  transfer.speed = "1.0 mbps";
  transfer.size = "2.00 MB";
  stream->set_file_transfers(
      std::make_shared<
          slint::VectorModel<crossdesk::ui::FileTransferEntry>>(
          std::vector{transfer}));
  stream->set_file_transfer_visible(true);
  crossdesk::ui::NetworkStatsRow video_stats;
  video_stats.label = "Video";
  video_stats.inbound = "427 kbps";
  video_stats.outbound = "5 kbps";
  video_stats.loss_rate = "0%";
  stream->set_stats_rows(
      std::make_shared<
          slint::VectorModel<crossdesk::ui::NetworkStatsRow>>(
          std::vector{video_stats}));
  stream->set_stats_fps("53");
  stream->set_stats_resolution("3024x1964");
  stream->set_stats_connection_mode("Direct");
  stream->set_stats_visible(true);
  stream->set_fullscreen_enabled(true);
  assert(stream->get_file_transfers()->row_count() == 1);
  assert(stream->get_file_transfer_visible());
  assert(stream->get_stats_rows()->row_count() == 1);
  assert(std::string(stream->get_stats_fps()) == "53");
  assert(std::string(stream->get_stats_resolution()) == "3024x1964");
  assert(std::string(stream->get_stats_connection_mode()) == "Direct");
  assert(stream->get_stats_visible());
  assert(stream->get_fullscreen_enabled());

  bool display_switched = false;
  stream->on_switch_display(
      [&](int index) { display_switched = index == 1; });
  stream->invoke_switch_display(1);
  assert(display_switched);

  auto &stream_strings = stream->global<crossdesk::ui::StreamStrings>();
  stream_strings.set_select_display("Select Display");
  stream_strings.set_expand_control("Expand Control Bar");
  assert(std::string(stream_strings.get_select_display()) == "Select Display");
  assert(std::string(stream_strings.get_expand_control()) ==
         "Expand Control Bar");

  crossdesk::ui::ControllerEntry controller;
  controller.remote_id = "123456789";
  controller.display_name = "Remote host";
  server->set_controllers(
      std::make_shared<slint::VectorModel<crossdesk::ui::ControllerEntry>>(
          std::vector{controller}));
  server->set_file_transfer_visible(true);
  server->set_sending_file(true);
  server->set_file_progress(0.5f);
  server->set_current_file_name("archive.zip");
  server->set_file_size_text("1.00 MB / 2.00 MB");
  assert(server->get_controllers()->row_count() == 1);
  assert(server->get_file_transfer_visible());
  assert(server->get_sending_file());
  assert(server->get_file_progress() == 0.5f);

  bool controller_selected = false;
  server->on_controller_selected(
      [&](int index) { controller_selected = index == 0; });
  server->invoke_controller_selected(0);
  assert(controller_selected);

  if (capture_options.enabled) {
    return RunCaptureMode(capture_options, window, stream, server);
  }

  return 0;
}
