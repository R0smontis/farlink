/*
 * @Author: Farlink contributors
 * @Date: 2026-12-16
 * Copyright (c) 2026 by Farlink contributors.
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * Clean no-op backend for platforms without a host annotation overlay
 * implementation (Linux). The host still accepts annotation messages over
 * the wire; they simply have no visible effect.
 */

#include "platform/host_annotation_overlay.h"

namespace crossdesk {

void HostAnnotationAddStroke(int, int, int, int,
                             const HostAnnotationStroke&) {}

void HostAnnotationUndo() {}

void HostAnnotationClear() {}

}  // namespace crossdesk
