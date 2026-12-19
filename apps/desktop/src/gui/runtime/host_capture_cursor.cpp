/*
 * Copyright (c) 2026 Farlink contributors
 * SPDX-License-Identifier: GPL-3.0-only
 */

#include "runtime/cursor_mode_host.h"

#ifdef __APPLE__
#include <TargetConditionals.h>
#endif

namespace crossdesk {

bool HostCursorModeCaptureSupported() {
#if defined(_WIN32)
  return true;
#elif defined(__APPLE__) && TARGET_OS_MAC
  return true;
#else
  return false;
#endif
}

}  // namespace crossdesk
