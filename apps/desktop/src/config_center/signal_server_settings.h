/*
 * @Author: DI JUNKUN
 * @Date: 2026-10-09
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _SIGNAL_SERVER_SETTINGS_H_
#define _SIGNAL_SERVER_SETTINGS_H_

#include <string>

#include "config_center.h"

namespace crossdesk {

struct SignalServerSettings {
  bool self_hosted;
  std::string host;
  int port;
  std::string ca_cert_path;

  bool operator==(const SignalServerSettings& other) const {
    return self_hosted == other.self_hosted && host == other.host &&
           port == other.port && ca_cert_path == other.ca_cert_path;
  }
  bool operator!=(const SignalServerSettings& other) const { return !(*this == other); }
};

// Include the identity namespace as well as the effective endpoint. Editing
// an inactive self-hosted endpoint must not disconnect the public server.
inline SignalServerSettings GetSignalServerSettings(const ConfigCenter& config) {
  const auto endpoint = config.GetActiveSignalEndpoint();
  return {config.IsSelfHosted(), endpoint.host, endpoint.port, endpoint.ca_cert_path};
}

}  // namespace crossdesk

#endif