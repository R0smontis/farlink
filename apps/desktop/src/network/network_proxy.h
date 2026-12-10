#pragma once

#include <string>
#include <string_view>

#include "config_center.h"

namespace crossdesk::network {

struct ProxyRoute {
  MiniRtcProxyMode mode = MiniRtcProxyDirect;
  std::string host;
  int port = 0;
};

// The URL is the actual HTTPS or WSS destination. An unsupported system
// configuration is distinct from a direct route, and must never fall back.
ProxyRoute ResolveProxy(const ConfigCenter::NetworkProxy& proxy, std::string_view url);
MiniRtcProxyMode ApplySignalingProxy(MiniRtcPeerPtr* peer, const ConfigCenter::NetworkProxy& proxy,
                                     std::string_view address, int port);

}  // namespace crossdesk::network
