/*
 * @Author: Farlink contributors
 * @Date: 2026-11-29
 * Copyright (c) 2026 by Farlink contributors.
 * SPDX-License-Identifier: GPL-3.0-only
 */

#ifndef _INPUT_ADMISSION_H_
#define _INPUT_ADMISSION_H_

namespace crossdesk {

// Wire input needs a usable peer and an explicit non-view-only session.
// watch_only_ is the admission latch: the watch toggle closes it only after
// the held-key/button releases have been sent, and opens it again before the
// same flush on the way back to control.
inline bool SessionAcceptsRemoteInput(bool has_peer, bool closing,
                                      bool watch_only, bool connected) {
  return has_peer && !closing && !watch_only && connected;
}

// The source of a non-release event must still own control. Group followers
// legitimately receive input with control_mouse_ false, so this stricter gate
// applies only to the controlled leader/source, never to each follower.
inline bool SessionAcceptsControlInput(bool has_peer, bool closing,
                                       bool watch_only, bool connected,
                                       bool control_mouse) {
  return SessionAcceptsRemoteInput(has_peer, closing, watch_only, connected) &&
         control_mouse;
}

}  // namespace crossdesk

#endif
