/*
 * @Author: DI JUNKUN
 * @Date: 2026-09-04
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _CURSOR_STATE_PROVIDER_H_
#define _CURSOR_STATE_PROVIDER_H_

#include <memory>
#include <string>
#include <vector>

#include <remote_action.h>

#include "display_info.h"

namespace crossdesk {

// Samples the cursor that is currently displayed by the controlled desktop
// and converts platform-specific cursor handles to protocol cursor shapes.
class CursorStateProvider {
 public:
  CursorStateProvider();
  ~CursorStateProvider();

  CursorStateProvider(const CursorStateProvider&) = delete;
  CursorStateProvider& operator=(const CursorStateProvider&) = delete;

#if defined(__APPLE__) || defined(_WIN32)
  // Position and OS visibility only. Never access AppKit cursor artwork or
  // perform a desktop/device enumeration from the motion sampler.
  static bool SampleMotion(const std::vector<DisplayInfo>& displays, CursorState* state);
#endif

  bool Sample(const std::vector<DisplayInfo>& displays,
              int preferred_display, CursorState* state,
              std::string* encoded_image_b64 = nullptr);

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace crossdesk

#endif