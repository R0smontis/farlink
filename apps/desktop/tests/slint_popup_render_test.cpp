#include "crossdesk_ui.h"
#include "slint_render_test_platform.h"
#include "ui/model_update.h"
#include "ui/ui_localization.h"

#include <algorithm>
#include <iostream>
#include <fstream>
#include <cstdlib>
#include <string>
#include <string_view>

using namespace std::chrono_literals;

namespace {
bool Check(bool value, const char* message) {
  if (!value) std::cerr << message << '\n';
  return value;
}

auto CreateMainWindow() {
  auto main = crossdesk::ui::MainWindow::create();
  // Text and language options now come from the application. Load them before
  // measuring or clicking layouts whose geometry depends on their labels.
  crossdesk::ui_localization::ApplyMainWindowStrings(main, 0);
  main->set_language_index(0);
  return main;
}

bool VerifyStreamPopups(RenderTestPlatform& platform) {
  auto stream = crossdesk::ui::StreamWindow::create();
  auto& screen = *platform.adapter;
  stream->window().set_size(slint::LogicalSize({1280, 720}));
  stream->set_video_settings_enabled(true);
  stream->set_frame_rate_tiers(std::make_shared<slint::VectorModel<int>>(
      std::vector<int>{144, 120, 90, 60, 30}));
  // Exercise the Windows-host keyboard and privacy controls from a Mac controller.
  stream->set_secure_attention_supported(true);
  stream->set_keyboard_shortcut_row_visible(true);
  stream->set_privacy_visible(true);
  stream->show();
  const int top = int(stream->get_video_area_top());
  auto displays = std::make_shared<slint::VectorModel<slint::SharedString>>();
  auto transfers = std::make_shared<slint::VectorModel<crossdesk::ui::FileTransferEntry>>();
  stream->set_displays(displays);
  stream->set_file_transfers(transfers);
  bool file_visible = false;
  unsigned ticks = 0;
  slint::Timer sync;
  sync.start(slint::TimerMode::Repeated, 16ms, [&] {
    // Match the live session's model synchronization, including long clicks.
    crossdesk::ui::UpdateModelRows(*displays,
        std::vector<slint::SharedString>{"Display 1", "Display 2", "Display 3"});
    crossdesk::ui::FileTransferEntry entry{};
    entry.name = "test.txt"; entry.progress = (++ticks % 100) / 100.f;
    crossdesk::ui::UpdateModelRows(*transfers, std::vector(8, entry));
    stream->set_file_transfer_visible(file_visible);
  });
  int remote_presses = 0, remote_releases = 0, remote_scrolls = 0;
  stream->on_pointer_input([&](auto, auto kind, float, float) {
    if (kind == slint::PointerEventKind::Down) ++remote_presses;
    if (kind == slint::PointerEventKind::Up) ++remote_releases;
  });
  stream->on_scroll_input([&](float, float, float, float) { ++remote_scrolls; });
  int selected_display = -1;
  stream->on_switch_display([&](int index) { selected_display = index; });
  std::string shortcut;
  stream->on_send_shortcut([&](slint::SharedString text) { shortcut = text; });
  bool swap_enabled = false;
  stream->on_choose_keyboard_ctrl_cmd_swap([&](bool enabled) {
    swap_enabled = enabled;
    stream->set_keyboard_ctrl_cmd_swap(enabled);
  });
  int video_changes = 0;
  stream->on_change_video_settings([&](int quality, int rate, int policy) {
    stream->set_video_quality_index(quality);
    stream->set_frame_rate_index(rate);
    stream->set_adaptation_policy_index(policy);
    ++video_changes;
  });
  stream->on_select_file([&] { file_visible = true; });
  bool close_synchronously = false;
  stream->on_close_file_transfer([&] {
    // The real application hides this on its next synchronization tick.
    file_visible = false;
    if (close_synchronously) stream->set_file_transfer_visible(false);
  });
  screen.Settle();
  const auto open_menu = [&](float row_y) {
    stream->invoke_toggle_control_center_at(1280);
    screen.window().dispatch_pointer_move_event(slint::LogicalPosition({1100.f, top + row_y}));
    screen.Settle();
  };
  const auto open_files = [&] {
    open_menu(231);
    screen.Click(810, top + 295, 4);
  };
  for (int repeat = 0; repeat < 2; ++repeat) {
    open_menu(26);
    screen.Click(840, top + 79, 4);
    if (!Check(selected_display == 1 && !stream->get_control_center_open(),
               "Display selection must survive live refresh and close the menu")) return false;
    open_menu(203);
    screen.Click(770, top + 273, 4);
    if (!Check(swap_enabled == (repeat == 0) && stream->get_control_center_open(),
               "Ctrl/Command mapping preference must toggle without closing the menu")) return false;
    screen.Click(770, top + 301, 4);
    if (!Check(shortcut == "Ctrl+Alt+Del" && !stream->get_control_center_open(),
               "Ctrl+Alt+Del must dispatch and close the menu")) return false;
    open_menu(203);
    screen.Click(770, top + 329, 4);
    if (!Check(shortcut == "Win+L" && !stream->get_control_center_open(),
               "Shortcut selection must close the menu immediately")) return false;
    open_menu(91);
    // Submenu 1 clamps to y=10 inside the 688px video viewport: padding (6) +
    // 清晰度 header (24) + 5 presets + adaptive (168) + divider (9) + 帧率 header (24) + 3 high-refresh tiers.
    screen.Click(770, top + 10 + 6 + 24 + 168 + 9 + 24 + 3 * 28 + 14, 4);
    screen.Click(340, top + 300);
    if (!Check(video_changes == repeat + 1 && !stream->get_control_center_open(),
               "Video selection and outside dismissal must respond immediately")) return false;
  }
  stream->set_secure_attention_supported(false);
  stream->set_keyboard_shortcut_row_visible(false);
  screen.Settle();  // Capability loss closes the previous menu on the next tick.
  int game_mouse_releases = 0;
  stream->on_release_pointer([&] { ++game_mouse_releases; });
  open_menu(203);
  screen.Click(730, top + 262);
  if (!Check(game_mouse_releases == 0 && stream->get_control_center_open(),
             "A controller without game mouse must not offer a release action")) return false;
  screen.Click(730, top + 375);
  if (!Check(!stream->get_control_center_open(),
             "Hiding the keyboard and game mouse rows must shrink the flyout")) return false;
  stream->set_game_mouse_available(true);
  open_menu(203);
  screen.Click(730, top + 262);
  if (!Check(game_mouse_releases == 1 && !stream->get_control_center_open(),
             "A controller with game mouse must offer its release action")) return false;
  if (!Check(remote_presses == 0 && remote_releases == 0 && remote_scrolls == 0,
             "Menu gestures must not be forwarded to the peer")) return false;
  open_files();
  const int panel_y = top + int(stream->get_video_area_height()) - 210;
  if (!Check(file_visible && screen.Light(20, panel_y + 25),
             "File progress must appear without pointer movement")) return false;
  // Header/padding is outside the list's own input handler.
  screen.Click(25, panel_y + 20, 4);
  stream->window().dispatch_pointer_scroll_event(
      slint::LogicalPosition({25, float(panel_y + 20)}), 0, -60);
  screen.Settle();
  if (!Check(remote_presses == 0 && remote_releases == 0 && remote_scrolls == 0,
             "File progress header and padding must consume input locally")) return false;
  const slint::LogicalPosition panel_point({25, float(panel_y + 20)});
  const slint::LogicalPosition outside({900, float(top + 300)});
  stream->window().dispatch_pointer_press_event(panel_point, slint::PointerEventButton::Left);
  screen.Settle(4);
  stream->window().dispatch_pointer_move_event(outside);
  stream->window().dispatch_pointer_release_event(outside, slint::PointerEventButton::Left);
  screen.Settle();
  if (!Check(remote_presses == 0 && remote_releases == 0,
             "Dragging out of the file panel must not release a button on the peer")) return false;
  screen.Click(430, panel_y + 16, 4);
  if (!Check(!file_visible && screen.Black(20, panel_y + 25),
             "File progress close must clear its pixels without pointer movement")) return false;
  if (!Check(remote_presses == 0 && remote_releases == 0,
             "Closing file progress must not send an orphan pointer release")) return false;
  close_synchronously = true;
  open_files();
  screen.Click(430, panel_y + 16, 4);
  if (!Check(!file_visible && screen.Black(20, panel_y + 25) && remote_releases == 0,
             "Synchronous file panel dismissal must consume its closing release")) return false;
  screen.Click(900, top + 300);
  return Check(remote_presses == 1 && remote_releases == 1,
               "Closing local menus must restore remote input");
}

bool VerifyPointerRelease(RenderTestPlatform& platform) {
  auto stream = crossdesk::ui::StreamWindow::create();
  auto& screen = *platform.adapter;
  auto& window = stream->window();
  window.set_size(slint::LogicalSize({1280, 720}));
  stream->set_cursor_mode_supported(false);
  stream->set_pointer_release_available(true);
  stream->on_release_pointer([&] { stream->set_pointer_released(true); });
  int presses = 0, releases = 0, moves = 0, wheels = 0;
  stream->on_pointer_input([&](auto, auto kind, float, float) {
    if (kind == slint::PointerEventKind::Down) ++presses;
    if (kind == slint::PointerEventKind::Up) ++releases;
    if (kind == slint::PointerEventKind::Move) ++moves;
  });
  stream->on_scroll_input([&](float, float, float, float) { ++wheels; });
  stream->show();
  const float top = stream->get_video_area_top();
  const slint::LogicalPosition video({650, top + 320});
  const auto pointer_sample = [&] { return screen.Region(700, int(top) + 300, 18, 21); };
  const auto show_adjusted_pointer = [&] {
    window.dispatch_pointer_move_event(video);
    auto& cursor = stream->global<crossdesk::ui::RemoteCursor>();
    cursor.set_adjusted_x(700);
    cursor.set_adjusted_y(300);
    screen.Settle(2);
  };
  screen.Settle(2);
  const auto clear_pixels = pointer_sample();
  for (int attempt = 0; attempt < 3; ++attempt) {
    show_adjusted_pointer();
    if (!Check(pointer_sample() != clear_pixels, "Controlled video must draw the adjusted cursor"))
      return false;
    stream->set_window_active(false);
    screen.Settle(2);
    stream->set_window_active(true);
    screen.Settle(2);
    if (!Check(pointer_sample() == clear_pixels, "Refocus must discard the previous cursor position"))
      return false;
  }

  const auto click_release_row = [&] {
    stream->invoke_toggle_control_center_at(1280);
    window.dispatch_pointer_move_event(slint::LogicalPosition({1100, top + 203}));
    screen.Settle(2);
    screen.Click(730, top + 262);
  };
  click_release_row();
  if (!Check(stream->get_pointer_released() && !stream->get_control_center_open(),
             "Ordinary Windows control must offer release in the peripherals menu")) return false;
  const int previous_moves = moves;
  window.dispatch_pointer_move_event(video);
  window.dispatch_pointer_scroll_event(video, 0, 120);
  window.dispatch_pointer_release_event(video, slint::PointerEventButton::Left);
  screen.Settle(2);
  if (!Check(stream->get_pointer_released(), "The old button release must not resume control"))
    return false;
  screen.Click(video.x, video.y);
  if (!Check(!stream->get_pointer_released(), "Clicking the video must resume pointer control"))
    return false;
  if (moves != previous_moves || presses != 0 || releases != 0 || wheels != 0) {
    std::cerr << "Released pointer sent input. New moves=" << (moves - previous_moves)
              << ", presses=" << presses << ", releases=" << releases << ", wheels=" << wheels << '\n';
    return false;
  }
  stream->set_refreshing_pointer_cursor(true);
  window.dispatch_pointer_move_event(video);
  stream->set_refreshing_pointer_cursor(false);
  if (!Check(moves == previous_moves, "Refreshing the cursor must not move the remote mouse")) return false;
  screen.Click(video.x, video.y);
  if (!Check(presses == 1 && releases == 1, "The next click must reach the peer")) return false;

  stream->set_pointer_released(true);
  window.dispatch_pointer_press_event(video, slint::PointerEventButton::Left);
  stream->set_window_active(false);
  screen.Settle(2);
  stream->set_window_active(true);
  window.dispatch_pointer_release_event(video, slint::PointerEventButton::Left);
  screen.Settle(2);
  if (!Check(stream->get_pointer_released(), "A click interrupted by focus loss must stay local"))
    return false;
  click_release_row();
  if (!Check(!stream->get_pointer_released() && !stream->get_control_center_open() &&
                 presses == 1 && releases == 1,
             "The Control Mouse menu action must resume control without clicking the peer")) return false;

  stream->set_pointer_released(true);
  stream->set_mouse_control_enabled(false);
  screen.Settle(2);
  screen.Click(video.x, video.y);
  return Check(presses == 1 && releases == 1 && !stream->get_pointer_released(),
               "Watch mode clears the release state and rejects clicks");
}

bool VerifyWorkbenchPopups(RenderTestPlatform& platform) {
  auto main = CreateMainWindow();
  auto& screen = *platform.adapter;
  const float width = main->get_minimum_window_width();
  const float height = main->get_minimum_window_height();
  main->window().set_size(slint::LogicalSize({width, height}));
  main->show();
  auto groups = std::make_shared<slint::VectorModel<slint::SharedString>>(
      std::vector<slint::SharedString>{"All", "Ungrouped", "Lab"});
  main->set_recent_groups(groups);
  int selected_group = -1;
  main->on_recent_group_selected([&](int index) { selected_group = index; });
  screen.Settle();
  const auto filter_closed = screen.Region(width - 170, 302, 140, 70);
  screen.Click(width - 90, 276);
  if (!Check(screen.Region(width - 170, 302, 140, 70) != filter_closed,
             "Group filter must reveal its contents while the pointer stays on the trigger")) return false;
  screen.Key(slint::platform::key_codes::Escape);
  if (!Check(screen.Region(width - 170, 302, 140, 70) == filter_closed,
             "Escape must dismiss the group filter")) return false;
  screen.Click(width - 90, 276);
  screen.Click(width - 90, 371, 4);
  if (!Check(selected_group == 2 && main->get_recent_group_index() == 2,
             "Group selection must survive a held click")) return false;
  screen.Click(width - 38, 20);
  screen.Click(width - 78, 56, 4);
  if (!Check(main->get_settings_open(), "Application menu must open settings on click")) return false;
  const float settings_y = (height - 446) / 2;
  const float settings_tab_step =
      (std::min(400.0f, width - 40.0f) - 56.0f) / 3.0f;
  const auto settings_tab_x = [&](int index) {
    return width / 2 + (index - 1) * settings_tab_step;
  };
  screen.Click(settings_tab_x(1), settings_y + 76, 4);
  if (!Check(main->get_settings_tab() == 1, "Settings tabs must switch without pointer movement")) return false;
  screen.Click(settings_tab_x(0), settings_y + 76, 4);
  if (!Check(main->get_settings_tab() == 0, "Settings tabs must switch back immediately")) return false;
  // The first row uses the same CompactComboBox as codec/capture settings.
  const int combo_x = int(width / 2 + 100);
  const int combo_y = int(settings_y + 150);
  const int popup_y = int(settings_y + 164);
  const auto combo_closed = screen.Region(combo_x - 35, popup_y + 2, 60, 60);
  screen.Click(combo_x, combo_y);
  if (!Check(screen.Region(combo_x - 35, popup_y + 2, 60, 60) != combo_closed,
             "Settings dropdown must animate open without pointer movement")) return false;
  screen.Key(slint::platform::key_codes::Escape);
  if (!Check(screen.Region(combo_x - 35, popup_y + 2, 60, 60) == combo_closed,
             "Escape must dismiss the settings dropdown")) return false;
  screen.Click(combo_x, combo_y);
  screen.Click(combo_x, popup_y + 34, 4);
  if (!Check(main->get_language_index() == 1, "Settings dropdown must apply a selected row")) return false;
  // A session starting while a codec menu is open disables the setting.
  // Existing popup rows must not remain actionable after that transition.
  const int codec_y = int(settings_y + 224);
  screen.Click(combo_x, codec_y);
  main->set_settings_session_active(true);
  screen.Settle();
  screen.Click(combo_x, codec_y + 48, 4);
  if (!Check(main->get_codec_index() == 0,
             "A disabled codec dropdown must close and reject its stale options")) return false;
  main->set_settings_session_active(false);
  screen.Click(width / 2 + 32, settings_y + 412);
  if (!Check(!main->get_settings_open(), "Settings Cancel must close the dialog immediately")) return false;
  screen.Click(width - 38, 20);
  screen.Click(width - 78, 98, 4);
  if (!Check(main->get_about_open(), "About must open directly from the application menu")) return false;
  screen.Key(slint::platform::key_codes::Escape);
  return Check(!main->get_about_open(), "Escape must dismiss About");
}

bool VerifyAutostartSettings(RenderTestPlatform& platform) {
  auto main = CreateMainWindow();
  auto& screen = *platform.adapter;
  using Status = crossdesk::ui::AutostartStatus;
  const float width = main->get_minimum_window_width();
  const float height = main->get_minimum_window_height();
  main->window().set_size(slint::LogicalSize({width, height}));
  main->set_autostart_system_managed(true);
  main->set_silent_autostart_available(false); // Harmony does not offer silent login.
  main->set_autostart_enabled(true); // Stale app preference must not label system state.
  main->set_autostart_status(Status::Disabled);
  int refreshes = 0;
  main->on_refresh_autostart_status([&] { ++refreshes; });
  main->show(); main->set_settings_open(true); screen.Settle();
  if (!Check(refreshes == 1, "Opening managed autostart settings must query the system")) return false;
  const float top = (height - 446) / 2;
  main->window().dispatch_pointer_scroll_event(slint::LogicalPosition({width / 2, top + 260}), 0, -1200);
  screen.Settle();
  const float toggle_x = width / 2 + 144, toggle_y = top + 322;
  const auto toggle_pixels = [&] {
    return screen.Region(int(toggle_x - 18), int(toggle_y - 10), 36, 20);
  };
  const auto save_snapshot = [&](const std::string& suffix) {
    if (const char* snapshot = std::getenv("CROSSDESK_AUTOSTART_UI_SNAPSHOT")) {
      std::ofstream out(std::string(snapshot) + suffix, std::ios::binary);
      out << "P6\n" << screen.extent.width << ' ' << screen.extent.height << "\n255\n";
      for (const auto pixel : screen.pixels) { out.put(pixel.r); out.put(pixel.g); out.put(pixel.b); }
    }
  };
  const auto disabled = toggle_pixels();
  save_snapshot(".settings.ppm");
  main->set_autostart_status(Status::Enabled); screen.Settle();
  const auto enabled = toggle_pixels();
  if (!Check(enabled != disabled,
             "The autostart switch must reflect system changes while settings stay open")) return false;
  main->set_autostart_status(Status::Disabled); screen.Settle();
  screen.Click(toggle_x, toggle_y);
  if (!Check(main->get_autostart_guide_open() && main->get_autostart_status() == Status::Disabled &&
                 main->get_autostart_enabled(),
             "Clicking the disabled system switch opens guidance without changing state or preference")) return false;
  screen.Key(slint::platform::key_codes::Escape);
  if (!Check(toggle_pixels() == disabled, "The system switch must not flip when guidance closes")) return false;
  screen.Click(toggle_x, toggle_y);
  // Both actions stay below the scrollable instructions at minimum size.
  const auto button_y = [&]() {
    const int x = int(width / 2 + 120), y = int(height / 2 + 158);
    const auto p = screen.pixels.at(y * screen.extent.width + x);
    return p.b > 180 && p.r < 90 && p.g > 80 && p.g < 160 ? y : -1;
  };
  int refresh_y = button_y();
  if (!Check(refresh_y > 0, "Autostart guide buttons must fit inside the minimum window")) return false;
  save_snapshot("");
  screen.Click(width / 2 - 145, refresh_y);
  if (!Check(refreshes == 2, "Autostart guide Refresh must query the actual system")) return false;
  main->set_autostart_status(Status::Checking); screen.Settle();
  screen.Click(width / 2 - 145, button_y());
  if (!Check(refreshes == 2, "Refresh is disabled while the system query is pending")) return false;
  for (const auto status : {Status::Failed, Status::Unsupported, Status::Enabled}) {
    main->set_autostart_status(status); screen.Settle();
    if (!Check(button_y() > 0, "Error and unsupported states must remain readable and dismissible")) return false;
  }
  screen.Key(slint::platform::key_codes::Escape);
  if (!Check(!main->get_autostart_guide_open() && main->get_settings_open(),
             "Escape closes the guide without cancelling other settings")) return false;
  if (!Check(toggle_pixels() == enabled, "The switch must still follow system state after opening guidance")) return false;
  screen.Click(toggle_x, toggle_y);
  if (!Check(main->get_autostart_guide_open() && main->get_autostart_status() == Status::Enabled,
             "Clicking the enabled system switch must also open guidance without changing state")) return false;
  screen.Click(width / 2 + 160, button_y());
  if (!Check(!main->get_autostart_guide_open(), "The guide confirmation must close immediately")) return false;
  if (!Check(toggle_pixels() == enabled, "Dismissing guidance must keep the system switch enabled")) return false;
  main->set_autostart_guide_open(true); main->set_settings_open(false); screen.Settle();
  if (!Check(!main->get_autostart_guide_open(), "Closing settings must also dismiss its guide")) return false;
  main->set_autostart_system_managed(false);
  main->set_silent_autostart_available(true);
  main->set_settings_open(true); screen.Settle();
  main->window().dispatch_pointer_scroll_event(slint::LogicalPosition({width / 2, top + 260}), 0, -1200);
  screen.Settle();
  screen.Click(toggle_x, toggle_y - 36); // The extra desktop login row is below Autostart.
  return Check(refreshes == 2 && !main->get_autostart_enabled() && !main->get_autostart_guide_open(),
               "Other platforms toggle their autostart preference directly without querying Harmony or opening guidance");
}

bool VerifyGalleryPopups(RenderTestPlatform& platform) {
  auto wall = CreateMainWindow();
  auto& screen = *platform.adapter;
  wall->set_gallery_mode(true);
  wall->window().set_size(slint::LogicalSize({900, 600}));
  wall->set_gallery_count(8);
  wall->set_gallery_connected(8);
  wall->set_gallery_groups(std::make_shared<slint::VectorModel<slint::SharedString>>(
      std::vector<slint::SharedString>{"All", "Lab"}));
  auto network = std::make_shared<slint::VectorModel<crossdesk::ui::GalleryNetworkDevice>>();
  wall->set_gallery_network_devices(network);
  wall->show();
  unsigned ticks = 0;
  slint::Timer sync;
  sync.start(slint::TimerMode::Repeated, 16ms, [&] {
    crossdesk::ui::GalleryNetworkDevice row{};
    row.id = "123456789"; row.name = "Test device";
    row.inbound = slint::SharedString(std::to_string(++ticks) + " kbps");
    crossdesk::ui::UpdateModelRows(*network, std::vector(8, row));
  });
  screen.Settle();
  const auto baseline = screen.Region(75, 100, 740, 400);
  for (int repeat = 0; repeat < 2; ++repeat) {
    screen.Click(160, 578);
    if (!Check(wall->get_gallery_network_open() && screen.Region(75, 100, 740, 400) != baseline,
               "DeskHub network dialog must paint immediately during live refresh")) return false;
    // Eight rows fill the available height, placing the dialog 16 px from the top.
    if (repeat == 0) screen.Click(780, 46, 4);
    else screen.Key(slint::platform::key_codes::Escape);
    if (!Check(!wall->get_gallery_network_open() && screen.Region(75, 100, 740, 400) == baseline,
               "DeskHub network dialog must close completely without pointer movement")) return false;
  }
  // Open the add menu, leave the pointer on it, then select its first row.
  const auto menu_closed = screen.Region(490, 42, 220, 60);
  screen.Click(680, 24);
  if (!Check(screen.Region(490, 42, 220, 60) != menu_closed,
             "DeskHub add menu must appear without pointer movement")) return false;
  screen.Click(600, 55, 4);
  if (!Check(wall->get_gallery_adding(), "Add menu must open the device dialog")) return false;
  screen.Click(422, 421, 4);
  return Check(!wall->get_gallery_adding(), "Add dialog Cancel must respond immediately");
}

bool VerifyServerPanel(RenderTestPlatform& platform) {
  auto panel = crossdesk::ui::ServerWindow::create();
  auto& screen = *platform.adapter;
  panel->set_controllers(std::make_shared<slint::VectorModel<crossdesk::ui::ControllerEntry>>(
      std::vector<crossdesk::ui::ControllerEntry>{{"1", "First"}, {"2", "Second"}}));
  panel->window().set_size(slint::LogicalSize({225, panel->get_content_height()}));
  panel->show();
  int selected = -1, disconnected = 0, picked = 0;
  panel->on_controller_selected([&](int index) { selected = index; });
  panel->on_disconnect_all([&] { ++disconnected; });
  panel->on_select_file([&] { ++picked; panel->set_file_transfer_visible(true); });
  slint::Timer sync;
  sync.start(slint::TimerMode::Repeated, 16ms, [&] {
    const auto height = unsigned(panel->get_content_height());
    if (screen.extent.height != height)
      panel->window().set_size(slint::LogicalSize({225, float(height)}));
    panel->set_file_progress(0.5);
  });
  screen.Settle();
  screen.Click(50, 84, 4);
  if (!Check(selected == 1, "Controlled-side controller selection must respond to a held click")) return false;
  const auto normal_height = screen.extent.height;
  screen.Click(180, 123, 4);
  if (!Check(panel->get_confirming_disconnect() && screen.extent.height == normal_height,
             "Disconnect confirmation must use the space reserved below the buttons")) return false;
  screen.Click(110, 123, 4);
  if (!Check(!panel->get_confirming_disconnect() && disconnected == 0 && screen.extent.height == normal_height,
             "Cancel must clear the confirmation and preserve the panel height")) return false;
  screen.Click(180, 123, 4);
  screen.Click(180, 123, 4);
  if (!Check(disconnected == 1 && !panel->get_confirming_disconnect(),
             "Disconnect all must require and accept confirmation")) return false;
  screen.Click(110, 123, 4);
  return Check(picked == 1 && screen.extent.height == normal_height + 58,
               "Controlled-side file progress must resize the panel immediately");
}

bool VerifyCompactStreamMenu(RenderTestPlatform& platform) {
  auto stream = crossdesk::ui::StreamWindow::create();
  auto& screen = *platform.adapter;
  const float width = stream->get_minimum_window_width();
  stream->window().set_size(slint::LogicalSize({width, stream->get_minimum_window_height()}));
  stream->show();
  int disconnects = 0, remote_scrolls = 0;
  stream->on_disconnect([&] { ++disconnects; });
  stream->on_scroll_input([&](float, float, float, float) { ++remote_scrolls; });
  stream->invoke_toggle_control_center_at(width);
  const float y = stream->get_video_area_top() + 300;
  const slint::LogicalPosition point({width - 140, y});
  stream->window().dispatch_pointer_move_event(point);
  stream->window().dispatch_pointer_scroll_event(point, 0, -120);
  screen.Settle();
  screen.Click(point.x, point.y);
  return Check(disconnects == 1 && !stream->get_control_center_open() && remote_scrolls == 0,
               "The final Control Center action must remain reachable at minimum window height");
}

bool VerifyPasswordCopy(RenderTestPlatform& platform) {
  auto main = CreateMainWindow();
  auto& screen = *platform.adapter;
  const float width = main->get_minimum_window_width();
  main->window().set_size(slint::LogicalSize({width, main->get_minimum_window_height()}));
  main->show();
  std::vector<bool> modes;
  main->on_copy_local_password([&](bool lan) { modes.push_back(lan); return true; });
  const float copy_x = width / 2 - 150;
  screen.Click(copy_x, 216);
  if (!Check(modes.empty(), "An unavailable password must not copy")) return false;

  main->set_local_password("Long ID password!");
  main->set_password_visible(false);
  screen.Settle(2);
  const auto before = screen.Region(int(width / 2) - 120, 238, 240, 42);
  if (!Check(modes.empty(), "Changing password or visibility must not copy")) return false;
  screen.Click(copy_x, 216);
  if (!Check(modes == std::vector<bool>{false} &&
                 before != screen.Region(int(width / 2) - 120, 238, 240, 42),
             "Copy must work while masked and visibly acknowledge success")) return false;

  main->set_password_change_pending(true);
  screen.Click(copy_x, 216);
  if (!Check(modes == std::vector<bool>{false}, "Password rotation must block stale copies")) return false;
  main->set_local_password("The newly applied ID password!");
  main->set_password_change_pending(false);
  main->set_password_visible(true);
  screen.Click(copy_x, 216);
  if (!Check(modes == std::vector<bool>{false, false}, "The visible password remains copyable")) return false;

  main->set_lan_new_password("A distinct LAN password!");
  main->set_lan_mode(true);
  screen.Click(width / 2 - 114, 216);  // Hide the LAN password.
  screen.Click(copy_x, 216);
  return Check(modes == std::vector<bool>{false, false, true},
               "Copy must select the active credential and ignore the visibility button");
}
}  // namespace

int main(int argc, char** argv) {
  auto platform = std::make_unique<RenderTestPlatform>();
  auto* backend = platform.get();
  slint::platform::set_platform(std::move(platform));
  if (argc == 2 && std::string_view(argv[1]) == "--pointer-release")
    return VerifyPointerRelease(*backend) ? 0 : 7;
  if (argc == 2 && std::string_view(argv[1]) == "--password-copy")
    return VerifyPasswordCopy(*backend) ? 0 : 8;
  if (!VerifyStreamPopups(*backend)) return 1;
  if (!VerifyWorkbenchPopups(*backend)) return 2;
  if (!VerifyGalleryPopups(*backend)) return 3;
  if (!VerifyServerPanel(*backend)) return 4;
  if (!VerifyAutostartSettings(*backend)) return 5;
  if (!VerifyCompactStreamMenu(*backend)) return 6;
  if (!VerifyPointerRelease(*backend)) return 7;
  if (!VerifyPasswordCopy(*backend)) return 8;
  std::cout << "Slint popup rendering and local input passed.\n";
}
