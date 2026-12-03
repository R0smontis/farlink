#include "crossdesk_ui.h"

#include <slint-platform.h>

#include <cmath>
#include <chrono>
#include <iostream>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace {
// Match the retained software buffer used by the Harmony desktop adapter.
// A full window snapshot would conceal missing damage/redraw notifications.
class TestWindow : public slint::platform::WindowAdapter {
 public:
  slint::platform::SoftwareRenderer software{
      slint::platform::SoftwareRenderer::RepaintBufferType::ReusedBuffer};
  std::vector<slint::Rgb8Pixel> pixels = std::vector<slint::Rgb8Pixel>(1280 * 720);
  bool dirty = true;
  slint::SharedString title;
  void update_window_properties(const WindowProperties& properties) override {
    title = properties.title();
  }
  slint::PhysicalSize size() override { return slint::PhysicalSize({1280, 720}); }
  slint::platform::AbstractRenderer& renderer() override { return software; }
  void request_redraw() override { dirty = true; }
  void Render() {
    if (!dirty && !window().has_active_animations()) return;
    dirty = false;
    software.render(pixels, 1280);
  }
};

class TestPlatform : public slint::platform::Platform {
 public:
  TestWindow* adapter = nullptr;
  std::unique_ptr<slint::platform::WindowAdapter> create_window_adapter() override {
    auto result = std::make_unique<TestWindow>();
    adapter = result.get();
    return result;
  }
};
}  // namespace

