#include "features/gallery/gallery_stream_settings.h"
#include "features/settings/bitrate_tiers.h"
#include "slint_render_test_platform.h"
#include "ui/model_update.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;
using crossdesk::ConfigCenter;
using Tier = ConfigCenter::BitrateTierConfig;
using crossdesk::ui::StreamWindow;

int Fail(const char* message) {
  std::cerr << message << '\n';
  return 1;
}

struct TempProfile {
  fs::path path = fs::temp_directory_path() /
      ("farlink_bitrate_drag_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  bool created = fs::create_directory(path);
  ~TempProfile() {
    std::error_code ignored;
    if (created) fs::remove_all(path, ignored);
  }
};

}  // namespace

int main() {
  TempProfile profile;
  if (!profile.created) return Fail("Could not create an isolated profile directory");
  const auto ini = (profile.path / "config.ini").string();
  // Legacy profile with a custom Auto label outside the first slot and a second Auto.
  std::ofstream(ini, std::ios::binary)
      << "[Settings]\nvideo_bitrate_tiers = [{\"name\":\"Studio\",\"mbps\":30},"
         "{\"name\":\"Balanced\",\"mbps\":14},{\"name\":\"Uncapped\",\"mbps\":0},"
         "{\"name\":\"Travel\",\"mbps\":8},{\"name\":\"Duplicate\",\"mbps\":0},"
         "{\"name\":\"Cinema\",\"mbps\":50}]\n";
  ConfigCenter config(ini);
  const Tier automatic{"Uncapped", 0}, studio{"Studio", 30}, balanced{"Balanced", 14};
  const Tier travel{"Travel", 8}, cinema{"Cinema", 50};
  const std::vector<Tier> original{automatic, studio, balanced, travel, cinema};
  if (config.GetBitrateTiers() != original) return Fail("Legacy Auto must be pinned without sorting the explicit rows");
  auto prefs = config.GetDesktopPreferences();
  prefs.default_bitrate_mbps = 8;
  if (config.SetDesktopPreferences(prefs) != 0 ||
      config.SetDeskHubStreamSettings({4, 30, 50}) != 0 ||
      config.SetVideoBitrateCapBps("studio-device", 30'000'000) != 0 ||
      config.SetVideoBitrateCapBps("auto-device", 0) != 0 ||
      config.SetVideoBitrateCapBps("cinema-device", 50'000'000) != 0) {
    return Fail("Could not seed the numeric selections");
  }

  auto platform = std::make_unique<RenderTestPlatform>();
  auto* backend = platform.get();
  slint::platform::set_platform(std::move(platform));
  auto stream = StreamWindow::create();
  auto& window = stream->window();
  auto& adapter = *backend->adapter;
  adapter.set_size(slint::PhysicalSize({1280, 720}));
  window.dispatch_window_active_changed_event(true);
  stream->show();
  stream->set_bitrate_cap_enabled(true);
  auto model = std::make_shared<slint::VectorModel<crossdesk::ui::BitrateTierEntry>>();
  stream->set_bitrate_tiers(model);
  const auto apply = [&](const ConfigCenter& source) {
    stream->set_bitrate_tier_revision(stream->get_bitrate_tier_revision() + 1);
    crossdesk::ui::UpdateModelRows(*model, crossdesk::BitrateTierRows(source));
    stream->set_bitrate_cap_index(crossdesk::BitrateTierIndex(*model, source.GetVideoBitrateCapBps("studio-device")));
  };
  crossdesk::BindBitrateTierEditor(stream, config, [&] { apply(config); });
  apply(config);
  const auto picker_origin = stream->get_video_area_top();
  const auto list_x = (stream->get_video_area_width() - 420) / 2 + 16;
  const auto list_y = picker_origin + (stream->get_video_area_height() - 440) / 2 + 48;
  const auto grip_at = [&](int row) { return slint::LogicalPosition({list_x + 17, list_y + 17 + row * 40}); };
  const auto pump = [&] { slint::platform::update_timers_and_animations(); adapter.Render(); };
  const auto press = [&](slint::LogicalPosition p) {
    window.dispatch_pointer_move_event(p);
    window.dispatch_pointer_press_event(p, slint::PointerEventButton::Left);
    pump();
  };
  const auto move = [&](slint::LogicalPosition p) { window.dispatch_pointer_move_event(p); pump(); };
  const auto release = [&](slint::LogicalPosition p) {
    window.dispatch_pointer_release_event(p, slint::PointerEventButton::Left);
    pump();
  };
  const auto click = [&](float x, float y) {
    const slint::LogicalPosition p({x, y});
    press(p);
    release(p);
  };
  const auto key = [&](const slint::SharedString& code) {
    window.dispatch_key_press_event(code);
    window.dispatch_key_release_event(code);
    pump();
  };
  const auto open_picker = [&] {
    stream->invoke_toggle_control_center_at(1280);
    if (!stream->get_control_center_open())
      return false;
    move(slint::LogicalPosition({1100, picker_origin + 84}));
    return true;
  };
  stream->set_fullscreen_transitioning(true);
  stream->invoke_toggle_control_center_at(1280);
  if (!stream->get_control_center_open()) return Fail("Control Center open request was lost during transition");
  stream->invoke_toggle_control_center_at(1280);
  stream->set_fullscreen_transitioning(false);
  const auto open_editor = [&] {
    if (!open_picker()) return false;
    // Submenu 1: 清晰度 header (24) + 5 presets + adaptive (168) + divider (9) +
    // 码率上限 header (24) (frame-rate section hidden when empty) + bitrate tiers + "自定义码率…" (28) + "编辑码率档位…".
    click(800, picker_origin + 6 + 65 + 6 + 24 + 168 + 9 + 24 + model->row_count() * 28 + 28 + 14);
    return stream->get_bitrate_editor_open();
  };
  const auto drag = [&](int source, slint::LogicalPosition target) {
    press(grip_at(source));
    move(target);
    release(target);
  };

  if (!open_editor()) return Fail("Quality flyout did not open the bitrate editor");
  int remote_presses = 0;
  stream->on_pointer_input([&](auto, auto kind, float, float) {
    if (kind == slint::PointerEventKind::Down) ++remote_presses;
  });
  drag(0, grip_at(3));
  if (config.GetBitrateTiers() != original) return Fail("Automatic must not be draggable");

  const auto insertion_mark = [&] {
    return adapter.Region(static_cast<int>(list_x + 60), static_cast<int>(list_y + 153), 180, 7);
  };
  const auto before_preview = insertion_mark();
  press(grip_at(1));
  move(grip_at(3));
  if (config.GetBitrateTiers() != original || insertion_mark() == before_preview) {
    return Fail("Drag must show an insertion mark without saving until release");
  }
  release(grip_at(3));
  const std::vector<Tier> middle{automatic, balanced, travel, studio, cinema};
  if (config.GetBitrateTiers() != middle || stream->get_bitrate_cap_index() != 3) {
    return Fail("Release must insert between rows and keep selecting the same 30 Mbps cap");
  }

  drag(4, slint::LogicalPosition({list_x + 17, list_y - 60}));
  const std::vector<Tier> top{automatic, cinema, balanced, travel, studio};
  if (config.GetBitrateTiers() != top) return Fail("Dragging above the list must stop below Auto");
  drag(2, slint::LogicalPosition({list_x + 17, list_y + 300}));
  const std::vector<Tier> bottom{automatic, cinema, travel, studio, balanced};
  if (config.GetBitrateTiers() != bottom) return Fail("Dragging below the list must stop at the last row");

  press(grip_at(1));
  move(grip_at(4));
  window.dispatch_pointer_exit_event();
  move(grip_at(4));
  release(grip_at(4));
  press(grip_at(4));
  move(grip_at(1));
  key(slint::platform::key_codes::Escape);
  move(grip_at(2));
  release(grip_at(2));
  if (config.GetBitrateTiers() != bottom || !stream->get_bitrate_editor_open() || remote_presses != 0) {
    return Fail("Canceled drags must discard preview and keep the editor active without leaking remote input");
  }
  // A short movement within the grip never persists a reorder.
  drag(1, slint::LogicalPosition({list_x + 17, grip_at(1).y + 2}));
  ConfigCenter reloaded(ini);
  if (reloaded.GetBitrateTiers() != bottom || reloaded.GetDesktopPreferences().default_bitrate_mbps != 8 ||
      reloaded.GetVideoBitrateCapBps("unlisted-device") != 8'000'000 ||
      reloaded.GetVideoBitrateCapBps("studio-device") != 30'000'000 ||
      reloaded.GetVideoBitrateCapBps("cinema-device") != 50'000'000 ||
      reloaded.GetVideoBitrateCapBps("auto-device") != 0) {
    return Fail("Reload must keep the reordered names, numeric cap values and Auto override");
  }
  const auto gallery = reloaded.GetDeskHubStreamSettings();
  if (gallery.resolution != 4 || gallery.frame_rate != 30 || gallery.bandwidth_mbps != 50)
    return Fail("Reordering stream tiers must preserve the DeskHub bandwidth and stream preferences");
  apply(reloaded);
  if (stream->get_bitrate_cap_index() != 3 || crossdesk::BitrateTierIndex(*model, 0) != 0) {
    return Fail("Reloaded selections must resolve to their new positions");
  }

  const auto dialog_bottom = list_y + 440 - 48;
  const auto dialog_left = list_x - 16;
  const auto row_right = list_x + 420 - 32 - 16;
  click(dialog_left + 360, dialog_bottom - 32);  // Done
  if (stream->get_bitrate_editor_open() || !open_editor()) return Fail("Could not reopen the editor");
  click(dialog_left + 373, dialog_bottom - 97);  // Add the preset 50 Mbps custom row.
  const auto custom = config.GetBitrateTiers();
  if (custom.size() != 6 || custom.back().mbps != 50 ||
      !std::equal(bottom.begin(), bottom.end(), custom.begin())) {
    return Fail("Adding a tier after drag must keep the earlier order");
  }
  click(row_right - 80, grip_at(2).y);  // +2 at the moved 8 Mbps row
  if (config.GetBitrateTiers()[2] != Tier{"Travel", 10}) return Fail("Editing must apply to the moved tier");
  click(row_right - 32, grip_at(1).y);  // Delete the moved Cinema row
  if (config.GetBitrateTiers() != std::vector<Tier>{automatic, {"Travel", 10}, studio, balanced, custom.back()}) {
    return Fail("Deleting must remove the moved row without rearranging the rest");
  }
  click(dialog_left + 62, dialog_bottom - 32);  // Restore defaults
  if (config.GetBitrateTiers().size() != 4 || config.GetBitrateTiers()[1].mbps != 30 ||
      config.GetBitrateTiers()[2].mbps != 14 || config.GetBitrateTiers()[3].mbps != 8) {
    return Fail("Restore defaults must restore the default tier order");
  }

  click(grip_at(1).x, grip_at(1).y);
  key(slint::platform::key_codes::DownArrow);
  key(slint::platform::key_codes::DownArrow);
  auto scroll_tiers = config.GetBitrateTiers();
  if (scroll_tiers[1].mbps != 14 || scroll_tiers[2].mbps != 8 || scroll_tiers[3].mbps != 30 ||
      stream->get_bitrate_cap_index() != 3) {
    return Fail("Repeated Down must keep moving the same focused tier");
  }
  for (int mbps = 41; mbps <= 48; ++mbps) scroll_tiers.push_back({std::to_string(mbps), mbps});
  if (config.SetBitrateTiers(scroll_tiers) != 0) return Fail("Could not seed enough tiers to scroll");
  apply(config);
  const slint::LogicalPosition bottom_edge({grip_at(1).x, list_y + 260});
  press(grip_at(1));
  move(bottom_edge);
  adapter.Settle(40);
  release(bottom_edge);
  std::rotate(scroll_tiers.begin() + 1, scroll_tiers.begin() + 2, scroll_tiers.end());
  if (config.GetBitrateTiers() != scroll_tiers)
    return Fail("Dragging at the bottom edge must scroll to tiers outside the initial viewport");

  // Custom bitrate modal (1-500 Mbps) + per-device ConfigCenter persistence.
  stream->set_bitrate_editor_open(false);
  config.SetBitrateTiers(original);
  apply(config);
  stream->set_bitrate_cap_enabled(true);
  bool custom_cb_enabled = false;
  int custom_cb_mbps = 0;
  stream->on_apply_custom_bitrate([&](bool enabled, int mbps) {
    custom_cb_enabled = enabled;
    custom_cb_mbps = mbps;
  });
  open_picker();
  click(800, picker_origin + 6 + 65 + 6 + 24 + 168 + 9 + 24 + model->row_count() * 28 + 14);
  if (!stream->get_custom_bitrate_open())
    return Fail("Quality flyout did not open the custom bitrate modal");
  adapter.Settle(5);
  // Click the 200M quick-preset chip (5th of 6 equal chips inside the centered 416x316 modal).
  const float cb_left = (stream->get_video_area_width() - 416.0f) * 0.5f;
  const float cb_y = picker_origin + (stream->get_video_area_height() - 316.0f) * 0.5f;
  click(cb_left + 18.0f + 4.5f * ((416.0f - 36.0f) / 6.0f), cb_y + 184.0f + 13.0f);
  if (!custom_cb_enabled || custom_cb_mbps != 200 ||
      !stream->get_custom_bitrate_enabled() || stream->get_custom_bitrate_mbps() != 200) {
    return Fail("Clicking 200M quick preset in custom bitrate modal must commit 200 Mbps");
  }
  key(slint::platform::key_codes::Escape);
  if (stream->get_custom_bitrate_open())
    return Fail("Escape must close the custom bitrate modal");
  if (config.SetCustomBitrateEnabled("dev-1", true) != 0 ||
      config.SetCustomBitrateMbps("dev-1", 250) != 0 ||
      config.SetVideoBitrateCapBps("dev-1", 250'000'000) != 0) {
    return Fail("ConfigCenter must persist custom bitrate >100 Mbps up to 500 Mbps");
  }
  if (config.SetCustomBitrateMbps("dev-1", 501) == 0 ||
      config.SetVideoBitrateCapBps("dev-1", 501'000'000) == 0) {
    return Fail("ConfigCenter must reject custom bitrates > 500 Mbps");
  }
  crossdesk::ConfigCenter reloaded_custom(ini);
  if (!reloaded_custom.IsCustomBitrateEnabled("dev-1") ||
      reloaded_custom.GetCustomBitrateMbps("dev-1") != 250 ||
      reloaded_custom.GetVideoBitrateCapBps("dev-1") != 250'000'000) {
    return Fail("Reloaded ConfigCenter must restore custom bitrate enabled and 250 Mbps");
  }
  std::cout << "Bitrate editor drag, bounds, custom bitrate modal and reload passed\n";
}
