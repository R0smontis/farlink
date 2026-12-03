/*
 * @Author: Farlink contributors
 * @Date: 2026-12-02
 * Copyright (c) 2026 by Farlink contributors.
 * SPDX-License-Identifier: GPL-3.0-only
 */

#ifndef _LAN_MEDIA_PLAN_H_
#define _LAN_MEDIA_PLAN_H_

#include <cstddef>

namespace crossdesk::lan {

// Only hosts publish local display tracks. MiniRTC creates the video m-line
// independently of sender SSRCs, including for captureless controllers.
inline std::size_t VideoStreamCountForSession(bool host,
                                              std::size_t local_displays) {
  return host ? local_displays : 0;
}

}  // namespace crossdesk::lan

#endif
