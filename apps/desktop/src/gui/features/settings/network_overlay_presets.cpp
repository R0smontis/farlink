/*
 * @Author: Farlink contributors
 * @Date: 2026-11-29
 * Copyright (c) 2026 by Farlink contributors.
 * SPDX-License-Identifier: GPL-3.0-only
 */

#include "features/settings/network_overlay_presets.h"

#include <algorithm>
#include <cstddef>
#include <utility>

#include "localization.h"
#include "ui/model_update.h"

namespace crossdesk {
namespace {

slint::SharedString UiText(const std::string& value) {
  return slint::SharedString(value);
}

std::string PresetSummary(const ConfigCenter::NetworkOverlayConfig& config) {
  int fields = 0;
  for (const bool shown :
       {config.show_clock, config.show_transport, config.show_fps,
        config.show_bitrate, config.show_rtt, config.show_frame_latency,
        config.show_loss, config.show_resolution_tier, config.show_codec,
        config.show_endpoints}) {
    if (shown) ++fields;
  }
  return std::to_string(config.width) + " × " + std::to_string(config.height) +
         " · " + std::to_string(config.opacity_percent) + "% · " +
         std::to_string(fields) + "/10";
}

}  // namespace

NetworkOverlayPresetAdapter::NetworkOverlayPresetAdapter(
    ConfigCenter& config, ApplyLayout apply_layout)
    : config_(config), apply_layout_(std::move(apply_layout)) {}

void NetworkOverlayPresetAdapter::Bind(
    const slint::ComponentHandle<ui::MainWindow>& window) {
  window_ = slint::ComponentWeakHandle<ui::MainWindow>(window);
  if (!rows_) {
    rows_ = std::make_shared<slint::VectorModel<ui::NetworkOverlayPresetRow>>();
  }
  auto& presets = window->global<ui::NetworkOverlayPresets>();
  presets.set_rows(rows_);
  presets.set_max_presets(
      static_cast<int>(ConfigCenter::kMaxNetworkOverlayPresets));
  presets.on_create_preset(
      [this](slint::SharedString name) { CreatePreset(std::string(name)); });
  presets.on_rename_preset([this](int index, slint::SharedString name) {
    RenamePreset(index, std::string(name));
  });
  presets.on_replace_preset([this](int index) { ReplacePreset(index); });
  presets.on_activate_preset([this](int index) { ActivatePreset(index); });
  presets.on_remove_preset([this](int index) { RemovePreset(index); });
  bound_ = true;
}

void NetworkOverlayPresetAdapter::SetLanguage(int language_index) {
  language_index_ = language_index;
}

std::string NetworkOverlayPresetAdapter::Tr(const char* key) const {
  const auto& value = localization::Literal(key, language_index_);
  return value.empty() ? std::string(key) : value;
}

void NetworkOverlayPresetAdapter::SetError(const std::string& message) {
  error_ = message;
  Publish();
}

bool NetworkOverlayPresetAdapter::HasDraftName(const std::string& name) const {
  return std::any_of(draft_.begin(), draft_.end(),
                     [&name](const auto& preset) { return preset.name == name; });
}

std::string NetworkOverlayPresetAdapter::NextPresetName() const {
  const std::string prefix = Tr("预设");
  for (int number = 1; number <= static_cast<int>(draft_.size()) + 2; ++number) {
    std::string candidate = prefix + " " + std::to_string(number);
    if (!HasDraftName(candidate)) return candidate;
  }
  return prefix;
}

void NetworkOverlayPresetAdapter::Publish() {
  if (!bound_ || !rows_) return;
  const auto window = window_.lock();
  if (!window.has_value()) return;
  std::vector<ui::NetworkOverlayPresetRow> rows;
  rows.reserve(draft_.size());
  int active_index = -1;
  for (size_t index = 0; index < draft_.size(); ++index) {
    rows.push_back({UiText(draft_[index].name),
                    UiText(PresetSummary(draft_[index].config))});
    if (draft_[index].name == active_) active_index = static_cast<int>(index);
  }
  ui::UpdateModelRows(*rows_, std::move(rows));
  auto& presets = (*window)->global<ui::NetworkOverlayPresets>();
  presets.set_rows(rows_);
  presets.set_active_index(active_index);
  presets.set_error(UiText(error_));
  presets.set_suggested_name(UiText(NextPresetName()));
}

void NetworkOverlayPresetAdapter::Reset(int language_index) {
  SetLanguage(language_index);
  draft_ = config_.GetNetworkOverlayPresets();
  active_ = config_.GetActiveNetworkOverlayPreset();
  if (draft_.empty()) {
    // ConfigCenter repairs this on load/commit; keep the UI coherent if a
    // partially initialized profile is ever observed.
    draft_.push_back({ConfigCenter::kDefaultNetworkOverlayPresetName,
                      config_.GetNetworkOverlayConfig()});
    active_ = ConfigCenter::kDefaultNetworkOverlayPresetName;
  }
  if (!active_.empty() && !HasDraftName(active_)) active_.clear();
  original_active_ = active_;
  dirty_ = false;
  apply_requested_ = false;
  error_.clear();
  if (!bound_) return;
  if (const auto window = window_.lock(); window.has_value()) {
    auto& presets = (*window)->global<ui::NetworkOverlayPresets>();
    presets.set_max_presets(
        static_cast<int>(ConfigCenter::kMaxNetworkOverlayPresets));
    presets.set_title(UiText(Tr("网络状态框预设")));
    presets.set_create(UiText(Tr("从当前布局新建")));
    presets.set_rename(UiText(Tr("修改名称")));
    presets.set_replace(UiText(Tr("用当前布局替换")));
    presets.set_apply(UiText(Tr("应用布局")));
    presets.set_active(UiText(Tr("使用中")));
    presets.set_remove(UiText(Tr("删除")));
    presets.set_empty(UiText(Tr("暂无预设")));
    presets.set_name_placeholder(UiText(Tr("预设名称")));
    presets.set_save(UiText(Tr("保存")));
    presets.set_cancel(UiText(Tr("取消")));
    presets.set_preset_prefix(UiText(Tr("预设")));
    presets.set_delete_confirm(UiText(Tr("删除预设？")));
    presets.set_max_error(UiText(Tr("最多 8 个预设")));
    presets.set_empty_name_error(UiText(Tr("预设名称不能为空")));
    presets.set_duplicate_error(UiText(Tr("已存在同名预设")));
    presets.set_reset_token(presets.get_reset_token() + 1);
  }
  Publish();
}

bool NetworkOverlayPresetAdapter::Commit(int language_index) {
  SetLanguage(language_index);
  if (!dirty_) return true;
  if (draft_.empty()) {
    // Never persist an empty picker. The current layout becomes the default.
    draft_.push_back({ConfigCenter::kDefaultNetworkOverlayPresetName,
                      config_.GetNetworkOverlayConfig()});
    active_ = ConfigCenter::kDefaultNetworkOverlayPresetName;
  }
  std::vector<ConfigCenter::NetworkOverlayPreset> normalized;
  normalized.reserve(draft_.size());
  for (auto preset : draft_) {
    auto name = ConfigCenter::NormalizeNetworkOverlayPresetName(preset.name);
    if (name.empty()) {
      SetError(Tr("预设名称不能为空"));
      return false;
    }
    const bool duplicate =
        std::any_of(normalized.begin(), normalized.end(),
                    [&name](const auto& entry) { return entry.name == name; });
    if (duplicate) {
      SetError(Tr("已存在同名预设"));
      return false;
    }
    preset.name = std::move(name);
    normalized.push_back(std::move(preset));
  }
  const auto before = config_.GetNetworkOverlayConfig();
  const auto current_active = config_.GetActiveNetworkOverlayPreset();
  // Another window can edit the live layout while this draft is open. Only
  // an explicit selection may replace that layout when these settings save.
  auto active = apply_requested_ || current_active == original_active_
                    ? active_ : current_active;
  const auto selected = std::find_if(normalized.begin(), normalized.end(),
      [&active](const auto& preset) { return preset.name == active; });
  if (selected == normalized.end() ||
      (!apply_requested_ && (current_active.empty() || !(selected->config == before))))
    active.clear();
  if (config_.SetNetworkOverlayPresetState(normalized, active) != 0) {
    SetError(Tr("保存失败，请重试"));
    return false;
  }
  const auto after = config_.GetNetworkOverlayConfig();
  if (!(before == after) && apply_layout_) apply_layout_(after);
  draft_ = config_.GetNetworkOverlayPresets();
  active_ = config_.GetActiveNetworkOverlayPreset();
  original_active_ = active_;
  dirty_ = false;
  apply_requested_ = false;
  error_.clear();
  Publish();
  return true;
}

void NetworkOverlayPresetAdapter::CreatePreset(const std::string& name) {
  if (draft_.size() >= ConfigCenter::kMaxNetworkOverlayPresets) {
    SetError(Tr("最多 8 个预设"));
    return;
  }
  const auto normalized = ConfigCenter::NormalizeNetworkOverlayPresetName(name);
  if (normalized.empty()) {
    SetError(Tr("预设名称不能为空"));
    return;
  }
  if (HasDraftName(normalized)) {
    SetError(Tr("已存在同名预设"));
    return;
  }
  draft_.push_back({normalized, config_.GetNetworkOverlayConfig()});
  active_ = normalized;
  dirty_ = true;
  apply_requested_ = true;
  error_.clear();
  Publish();
}

void NetworkOverlayPresetAdapter::RenamePreset(int index,
                                               const std::string& name) {
  if (index < 0 || index >= static_cast<int>(draft_.size())) return;
  const auto normalized = ConfigCenter::NormalizeNetworkOverlayPresetName(name);
  if (normalized.empty()) {
    SetError(Tr("预设名称不能为空"));
    return;
  }
  bool duplicate = false;
  for (size_t i = 0; i < draft_.size(); ++i) {
    if (static_cast<int>(i) != index && draft_[i].name == normalized) {
      duplicate = true;
      break;
    }
  }
  if (duplicate) {
    SetError(Tr("已存在同名预设"));
    return;
  }
  const std::string previous = draft_[index].name;
  draft_[index].name = normalized;
  if (active_ == previous) active_ = normalized;
  dirty_ = true;
  error_.clear();
  Publish();
}

void NetworkOverlayPresetAdapter::ReplacePreset(int index) {
  if (index < 0 || index >= static_cast<int>(draft_.size())) return;
  draft_[index].config = config_.GetNetworkOverlayConfig();
  dirty_ = true;
  error_.clear();
  Publish();
}

void NetworkOverlayPresetAdapter::ActivatePreset(int index) {
  if (index < 0 || index >= static_cast<int>(draft_.size())) return;
  active_ = draft_[index].name;
  dirty_ = true;
  apply_requested_ = true;
  error_.clear();
  Publish();
}

void NetworkOverlayPresetAdapter::RemovePreset(int index) {
  if (index < 0 || index >= static_cast<int>(draft_.size())) return;
  const std::string removed = draft_[index].name;
  draft_.erase(draft_.begin() + index);
  if (active_ == removed) {
    active_.clear();
    apply_requested_ = false;
  }
  dirty_ = true;
  if (draft_.empty()) {
    // Keep one meaningful default instead of an unusable empty picker.
    draft_.push_back({ConfigCenter::kDefaultNetworkOverlayPresetName,
                      config_.GetNetworkOverlayConfig()});
    active_ = ConfigCenter::kDefaultNetworkOverlayPresetName;
  }
  error_.clear();
  Publish();
}

}  // namespace crossdesk
