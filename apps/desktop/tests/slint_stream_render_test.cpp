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
    window.dispatch_pointer_move_event(point(x + dx, y + dy));
    window.dispatch_pointer_release_event(point(x + dx, y + dy), slint::PointerEventButton::Left);
    tick();
  };
  int presses = 0, wheels = 0, keys = 0;
  stream->on_pointer_input([&](auto, auto kind, float, float) {
    if (kind == slint::PointerEventKind::Down) ++presses;
  });
  stream->on_scroll_input([&](float, float, float, float) { ++wheels; });
  stream->on_key_input([&](auto, bool, bool, bool, bool, bool) { ++keys; });
  slint::SharedPixelBuffer<slint::Rgb8Pixel> image(64, 32);
  for (int i = 0; i < 64 * 32; ++i)
    image.begin()[i] = i % 64 < 32 ? slint::Rgb8Pixel{240, 0, 0} : slint::Rgb8Pixel{0, 240, 0};
  stream->set_frame(slint::Image(image));
  stream->set_has_frame(true);
  stream->set_frame_aspect(2.0f);
  stream->set_stats_visible(true);
  stream->set_overlay_x_ratio(0);
  stream->set_overlay_y_ratio(0);
  stream->set_overlay_width(136);
  stream->set_overlay_height(186);
  tick();
  const int sample = (static_cast<int>(top) + 340) * 1280 + 610;
  if (adapter.pixels[sample].r < 200) { std::cerr << "Missing fitted red image half\n"; return 1; }
  drag(32, 32, 12, 6);
  if (presses != 1 || stream->get_overlay_x_ratio() != 0) {
    std::cerr << "Locked overlay consumed a video click or moved\n"; return 1;
  }
  stream->set_overlay_editable(true);
  drag(32, 32, 120, 80);
  if (presses != 1 || !stream->invoke_is_local_control_area(144, 100) ||
      stream->invoke_is_local_control_area(32, 32)) {
    std::cerr << "Edited overlay did not move with its hit area\n"; return 1;
  }
  drag(256, 266, 60, 32);
  if (presses != 1 || std::abs(stream->get_overlay_width() - 196) > 1 ||
      std::abs(stream->get_overlay_height() - 218) > 1) {
    std::cerr << "Overlay resize did not retain the dragged size\n"; return 1;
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
  if (modes != std::vector<int>{2, 1, 0} || presses != 1) {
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
  std::cout << "Watching gestures, overlay editing and retained-frame rendering passed.\n";
  return 0;
}