int main() {
  auto platform = std::make_unique<TestPlatform>();
  auto* backend = platform.get();
  slint::platform::set_platform(std::move(platform));
  auto stream = crossdesk::ui::StreamWindow::create();
  auto& adapter = *backend->adapter;
  stream->window().dispatch_resize_event(slint::LogicalSize({1280, 720}));
  stream->show();
  stream->set_secure_attention_supported(false);
  stream->set_privacy_visible(true);
  auto rows = std::make_shared<slint::VectorModel<crossdesk::ui::NetworkStatsRow>>();
  const auto tick = [&] {
    slint::platform::update_timers_and_animations();
    adapter.Render();
  };
  const auto settle = [&](int frames = 12) {
    for (int i = 0; i < frames; ++i) {
      std::this_thread::sleep_for(std::chrono::milliseconds(16));
      tick();
    }
  };
  tick();
  const float top = stream->get_video_area_top();
  auto& window = stream->window();
  const auto point = [top](float x, float y) { return slint::LogicalPosition({x, y + top}); };
  const auto drag = [&](float x, float y, float dx, float dy) {
    window.dispatch_pointer_move_event(point(x, y));
    window.dispatch_pointer_press_event(point(x, y), slint::PointerEventButton::Left);
    window.dispatch_pointer_move_event(point(x + dx / 2, y + dy / 2));
    window.dispatch_pointer_move_event(point(x + dx, y + dy));
    window.dispatch_pointer_release_event(point(x + dx, y + dy), slint::PointerEventButton::Left);
    tick();
  };
  // Window-space click (titlebar and fullscreen chrome, not the video area).
  const auto click_window = [&](float x, float y) {
    const slint::LogicalPosition p({x, y});
    window.dispatch_pointer_move_event(p);
    window.dispatch_pointer_press_event(p, slint::PointerEventButton::Left);
    window.dispatch_pointer_release_event(p, slint::PointerEventButton::Left);
    tick();
  };
  int presses = 0, wheels = 0, keys = 0;
  int overlay_commits = 0;
  stream->on_save_network_overlay_config([&] { ++overlay_commits; });
  stream->on_pointer_input([&](auto, auto kind, float, float) {
    if (kind == slint::PointerEventKind::Down) ++presses;
  });
  stream->on_scroll_input([&](float, float, float, float) { ++wheels; });
  stream->on_key_input([&](auto, bool pressed, bool, bool, bool, bool) {
    if (pressed) ++keys;
  });
  int watch_toggles = 0;
  stream->on_toggle_mouse_control([&] {
    ++watch_toggles;
    stream->set_mouse_control_enabled(!stream->get_mouse_control_enabled());
  });
  slint::SharedPixelBuffer<slint::Rgb8Pixel> image(64, 32);
  for (int i = 0; i < 64 * 32; ++i)
    image.begin()[i] = i % 64 < 32 ? slint::Rgb8Pixel{240, 0, 0} : slint::Rgb8Pixel{0, 240, 0};
  stream->set_frame(slint::Image(image));
  stream->set_has_frame(true);
  stream->set_frame_aspect(2.0f);
  stream->set_stats_visible(true);
  if (stream->get_overlay_area_x() + stream->get_overlay_area_width() != stream->get_video_area_width() - 4 ||
      stream->get_overlay_area_y() + stream->get_overlay_area_height() != stream->get_video_area_height() - 4) {
    std::cerr << "Default overlay must sit inside the bottom right of the video\n";
    return 1;
  }
  stream->set_overlay_x_ratio(0);
  stream->set_overlay_y_ratio(0);
  stream->set_overlay_width(136);
  stream->set_overlay_height(186);
  tick();
  const int sample = (static_cast<int>(top) + 340) * 1280 + 610;
  if (adapter.pixels[sample].r < 200) { std::cerr << "Missing fitted red image half\n"; return 1; }
  drag(32, 32, 12, 6);
  if (presses != 1 || stream->get_overlay_x_logical() >= 0 || overlay_commits != 0) {
    std::cerr << "Locked overlay consumed a video click or moved\n"; return 1;
  }
  stream->set_overlay_editable(true);
  drag(32, 32, 120, 80);
  if (presses != 1 || !stream->invoke_is_local_control_area(144, 100) ||
      stream->invoke_is_local_control_area(32, 32) || overlay_commits != 1) {
    std::cerr << "Edited overlay did not move with its hit area\n"; return 1;
  }
  drag(256, 266, 60, 32);
  if (presses != 1 || std::abs(stream->get_overlay_width() - 196) > 1 ||
      std::abs(stream->get_overlay_height() - 218) > 1 || overlay_commits != 2) {
    std::cerr << "Overlay resize did not retain the dragged size\n"; return 1;
  }
  // Dragging any border/corner changes only its selected edges. A diagonal
  // pointer movement along a single edge must not change the other dimension.
  const auto near = [](float a, float b) { return std::abs(a - b) < 0.5f; };
  for (int ex : {-1, 0, 1}) {
    for (int ey : {-1, 0, 1}) {
      if (ex == 0 && ey == 0) continue;
      stream->set_overlay_width(160);
      stream->set_overlay_height(120);
      constexpr float x = 280.25f, y = 142.5f;
      stream->set_overlay_x_logical(x);
      stream->set_overlay_y_logical(y);
      const int before = overlay_commits;
      drag(x + 80 + 78 * ex, y + 60 + 58 * ey, 24, 18);
      if (!near(stream->get_overlay_area_x(), x + (ex < 0 ? 24 : 0)) ||
          !near(stream->get_overlay_area_y(), y + (ey < 0 ? 18 : 0)) ||
          !near(stream->get_overlay_area_width(), 160 + 24 * ex) ||
          !near(stream->get_overlay_area_height(), 120 + 18 * ey) || presses != 1 ||
          overlay_commits != before + 1) {
        std::cerr << "Overlay drag did not hold the opposite edge: " << ex << ',' << ey << '\n';
        return 1;
      }
    }
  }
  stream->set_overlay_x_logical(2000);
  stream->set_overlay_y_logical(1000);
  const float right_x = stream->get_overlay_area_x(), bottom_y = stream->get_overlay_area_y();
  const float w = stream->get_overlay_area_width(), h = stream->get_overlay_area_height();
  const int commits_at_bounds = overlay_commits;
  drag(right_x + w - 3, bottom_y + h - 3, 80, 60);
  if (!near(stream->get_overlay_area_x(), right_x) || !near(stream->get_overlay_area_y(), bottom_y) ||
      !near(stream->get_overlay_area_width(), w) || !near(stream->get_overlay_area_height(), h) ||
      overlay_commits != commits_at_bounds) {
    std::cerr << "Resizing past the viewport must stop without moving the opposite corner\n"; return 1;
  }
  stream->set_overlay_editable(false);
  stream->set_mouse_control_enabled(false);
  tick();
  window.dispatch_pointer_scroll_event(point(640, 340), 0, 120);
  drag(640, 340, -120, 35);
  window.dispatch_key_press_event("a");
  window.dispatch_key_release_event("a");
  const auto transform = stream->get_viewing_transform();
  if (transform.zoom <= 1 || transform.pan_x >= -100 || transform.pan_y <= 20 ||
      adapter.pixels[sample].g < 200 || presses != 1 || wheels != 0 || keys != 0) {
    std::cerr << "Viewing gesture must move the static picture locally: zoom=" << transform.zoom
              << " pan=" << transform.pan_x << ',' << transform.pan_y << " remote="
              << presses << ',' << wheels << ',' << keys << '\n'; return 1;
  }
  stream->set_mouse_control_enabled(true);
  tick();
  window.dispatch_pointer_scroll_event(point(640, 340), 0, 120);
  if (stream->get_viewing_transform().zoom != 1 || adapter.pixels[sample].r < 200 || wheels != 1) {
    std::cerr << "Leaving watch mode must restore fit and normal scroll routing\n"; return 1;
  }

  // AppKit delivers a two-finger secondary tap as adjacent right-button
  // events, even when there was no pointer motion between them.
  std::vector<slint::PointerEventKind> right_edges;
  stream->on_pointer_input([&](auto button, auto kind, float, float) {
    if (kind == slint::PointerEventKind::Down) ++presses;
    if (button == slint::PointerEventButton::Right) right_edges.push_back(kind);
  });
  window.dispatch_pointer_press_event(point(640, 340), slint::PointerEventButton::Right);
  window.dispatch_pointer_release_event(point(640, 340), slint::PointerEventButton::Right);
  if (right_edges != std::vector{slint::PointerEventKind::Down, slint::PointerEventKind::Up}) {
    std::cerr << "Secondary tap must deliver exactly one right-click\n"; return 1;
  }

  // --- Direct watch toggle: windowed titlebar and fullscreen pill ---
  // The nested 窗口 → 观看模式 row is easy to miss; the visible toggle must
  // drive the same callback through real pointer events and close remote
  // admission for mouse, wheel and keyboard while watching.
  // Put keyboard focus on the video first, so the keyboard assertion below
  // proves the watch gate rather than an unfocused FocusScope.
  window.dispatch_pointer_move_event(point(640, 340));
  window.dispatch_pointer_press_event(point(640, 340), slint::PointerEventButton::Left);
  window.dispatch_pointer_release_event(point(640, 340), slint::PointerEventButton::Left);
  tick();
  const int presses_before_watch_button = presses;
  const int wheels_before_watch_button = wheels;
  stream->set_session_title("Office");
  click_window(1135, 16);  // titlebar watch button, 86px left of 控制中心
  if (watch_toggles != 1 || stream->get_mouse_control_enabled() ||
      adapter.title != "Watch mode — Office") {
    std::cerr << "Titlebar watch button did not enter watch mode: toggles="
              << watch_toggles << " control=" << stream->get_mouse_control_enabled() << '\n';
    return 1;
  }
  window.dispatch_pointer_move_event(point(640, 340));
  window.dispatch_pointer_press_event(point(640, 340), slint::PointerEventButton::Left);
  window.dispatch_pointer_release_event(point(640, 340), slint::PointerEventButton::Left);
  window.dispatch_pointer_scroll_event(point(640, 340), 0, 120);
  window.dispatch_key_press_event("b");
  window.dispatch_key_release_event("b");
  tick();
  if (presses != presses_before_watch_button || wheels != wheels_before_watch_button ||
      keys != 0 || stream->get_viewing_transform().zoom <= 1) {
    std::cerr << "Watch mode leaked video input: remote=" << presses << ','
              << wheels << ',' << keys << " zoom="
              << stream->get_viewing_transform().zoom << '\n';
    return 1;
  }
  click_window(1135, 16);
  if (watch_toggles != 2 || !stream->get_mouse_control_enabled() ||
      stream->get_viewing_transform().zoom != 1 || adapter.title != "Office") {
    std::cerr << "Titlebar watch button did not return to control\n";
    return 1;
  }
  // Click the video again so focus is unambiguous, then prove the keyboard
  // path is live again and remember the remote-press baseline for the menu.
  window.dispatch_pointer_move_event(point(640, 340));
  window.dispatch_pointer_press_event(point(640, 340), slint::PointerEventButton::Left);
  window.dispatch_pointer_release_event(point(640, 340), slint::PointerEventButton::Left);
  window.dispatch_key_press_event("c");
  window.dispatch_key_release_event("c");
  tick();
  if (keys != 1) {
    std::cerr << "Keyboard input did not resume after returning to control\n";
    return 1;
  }
  const int presses_before_mouse_menu = presses;
  window.dispatch_pointer_scroll_event(point(640, 340), 0, 120);
  if (wheels != wheels_before_watch_button + 1) {
    std::cerr << "Remote scroll did not resume after returning to control\n";
    return 1;
  }

  stream->set_fullscreen_enabled(true);
  settle();
  const int toggles_before_fullscreen = watch_toggles;
  click_window(1181, 139);  // pill left of the docked ball
  if (watch_toggles != toggles_before_fullscreen + 1 ||
      stream->get_mouse_control_enabled()) {
    std::cerr << "Fullscreen watch pill did not enter watch mode\n";
    return 1;
  }
  const int presses_before_fullscreen_watch = presses;
  window.dispatch_pointer_press_event(point(640, 360), slint::PointerEventButton::Left);
  window.dispatch_pointer_release_event(point(640, 360), slint::PointerEventButton::Left);
  tick();
  if (presses != presses_before_fullscreen_watch) {
    std::cerr << "Fullscreen watch mode leaked a video press\n";
    return 1;
  }
  click_window(1181, 139);
  if (watch_toggles != toggles_before_fullscreen + 2 ||
      !stream->get_mouse_control_enabled()) {
    std::cerr << "Fullscreen watch pill did not return to control\n";
    return 1;
  }
  // --view-only locks the pill: it must neither toggle nor pass the click
  // through to the game underneath.
  stream->set_watch_mode_locked(true);
  const int toggles_before_lock = watch_toggles;
  const int presses_before_lock = presses;
  click_window(1181, 139);
  if (watch_toggles != toggles_before_lock || !stream->get_mouse_control_enabled() ||
      presses != presses_before_lock) {
    std::cerr << "Locked watch pill toggled or leaked a press\n";
    return 1;
  }
  stream->set_watch_mode_locked(false);
  stream->set_fullscreen_enabled(false);
  settle();

  // Drive the three radio choices through the same flyouts as a native session.
  std::vector<int> modes;
  stream->on_choose_cursor_mode([&](int mode) { modes.push_back(mode); stream->set_cursor_mode_index(mode); });
  stream->set_keyboard_shortcut_row_visible(false);
  stream->set_cursor_mode_supported(true);
  stream->set_game_mouse_available(false);
  auto hover = [&](float x, float y) { window.dispatch_pointer_move_event(point(x, y)); tick(); };
  auto click = [&](float x, float y) {
    hover(x, y);
    window.dispatch_pointer_press_event(point(x, y), slint::PointerEventButton::Left);
    window.dispatch_pointer_release_event(point(x, y), slint::PointerEventButton::Left);
    tick();
  };
  stream->invoke_toggle_control_center_at(1280);
  hover(1100, 203);  // peripherals
  hover(760, 227);   // mouse mode, with the cross-platform keyboard section absent
  click(520, 381);
  click(520, 353);
  click(520, 325);
  stream->set_mouse_control_enabled(false);
  click(520, 381);
  stream->set_mouse_control_enabled(true);
  stream->set_cursor_mode_supported(false);
  click(520, 353);
  if (modes != std::vector<int>{2, 1, 0} || presses != presses_before_mouse_menu) {
    std::cerr << "Mouse menu must select host, controller and smart only while eligible; observed:";
    for (int mode : modes) std::cerr << ' ' << mode;
    std::cerr << ", remote presses=" << presses << '\n'; return 1;
  }
  stream->set_control_center_open(false);

  // --- Transient entry notice ---
  // While captured the hardware cursor is frozen, so neither the toolbar
  // button nor its tooltip is reachable. The escape chord is instead shown
  // once as a transient surface when capture begins. It must:
  //   * be hidden before entry;
  if (stream->get_game_mouse_notice_visible()) {
    std::cerr << "Game-mouse notice must be hidden before capture\n";
    return 1;
  }
  //   * appear the moment capture is entered;
  stream->set_game_mouse_active(true);
  settle();
  if (!stream->get_game_mouse_active() || !stream->get_game_mouse_notice_visible()) {
    std::cerr << "Game-mouse notice must appear on capture entry\n";
    return 1;
  }
  //   * stay up through a short capture (the notice must not vanish
  //     instantly);
  settle(10);  // ~160ms into the 4s window
  if (!stream->get_game_mouse_notice_visible()) {
    std::cerr << "Game-mouse notice must not expire before the timeout\n";
    return 1;
  }
  //   * expire on its own after the 4s timeout. Timers follow wall time;
  //     keep pumping until the deadline passes, exactly as the event loop
  //     would during a live capture.
  settle(280);  // entry + ~4.8s total
  if (stream->get_game_mouse_notice_visible()) {
    std::cerr << "Game-mouse notice must expire after the timeout\n";
    return 1;
  }
  //   * reappear on a later entry and clear immediately on exit.
  stream->set_game_mouse_active(false);
  settle();
  stream->set_game_mouse_active(true);
  settle();
  if (!stream->get_game_mouse_notice_visible()) {
    std::cerr << "Game-mouse notice must reappear on re-entry\n";
    return 1;
  }
  stream->set_game_mouse_active(false);
  settle();
  if (stream->get_game_mouse_notice_visible()) {
    std::cerr << "Game-mouse notice must clear the moment capture ends\n";
    return 1;
  }
  std::cout << "Watching gestures, direct watch toggle, overlay editing and retained-frame rendering passed.\n";
  return 0;
}
