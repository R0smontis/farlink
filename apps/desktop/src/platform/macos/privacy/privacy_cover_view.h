/*
 * @Author: DI JUNKUN
 * @Date: 2026-09-13
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _PRIVACY_COVER_VIEW_H_
#define _PRIVACY_COVER_VIEW_H_

#import <AppKit/AppKit.h>

#include <cstdint>

namespace crossdesk {
// Custom cover payloads remain local to the native overlay and never enter
// the session protocol.
NSView* CreateMacPrivacyCoverView(NSRect frame, NSString* hint, bool allow_local_unlock = true,
                                  bool black_screen = false, int cover_style = 0,
                                  NSScreen* screen = nil,
                                  std::uint32_t cover_color_rgb = 0,
                                  NSString* cover_image_path = nil);
bool UpdateMacPrivacyCoverView(NSView* view, NSString* hint, bool allow_local_unlock,
                               bool black_screen = false, int cover_style = 0,
                               std::uint32_t cover_color_rgb = 0,
                               NSString* cover_image_path = nil);
}

#endif
