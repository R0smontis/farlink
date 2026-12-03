#include "features/settings/network_overlay.h"
#include "features/settings/network_overlay_presets.h"
#include "slint_render_test_platform.h"

#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string_view>

namespace {

struct Rect {
  float x, y, width, height;
};

constexpr Rect kLegacy{286, 251, 136, 186};
constexpr Rect kMoved{703.5f, 325.25f, 136, 186};
constexpr Rect kResized{679.5f, 307.25f, 210, 242};

int Fail(const char* message) {
  std::cerr << message << '\n';
  return 1;
}

}  // namespace

int main(int argc, char** argv) {
  namespace fs = std::filesystem;
  if (argc != 3) return Fail("usage: network_overlay_persistence_test edit|reopen|hidden TEMP_CONFIG.ini");
  const std::string_view phase = argv[1];
  const fs::path path = argv[2];
  if (phase == "edit") {
    if (fs::exists(path)) return Fail("edit requires a new temporary profile path");
    std::ofstream seed(path);
    seed << "[Settings]\nshow_network_overlay=false\nnetwork_overlay_config = "
            "{\"x_ratio\":0.25,\"y_ratio\":0.5,\"width\":136,\"height\":186}\n";
    if (!seed) return Fail("cannot seed the temporary profile");
  } else if ((phase != "reopen" && phase != "hidden") || !fs::is_regular_file(path)) {
    return Fail("reopen and hidden require the previous run's temporary profile");
  }

  const auto before_load = fs::last_write_time(path);
  crossdesk::ConfigCenter config(path.string());
  const auto migrated = fs::last_write_time(path);
  if (phase != "edit" && before_load != migrated)
    return Fail("reopening a migrated profile rewrote it");

  auto platform = std::make_unique<RenderTestPlatform>();
  auto* backend = platform.get();
  slint::platform::set_platform(std::move(platform));
  auto stream = crossdesk::ui::StreamWindow::create();
  auto& adapter = *backend->adapter;
  auto& window = stream->window();
  adapter.set_size(slint::PhysicalSize({1280, 720}));
  const auto apply_layout = [&](const crossdesk::ConfigCenter::NetworkOverlayConfig& layout) {
    crossdesk::ApplyNetworkOverlayLayout(stream, layout);
  };
  crossdesk::BindNetworkOverlay(stream, config,
      [&](bool visible) { stream->set_stats_visible(visible); }, apply_layout);
  stream->show();
  adapter.Settle(1);
  if (fs::last_write_time(path) != migrated) return Fail("opening the window rewrote overlay preferences");

  const auto point = [&](float x, float y) {
    return slint::LogicalPosition({x, y + stream->get_video_area_top()});
  };
  const auto click = [&](float x, float y) {
    adapter.Click(x, y + stream->get_video_area_top());
  };
  const auto show_tools = [&] {
    adapter.Click(1220, 16);  // Control Center in the window titlebar.
    window.dispatch_pointer_move_event(point(1120, 231));  // Tools row.
    adapter.Settle(1);
  };
  const auto open_settings = [&] {
    show_tools();
    click(830, 259);  // Tools > Network status overlay settings.
    return stream->get_network_settings_open();
  };
  const auto press = [&](float x, float y) {
    window.dispatch_pointer_move_event(point(x, y));
    window.dispatch_pointer_press_event(point(x, y), slint::PointerEventButton::Left);
  };
  const auto release = [&](float x, float y) {
    window.dispatch_pointer_release_event(point(x, y), slint::PointerEventButton::Left);
    adapter.Settle(1);
  };
  const auto card = [&](Rect expected, bool visible, float scale = 1) {
    const auto close = [](float actual, float wanted) { return std::abs(actual - wanted) < .01f; };
    const auto painted = [&](float x, float y) {
      return !adapter.Black(static_cast<int>(x * scale),
          static_cast<int>((y + stream->get_video_area_top()) * scale));
    };
    const float mid_x = expected.x + expected.width / 2;
    const float mid_y = expected.y + expected.height / 2;
    const float right = expected.x + expected.width, bottom = expected.y + expected.height;
    return close(stream->get_overlay_area_x(), expected.x) &&
           close(stream->get_overlay_area_y(), expected.y) &&
           close(stream->get_overlay_area_width(), expected.width) &&
           close(stream->get_overlay_area_height(), expected.height) &&
           painted(expected.x + 2, mid_y) == visible && painted(right - 2, mid_y) == visible &&
           painted(mid_x, expected.y + 2) == visible && painted(mid_x, bottom - 2) == visible &&
           !painted(expected.x - 2, mid_y) && !painted(right + 2, mid_y) &&
           !painted(mid_x, expected.y - 2) && !painted(mid_x, bottom + 2);
  };

  if (phase == "edit") {
    if (!card(kLegacy, false)) return Fail("legacy layout or hidden state was not applied");
    const auto main = crossdesk::ui::MainWindow::create();
    crossdesk::NetworkOverlayPresetAdapter presets(config, apply_layout);
    presets.Bind(main);
    presets.Reset(1);
    main->global<crossdesk::ui::NetworkOverlayPresets>().invoke_rename_preset(0, "Legacy layout");

    show_tools();
    click(830, 231);  // Tools > Show network status.
    click(16, 500);
    if (!card(kLegacy, true)) return Fail("the Tools row did not show the actual card");
    if (!open_settings()) return Fail("the Tools row did not open overlay settings");
    click(530, 212);  // Position and size > Edit.
    click(800, 569);  // Done.
    if (!stream->get_overlay_editable()) return Fail("the Edit control did not unlock resizing");

    const auto unchanged_time = fs::file_time_type::clock::now() - std::chrono::hours(1);
    fs::last_write_time(path, unchanged_time);
    const auto before_drag = fs::last_write_time(path);
    press(330, 300);
    window.dispatch_pointer_move_event(point(747.5f, 374.25f));
    adapter.Settle(1);
    if (!card(kMoved, true) || fs::last_write_time(path) != before_drag)
      return Fail("dragging must preview the real card without writing the profile");
    release(747.5f, 374.25f);
    if (!card(kMoved, true) || fs::last_write_time(path) == before_drag)
      return Fail("the move was not persisted on release");

    press(705.5f, 327.25f);  // Top-left corner, preserve the opposite corner.
    window.dispatch_pointer_move_event(point(695.5f, 320.25f));
    release(681.5f, 309.25f);
    press(837.5f, 509.25f);  // Bottom-right corner, preserve the new top left.
    window.dispatch_pointer_move_event(point(860.5f, 525.25f));
    release(887.5f, 547.25f);
    if (!card(kResized, true)) return Fail("the card did not resize around the opposite anchor");

    if (!presets.Commit(1) || !card(kResized, true) ||
        !config.GetActiveNetworkOverlayPreset().empty() ||
        config.GetNetworkOverlayPresets().front().name != "Legacy layout")
      return Fail("saving a concurrent preset rename reverted the live card layout");
  } else if (phase == "reopen") {
    if (!card(kResized, true)) return Fail("the visible card did not return at its exact saved rectangle");
    window.dispatch_scale_factor_change_event(2);
    window.dispatch_resize_event(slint::LogicalSize({640, 360}));
    adapter.Settle(1);
    if (!card({426, 82, 210, 242}, true, 2))
      return Fail("the card did not clamp inside the reduced logical viewport at 2x DPI");
    window.dispatch_scale_factor_change_event(1);
    window.dispatch_resize_event(slint::LogicalSize({1280, 720}));
    adapter.Settle(1);
    if (!card(kResized, true) || fs::last_write_time(path) != migrated)
      return Fail("the temporary viewport clamp overwrote the saved rectangle");

    if (!open_settings()) return Fail("cannot open the overlay settings to hide the card");
    click(520, 151);  // Settings > Show network status overlay.
    click(800, 569);
    if (!card(kResized, false)) return Fail("hiding from the settings dialog left a visible card");
  } else {
    if (!card(kResized, false)) return Fail("the hidden state or retained layout was lost on reopening");
    show_tools();
    click(830, 231);
    click(16, 500);
    if (!card(kResized, true)) return Fail("showing again did not restore the retained card rectangle");
  }
  std::cout << "Network overlay " << phase << " passed\n";
  return 0;
}
