// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <algorithm>
#include <functional>
#include <string_view>
#include <minirtc.h>
#include "file_transfer_pacer.h"

namespace crossdesk::file_transfer {

inline FilePacer::Network TransferNetwork(MiniRtcTraversalMode mode,
                                           const MiniRtcNetTrafficStats& report) {
  // Endpoints can change without a mode change after an ICE upgrade.
  std::hash<std::string_view> hash;
  const auto endpoint = [&hash](const auto& name) {
    return hash(std::string_view(name, std::find(name, name + sizeof(name), '\0') - name));
  };
  const auto key = (endpoint(report.local_endpoint) ^ (endpoint(report.remote_endpoint) << 1)) * 4 +
                   static_cast<unsigned>(mode);
  return {key, mode == MiniRtcTraversalLan, report.rtt_ms,
          report.video_outbound_stats.bitrate, report.video_inbound_stats.bitrate,
          report.video_inbound_stats.loss_rate,
          report.video_cwnd_dropped_frames + report.video_pacer_rejected_frames,
          report.video_target_delay_ms};
}

}  // namespace crossdesk::file_transfer
