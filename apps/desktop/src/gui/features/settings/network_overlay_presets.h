/*
 * @Author: Farlink contributors
 * @Date: 2026-11-29
 * Copyright (c) 2026 by Farlink contributors.
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * Transactional draft of the named network-overlay presets shown in global
 * Settings. The effective overlay config stays in ConfigCenter untouched until
 * Commit(); Reset() discards the draft and re-reads the persisted state. Both
 * paths leave stats visibility alone. Only a change to the effective layout
 * is published to the open stream windows.
 */

#ifndef FARLINK_GUI_FEATURES_SETTINGS_NETWORK_OVERLAY_PRESETS_H_
#define FARLINK_GUI_FEATURES_SETTINGS_NETWORK_OVERLAY_PRESETS_H_

#include <functional>
#include <memory>
#include <string>
#include <vector>

#include <slint.h>

#include "config_center.h"
#include "crossdesk_ui.h"

namespace crossdesk {

class NetworkOverlayPresetAdapter {
 public:
  // Receives a layout that Commit() just made effective, so open stream
  // windows can follow it. Never called by Reset() or by draft-only actions.
  using ApplyLayout =
      std::function<void(const ConfigCenter::NetworkOverlayConfig&)>;

  NetworkOverlayPresetAdapter(ConfigCenter& config, ApplyLayout apply_layout);

  // Binds the global `NetworkOverlayPresets` model and callbacks once. Safe to
  // call repeatedly; the latest window handle wins.
  void Bind(const slint::ComponentHandle<ui::MainWindow>& window);

  // Discards the draft and reloads persisted presets and the active name.
  void Reset(int language_index);

  // Validates and persists the draft (presets + active selection + effective
  // layout for an active preset). Returns false and leaves the draft intact
  // when a name is empty/duplicated or ConfigCenter cannot write.
  bool Commit(int language_index);

 private:
  void SetLanguage(int language_index);
  void Publish();
  void SetError(const std::string& message);
  void CreatePreset(const std::string& name);
  void RenamePreset(int index, const std::string& name);
  void ReplacePreset(int index);
  void ActivatePreset(int index);
  void RemovePreset(int index);
  std::string NextPresetName() const;
  std::string Tr(const char* key) const;
  bool HasDraftName(const std::string& name) const;

  ConfigCenter& config_;
  ApplyLayout apply_layout_;
  slint::ComponentWeakHandle<ui::MainWindow> window_;
  std::shared_ptr<slint::VectorModel<ui::NetworkOverlayPresetRow>> rows_;
  std::vector<ConfigCenter::NetworkOverlayPreset> draft_;
  std::string active_;
  std::string original_active_;
  bool dirty_ = false;
  bool apply_requested_ = false;
  std::string error_;
  int language_index_ = 0;
  bool bound_ = false;
};

}  // namespace crossdesk

#endif  // FARLINK_GUI_FEATURES_SETTINGS_NETWORK_OVERLAY_PRESETS_H_
