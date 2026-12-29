// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <CoreVideo/CoreVideo.h>
#include <functional>

namespace crossdesk::core_detail {

// Start compiling the conversion pipeline while the media session connects.
void PrepareSdr444Metal();

// False leaves conversion to the existing VideoToolbox transfer session.
// On success both pixel buffers are retained through completion. The
// caller must wait for a successful completion before reading destination.
bool SubmitSdr444Metal(CVPixelBufferRef source, CVPixelBufferRef destination,
                       std::function<void(bool)> completion);

}  // namespace crossdesk::core_detail
