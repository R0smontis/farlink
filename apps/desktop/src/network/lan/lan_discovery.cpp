#include "lan_discovery.h"

#include <algorithm>
#include <charconv>
#include <cstring>
#include <map>
#include <string_view>
#include <system_error>
#include <utility>

#include "rd_log.h"

#ifdef _WIN32
// Winsock must precede windows.h; the networking headers need its types.
// clang-format off
#include <winsock2.h>
#include <windows.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <netioapi.h>
// clang-format on
#else
#include <arpa/inet.h>
#include <cerrno>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#ifdef __APPLE__
#include <net/if_dl.h>
#include <net/if_types.h>
#endif
#endif

namespace crossdesk::lan {
namespace {

constexpr size_t kMaxDatagramsPerPoll = 64;
constexpr size_t kMaxPeers = 128;
constexpr size_t kMaxEndpointsPerPeer = 4;
#ifdef _WIN32
using SocketHandle = SOCKET;
constexpr SocketHandle kInvalidSocket = INVALID_SOCKET;
int CloseSocket(SocketHandle fd) { return closesocket(fd); }
bool WouldBlock() { return WSAGetLastError() == WSAEWOULDBLOCK; }
int SocketError() { return WSAGetLastError(); }
#else
using SocketHandle = int;
constexpr SocketHandle kInvalidSocket = -1;
int CloseSocket(SocketHandle fd) { return close(fd); }
bool WouldBlock() { return errno == EAGAIN || errno == EWOULDBLOCK; }
int SocketError() { return errno; }
#endif

void Store16(uint8_t* at, uint16_t value) {
  at[0] = static_cast<uint8_t>(value & 0xff);
  at[1] = static_cast<uint8_t>(value >> 8);
}
uint16_t Load16(const uint8_t* at) {
  return static_cast<uint16_t>(at[0] | (at[1] << 8));
}

// Whole-character UTF-8 truncation: never split a multi-byte sequence.
std::string TruncateUtf8(const std::string& text, size_t limit) {
  if (text.size() <= limit) return text;
  size_t end = limit;
  while (end > 0 && (static_cast<uint8_t>(text[end]) & 0xc0) == 0x80) --end;
  // text[end] is a leading byte only when the sequence fits entirely.
  const uint8_t lead = static_cast<uint8_t>(text[end]);
  size_t width = 1;
  if ((lead & 0x80) == 0)
    width = 1;
  else if ((lead & 0xe0) == 0xc0)
    width = 2;
  else if ((lead & 0xf0) == 0xe0)
    width = 3;
  else if ((lead & 0xf8) == 0xf0)
    width = 4;
  if (end + width > limit) return text.substr(0, end);
  return text.substr(0, limit);
}

// Field must contain a NUL terminator within its fixed capacity; the content
// is the byte range before the first NUL.
bool PaddedField(const uint8_t* at, size_t capacity, size_t& length) {
  const void* nul = memchr(at, 0, capacity);
  if (!nul) return false;
  length = static_cast<const uint8_t*>(nul) - at;
  return true;
}

#ifdef _WIN32
struct WinsockSession {
  WinsockSession() {
    WSADATA data{};
    if (WSAStartup(MAKEWORD(2, 2), &data) == 0) owned = true;
  }
  ~WinsockSession() {
    if (owned) WSACleanup();
  }
  bool owned = false;
};
WinsockSession& Winsock() {
  static WinsockSession session;
  return session;
}
#endif

// One up IPv4 interface address. `physical` follows the same rule as
// LocalIpInterfaces: real hardware only (Ethernet/Wi-Fi on macOS and Windows,
// a device-backed netdev on Linux). Virtual adapters, VPN/overlay interfaces,
// bridges and loopback are never physical, so an overlay beacon can never
// displace a native path.
struct Ipv4Interface {
  in_addr address{};
  in_addr mask{};
  in_addr broadcast{};
  bool physical = false;
  bool loopback = false;
};

std::vector<Ipv4Interface> EnumerateIpv4Interfaces() {
  std::vector<Ipv4Interface> result;
#ifdef _WIN32
  ULONG bytes = 16384;
  std::vector<unsigned char> buffer(bytes);
  auto* adapters = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.data());
  ULONG code = GetAdaptersAddresses(
      AF_INET,
      GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER |
          GAA_FLAG_SKIP_ANYCAST,
      nullptr, adapters, &bytes);
  if (code == ERROR_BUFFER_OVERFLOW) {
    buffer.resize(bytes);
    adapters = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.data());
    code = GetAdaptersAddresses(
        AF_INET,
        GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER |
            GAA_FLAG_SKIP_ANYCAST,
        nullptr, adapters, &bytes);
  }
  if (code != NO_ERROR) return result;
  for (auto* a = adapters; a; a = a->Next) {
    if (a->OperStatus != IfOperStatusUp) continue;
    const bool loopback = a->IfType == IF_TYPE_SOFTWARE_LOOPBACK;
    bool physical = false;
    if (!loopback &&
        (a->IfType == IF_TYPE_ETHERNET_CSMACD ||
         a->IfType == IF_TYPE_IEEE80211) &&
        a->PhysicalAddressLength != 0) {
      MIB_IF_ROW2 row{};
      row.InterfaceLuid = a->Luid;
      physical = GetIfEntry2(&row) == NO_ERROR &&
                 row.InterfaceAndOperStatusFlags.HardwareInterface;
    }
    for (auto* u = a->FirstUnicastAddress; u; u = u->Next) {
      if (!u->Address.lpSockaddr ||
          u->Address.lpSockaddr->sa_family != AF_INET ||
          (u->DadState != IpDadStatePreferred &&
           u->DadState != IpDadStateDeprecated))
        continue;
      const auto* sin =
          reinterpret_cast<const sockaddr_in*>(u->Address.lpSockaddr);
      Ipv4Interface entry;
      entry.address = sin->sin_addr;
      entry.physical = physical;
      entry.loopback = loopback;
      ULONG raw_mask = 0;
      if (ConvertLengthToIpv4Mask(u->OnLinkPrefixLength, &raw_mask) ==
              NO_ERROR &&
          raw_mask != 0) {
        entry.mask.s_addr = raw_mask;
        entry.broadcast.s_addr = entry.address.s_addr | ~raw_mask;
      } else {
        entry.broadcast.s_addr = htonl(0xffffffff);
      }
      result.push_back(entry);
    }
  }
#else
  ifaddrs* list = nullptr;
  if (getifaddrs(&list) != 0) return result;
  for (auto* a = list; a; a = a->ifa_next) {
    if (!a->ifa_addr || a->ifa_addr->sa_family != AF_INET ||
        !(a->ifa_flags & IFF_UP))
      continue;
    Ipv4Interface entry;
    entry.loopback = (a->ifa_flags & IFF_LOOPBACK) != 0;
    entry.address =
        reinterpret_cast<const sockaddr_in*>(a->ifa_addr)->sin_addr;
    if (a->ifa_netmask && a->ifa_netmask->sa_family == AF_INET)
      entry.mask =
          reinterpret_cast<const sockaddr_in*>(a->ifa_netmask)->sin_addr;
    if ((a->ifa_flags & IFF_BROADCAST) && a->ifa_broadaddr &&
        a->ifa_broadaddr->sa_family == AF_INET) {
      entry.broadcast =
          reinterpret_cast<const sockaddr_in*>(a->ifa_broadaddr)->sin_addr;
    } else if (entry.mask.s_addr) {
      entry.broadcast.s_addr = entry.address.s_addr | ~entry.mask.s_addr;
    } else {
      entry.broadcast.s_addr = htonl(0xffffffff);
    }
#ifdef __APPLE__
    // Only en* interfaces backed by a 6-byte Ethernet MAC are physical.
    // feth/utun/bridge/awdl/ap and friends are virtual or overlay paths.
    for (auto* link = list; link; link = link->ifa_next)
      if (link->ifa_addr && link->ifa_addr->sa_family == AF_LINK &&
          std::strcmp(link->ifa_name, a->ifa_name) == 0) {
        const auto* dl = reinterpret_cast<sockaddr_dl*>(link->ifa_addr);
        entry.physical =
            dl->sdl_type == IFT_ETHER && dl->sdl_alen == 6 &&
            std::string(a->ifa_name).rfind("en", 0) == 0;
      }
#elif defined(__linux__)
    // A device-backed netdev has a /sys/class/net/<name>/device symlink;
    // tun/tap/bridge/veth interfaces do not.
    const std::string device_path =
        std::string("/sys/class/net/") + a->ifa_name + "/device";
    entry.physical = ::access(device_path.c_str(), F_OK) == 0;
#else
    entry.physical = false;
#endif
    if (entry.loopback || (a->ifa_flags & IFF_POINTOPOINT))
      entry.physical = false;
    result.push_back(entry);
  }
  freeifaddrs(list);
#endif
  return result;
}

struct PhysicalSubnet {
  uint32_t network = 0;  // network byte order, already masked
  uint32_t mask = 0;     // network byte order
};

std::vector<PhysicalSubnet> ParsePhysicalSubnets(
    const std::vector<std::string>& entries) {
  std::vector<PhysicalSubnet> result;
  for (const auto& entry : entries) {
    const auto slash = entry.find('/');
    const std::string address = entry.substr(0, slash);
    in_addr parsed{};
    if (inet_pton(AF_INET, address.c_str(), &parsed) != 1) continue;
    unsigned prefix = 32;
    if (slash != std::string::npos) {
      const std::string_view text = std::string_view(entry).substr(slash + 1);
      const auto [end, error] =
          std::from_chars(text.data(), text.data() + text.size(), prefix);
      if (error != std::errc{} || end != text.data() + text.size() ||
          prefix == 0 || prefix > 32)
        continue;
    }
    const uint32_t mask =
        prefix == 32 ? 0xffffffffu : htonl(0xffffffffu << (32 - prefix));
    result.push_back({parsed.s_addr & mask, mask});
  }
  return result;
}

// A datagram source is a routing hint only. Reject addresses that can never
// be a peer on a real link so a malformed or looped-back datagram cannot
// masquerade as a physical path.
bool UsableSource(const in_addr& source) {
  const uint32_t host = ntohl(source.s_addr);
  if (host == 0 || host == 0xffffffffu) return false;
  if ((host & 0xff000000u) == 0x7f000000u) return false;  // loopback
  if ((host & 0xf0000000u) == 0xe0000000u) return false;  // multicast
  return true;
}

bool IsPhysicalOnLink(const in_addr& source,
                      const std::vector<PhysicalSubnet>& subnets) {
  if (!UsableSource(source)) return false;
  for (const auto& subnet : subnets)
    if ((source.s_addr & subnet.mask) == subnet.network) return true;
  return false;
}

bool IsFullDeviceId(std::string_view id) {
  if (id.size() != 32) return false;
  return std::all_of(id.begin(), id.end(), [](char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
  });
}

// Persisted ids are 32 hex characters; beacons carry the 16-character wire
// prefix. Short ids exist only in tests and must match exactly.
bool IsOwnBeacon(const std::string& own, std::string_view beacon) {
  if (own.size() == 32)
    return beacon.size() == 16 && std::string_view(own).substr(0, 16) == beacon;
  return own.size() == beacon.size() && own == beacon;
}

struct PeerEndpoint {
  std::string address;
  std::string hostname;
  unsigned port = 0;
  Discovery::Clock::time_point last_seen{};
  in_addr source{};
};

bool Fresh(const PeerEndpoint& endpoint, Discovery::Clock::time_point now,
           std::chrono::milliseconds ttl) {
  return now - endpoint.last_seen < ttl;
}

// Device presence is the newest fresh beacon from any path; the selected
// endpoint may be the quieter physical one while the overlay keeps beaconing.
Discovery::Clock::time_point NewestSeen(
    const std::vector<PeerEndpoint>& endpoints,
    Discovery::Clock::time_point now, std::chrono::milliseconds ttl) {
  Discovery::Clock::time_point newest{};
  for (const auto& endpoint : endpoints)
    if (Fresh(endpoint, now, ttl) && endpoint.last_seen > newest)
      newest = endpoint.last_seen;
  return newest;
}

// Fresh candidates only. Physical paths always beat overlay/virtual ones;
// `preferred` lets a still-fresh saved physical path win over a newer one so
// reconnect does not churn between NICs. Ties break on address and then port
// so the choice never depends on datagram arrival order. On-link membership is
// evaluated against the current interface table, so a NIC change cannot leave
// a stale "physical" label behind.
const PeerEndpoint* ChooseEndpoint(
    const std::vector<PeerEndpoint>& endpoints,
    const std::vector<PhysicalSubnet>& subnets,
    Discovery::Clock::time_point now, std::chrono::milliseconds ttl,
    bool physical_only, std::string_view preferred) {
  const PeerEndpoint* best = nullptr;
  for (const auto& endpoint : endpoints) {
    if (!Fresh(endpoint, now, ttl)) continue;
    if (physical_only && !IsPhysicalOnLink(endpoint.source, subnets))
      continue;
    if (!preferred.empty() &&
        std::string_view(endpoint.address) == preferred)
      return &endpoint;
    if (!best || endpoint.last_seen > best->last_seen ||
        (endpoint.last_seen == best->last_seen &&
         (endpoint.address < best->address ||
          (endpoint.address == best->address && endpoint.port < best->port))))
      best = &endpoint;
  }
  return best;
}

DiscoveredPeer Discovered(const std::string& device_id,
                          const PeerEndpoint& endpoint) {
  DiscoveredPeer peer;
  peer.device_id = device_id;
  peer.hostname = endpoint.hostname;
  peer.address = endpoint.address;
  peer.port = endpoint.port;
  peer.last_seen = endpoint.last_seen;
  return peer;
}

}  // namespace

bool PackBeacon(const Beacon& beacon, std::array<uint8_t, kBeaconSize>& out) {
  if (!beacon.tcp_port || beacon.device_id.empty()) return false;
  out.fill(0);
  memcpy(out.data(), kBeaconMagic, 4);
  out[4] = kBeaconVersion;
  out[5] = beacon.flags;
  Store16(out.data() + 6, beacon.tcp_port);
  const size_t id_length = std::min<size_t>(beacon.device_id.size(), 16);
  memcpy(out.data() + 8, beacon.device_id.data(), id_length);
  const std::string host = TruncateUtf8(beacon.hostname, 31);
  memcpy(out.data() + 24, host.data(), host.size());
  memcpy(out.data() + 56, beacon.ipv4.data(), 4);
  // bytes 60..63: reserved, already zeroed
  return true;
}

bool UnpackBeacon(const uint8_t* data, size_t size, Beacon& out) {
  if (!data || size != kBeaconSize) return false;
  if (memcmp(data, kBeaconMagic, 4) != 0) return false;
  if (data[4] != kBeaconVersion) return false;
  const uint16_t port = Load16(data + 6);
  if (!port) return false;
  // Reserved bytes must be zero so a future version can detect extensions.
  if (data[60] || data[61] || data[62] || data[63]) return false;
  // device_id is a 16-byte ASCII hex prefix: a full 16-character prefix needs
  // no terminator, while shorter ids are NUL-padded and the padding must stay
  // zero so a corrupted length cannot resurface stale bytes.
  size_t id_length = 16, host_length = 0;
  if (const void* nul = memchr(data + 8, 0, 16)) {
    id_length = static_cast<const uint8_t*>(nul) - (data + 8);
    for (size_t i = id_length; i < 16; ++i)
      if (data[8 + i] != 0) return false;
  }
  if (!id_length) return false;
  if (!PaddedField(data + 24, 32, host_length)) return false;
  Beacon beacon;
  beacon.flags = data[5];
  beacon.tcp_port = port;
  beacon.device_id.assign(reinterpret_cast<const char*>(data + 8), id_length);
  beacon.hostname.assign(reinterpret_cast<const char*>(data + 24),
                         host_length);
  memcpy(beacon.ipv4.data(), data + 56, 4);
  out = std::move(beacon);
  return true;
}

struct Discovery::Impl {
  explicit Impl(Config cfg, ClockFn clock_fn)
      : config(std::move(cfg)), clock(std::move(clock_fn)) {}
  Config config;
  ClockFn clock;
  SocketHandle socket = kInvalidSocket;
  bool sockets_ready = false;
  Clock::time_point next_broadcast{};
  Clock::time_point next_targets_refresh{};
  bool targets_initialized = false;
  bool broadcasting = false;
  unsigned advertised_port = 0;
  in_addr primary_ipv4{};
  std::vector<std::pair<in_addr, in_addr>> targets;
  std::vector<PhysicalSubnet> physical_subnets;
  std::vector<PhysicalSubnet> configured_subnets;
  bool configured_subnets_ready = false;
  // One entry per device, one endpoint per distinct datagram source (bounded).
  std::map<std::string, std::vector<PeerEndpoint>> peers;

  bool Open() {
#ifdef _WIN32
    if (!Winsock().owned) {
      LOG_ERROR("LAN discovery: Winsock initialization failed");
      return false;
    }
#endif
    if (socket != kInvalidSocket) return true;
    socket = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (socket == kInvalidSocket) {
      LOG_ERROR("LAN discovery: socket creation failed");
      return false;
    }
    const int one = 1;
    setsockopt(socket, SOL_SOCKET, SO_BROADCAST,
               reinterpret_cast<const char*>(&one), sizeof(one));
    setsockopt(socket, SOL_SOCKET, SO_REUSEADDR,
               reinterpret_cast<const char*>(&one), sizeof(one));
#if defined(SO_REUSEPORT) && !defined(_WIN32)
    // Lets several instances on one host (and the per-user unattended host)
    // share the discovery port. Windows has no SO_REUSEPORT; SO_REUSEADDR
    // there already permits the shared bind for UDP.
    setsockopt(socket, SOL_SOCKET, SO_REUSEPORT,
               reinterpret_cast<const char*>(&one), sizeof(one));
#endif
#ifdef _WIN32
    unsigned long nonblocking = 1;
    ioctlsocket(socket, FIONBIO, &nonblocking);
#else
    fcntl(socket, F_SETFL, fcntl(socket, F_GETFL, 0) | O_NONBLOCK);
#endif
    sockaddr_in bind_addr{};
    bind_addr.sin_family = AF_INET;
    bind_addr.sin_addr.s_addr = htonl(INADDR_ANY);
    bind_addr.sin_port = htons(config.udp_port);
    if (::bind(socket, reinterpret_cast<sockaddr*>(&bind_addr),
               sizeof(bind_addr)) != 0) {
      // A fixed-port bind conflict is non-fatal but disables discovery.
      LOG_ERROR("LAN discovery: cannot bind UDP port {}", config.udp_port);
      CloseSocket(socket);
      socket = kInvalidSocket;
      return false;
    }
    sockets_ready = true;
    return true;
  }

  void Close() {
    if (socket != kInvalidSocket) {
      CloseSocket(socket);
      socket = kInvalidSocket;
    }
    sockets_ready = false;
  }

  uint16_t BoundPort() const {
    if (socket == kInvalidSocket) return 0;
    sockaddr_in local{};
#ifdef _WIN32
    int length = sizeof(local);
#else
    socklen_t length = sizeof(local);
#endif
    if (getsockname(socket, reinterpret_cast<sockaddr*>(&local), &length) != 0)
      return 0;
    return ntohs(local.sin_port);
  }

  void RefreshTargets(const Clock::time_point& now) {
    if (targets_initialized && now < next_targets_refresh) return;
    targets_initialized = true;
    next_targets_refresh = now + std::chrono::seconds(2);
    const auto interfaces = EnumerateIpv4Interfaces();
    targets.clear();
    targets.reserve(interfaces.size());
    primary_ipv4.s_addr = 0;
    bool have_non_loopback = false, have_physical = false;
    for (const auto& interface : interfaces) {
      targets.push_back({interface.address, interface.broadcast});
      if (interface.loopback) continue;
      if (!have_non_loopback) {
        primary_ipv4 = interface.address;
        have_non_loopback = true;
      }
      // Advertise a physical address when one exists; the payload is only a
      // hint (receivers use the datagram source), but keeping it physical
      // avoids claiming an overlay address on a native beacon.
      if (interface.physical && !have_physical) {
        primary_ipv4 = interface.address;
        have_physical = true;
      }
    }
    if (!have_non_loopback) {
      for (const auto& interface : interfaces)
        if (interface.loopback && interface.address.s_addr) {
          primary_ipv4 = interface.address;
          break;
        }
    }
    if (!config.physical_subnets.empty()) {
      if (!configured_subnets_ready) {
        configured_subnets = ParsePhysicalSubnets(config.physical_subnets);
        configured_subnets_ready = true;
      }
      if (!configured_subnets.empty()) {
        physical_subnets = configured_subnets;
        return;
      }
    }
    physical_subnets.clear();
    for (const auto& interface : interfaces) {
      if (!interface.physical || interface.loopback || !interface.mask.s_addr)
        continue;
      physical_subnets.push_back(
          {interface.address.s_addr & interface.mask.s_addr,
           interface.mask.s_addr});
    }
  }

  void Broadcast() {
    Beacon beacon;
    beacon.flags = static_cast<uint8_t>(
        (config.listen_all ? kBeaconFlagListenAll : 0) |
        (config.password_set ? kBeaconFlagPasswordSet : 0));
    beacon.tcp_port = static_cast<uint16_t>(advertised_port);
    beacon.device_id = config.device_id;
    beacon.hostname = config.hostname;
    memcpy(beacon.ipv4.data(), &primary_ipv4.s_addr, 4);
    std::array<uint8_t, kBeaconSize> packet;
    if (!PackBeacon(beacon, packet)) return;
    // The limited broadcast reaches interfaces whose broadcast address is
    // misconfigured; per-interface subnet broadcasts reach segmented networks
    // that filter 255.255.255.255.
    std::vector<in_addr> destinations;
    in_addr limited;
    limited.s_addr = htonl(0xffffffff);
    destinations.push_back(limited);
    for (const auto& target_pair : targets) {
      const in_addr& broadcast = target_pair.second;
      if (std::none_of(destinations.begin(), destinations.end(),
                       [&](const in_addr& existing) {
                         return existing.s_addr == broadcast.s_addr;
                       }))
        destinations.push_back(broadcast);
    }
    for (const auto& destination : destinations) {
      sockaddr_in target{};
      target.sin_family = AF_INET;
      target.sin_addr = destination;
      // Instances ordinarily share the fixed discovery port. Tests bind
      // ephemeral ports and rewrite this destination per instance through the
      // same config knob.
      target.sin_port = htons(config.udp_port ? config.udp_port : BoundPort());
      if (sendto(socket, reinterpret_cast<const char*>(packet.data()),
                 packet.size(), 0, reinterpret_cast<sockaddr*>(&target),
                 sizeof(target)) < 0 &&
          !WouldBlock()) {
        LOG_ERROR("LAN discovery: broadcast failed ({})", SocketError());
      }
    }
  }

  void Receive() {
    if (socket == kInvalidSocket) return;
    for (size_t i = 0; i < kMaxDatagramsPerPoll; ++i) {
      uint8_t buffer[256];
      sockaddr_in from{};
#ifdef _WIN32
      int from_length = sizeof(from);
#else
      socklen_t from_length = sizeof(from);
#endif
      const auto received =
          recvfrom(socket, reinterpret_cast<char*>(buffer), sizeof(buffer), 0,
                   reinterpret_cast<sockaddr*>(&from), &from_length);
      if (received < 0) {
        if (!WouldBlock())
          LOG_ERROR("LAN discovery: receive error ({})", SocketError());
        return;
      }
      Beacon beacon;
      if (!UnpackBeacon(buffer, static_cast<size_t>(received), beacon))
        continue;
      Observe(beacon, from.sin_addr, clock());
    }
  }

  void Observe(const Beacon& beacon, const in_addr& source,
               const Clock::time_point& now) {
    if (IsOwnBeacon(config.device_id, beacon.device_id)) return;
    // Loopback stays a valid peer source for local/test discovery; it is
    // rejected later by IsPhysicalOnLink and can never become a hint.
    if (source.s_addr == 0) return;
    char text[INET_ADDRSTRLEN]{};
    if (!inet_ntop(AF_INET, &source, text, sizeof(text))) return;
    auto it = peers.find(beacon.device_id);
    if (it == peers.end()) {
      // Table full of strangers: never grow unbounded. Existing entries keep
      // updating and expire normally.
      if (peers.size() >= kMaxPeers) return;
      it = peers.emplace(beacon.device_id, std::vector<PeerEndpoint>{}).first;
    }
    auto& endpoints = it->second;
    for (auto& endpoint : endpoints) {
      if (endpoint.address != text) continue;
      endpoint.hostname = beacon.hostname;
      endpoint.port = beacon.tcp_port;
      endpoint.last_seen = now;
      return;
    }
    if (endpoints.size() >= kMaxEndpointsPerPeer) {
      endpoints.erase(std::min_element(
          endpoints.begin(), endpoints.end(),
          [](const PeerEndpoint& a, const PeerEndpoint& b) {
            if (a.last_seen != b.last_seen) return a.last_seen < b.last_seen;
            return a.address < b.address;
          }));
    }
    endpoints.push_back(
        {text, beacon.hostname, beacon.tcp_port, now, source});
  }

  void Expire(const Clock::time_point& now) {
    for (auto it = peers.begin(); it != peers.end();) {
      auto& endpoints = it->second;
      endpoints.erase(
          std::remove_if(endpoints.begin(), endpoints.end(),
                         [&](const PeerEndpoint& endpoint) {
                           return now - endpoint.last_seen >= config.peer_ttl;
                         }),
          endpoints.end());
      if (endpoints.empty())
        it = peers.erase(it);
      else
        ++it;
    }
  }
};

Discovery::Discovery(Config config, ClockFn clock)
    : impl_(std::make_unique<Impl>(std::move(config), std::move(clock))) {}
Discovery::~Discovery() = default;

bool Discovery::Start() {
  if (!impl_->Open()) return false;
  impl_->next_broadcast = {};  // advertise immediately once a port is known
  // Load the interface table once so PhysicalAlternative is usable before the
  // first GUI tick; Tick refreshes it at the same bounded cadence afterwards.
  impl_->targets_initialized = false;
  impl_->RefreshTargets(impl_->clock());
  return true;
}

void Discovery::Stop() {
  impl_->Close();
  impl_->peers.clear();
  impl_->broadcasting = false;
  impl_->advertised_port = 0;
}

bool Discovery::active() const { return impl_->sockets_ready; }

void Discovery::SetPresence(std::string hostname, bool listen_all,
                            bool password_set) {
  impl_->config.hostname = std::move(hostname);
  impl_->config.listen_all = listen_all;
  impl_->config.password_set = password_set;
}

uint16_t Discovery::bound_port() const { return impl_->BoundPort(); }

void Discovery::Tick(unsigned tcp_port) {
  if (!impl_->sockets_ready) return;
  const auto now = impl_->clock();
  impl_->RefreshTargets(now);
  impl_->Receive();
  impl_->Expire(now);
  const bool should_broadcast = tcp_port != 0;
  if (should_broadcast &&
      (!impl_->broadcasting || impl_->advertised_port != tcp_port)) {
    // Listener state changed: announce immediately instead of waiting out
    // the interval so peers notice a restarted or rebound listener quickly.
    impl_->next_broadcast = now;
  }
  impl_->broadcasting = should_broadcast;
  impl_->advertised_port = tcp_port;
  if (should_broadcast && now >= impl_->next_broadcast) {
    impl_->Broadcast();
    impl_->next_broadcast = now + impl_->config.broadcast_interval;
  }
}

void Discovery::Poll() {
  if (!impl_->sockets_ready) return;
  impl_->Receive();
  impl_->Expire(impl_->clock());
}

std::vector<DiscoveredPeer> Discovery::Peers() const {
  std::vector<DiscoveredPeer> result;
  result.reserve(impl_->peers.size());
  const auto now = impl_->clock();
  for (const auto& [device_id, endpoints] : impl_->peers) {
    // One result per device. A fresh native path hides an overlay one; if the
    // physical path goes silent while the overlay still beacons, the overlay
    // entry remains visible as the fallback until its own TTL expires.
    const PeerEndpoint* endpoint = ChooseEndpoint(
        endpoints, impl_->physical_subnets, now, impl_->config.peer_ttl, true,
        std::string_view{});
    if (!endpoint)
      endpoint = ChooseEndpoint(endpoints, impl_->physical_subnets, now,
                                impl_->config.peer_ttl, false,
                                std::string_view{});
    if (!endpoint) continue;
    DiscoveredPeer peer = Discovered(device_id, *endpoint);
    peer.last_seen = NewestSeen(endpoints, now, impl_->config.peer_ttl);
    result.push_back(std::move(peer));
  }
  // Presentation order must not follow freshness: every broadcast refreshes
  // last_seen, so ordering by it makes two equally live peers trade places
  // on every poll and the discovery chips visibly jump. Sort by stable
  // identity instead; last_seen still drives expiry.
  std::sort(result.begin(), result.end(), [](const auto& a, const auto& b) {
    if (a.hostname != b.hostname) return a.hostname < b.hostname;
    if (a.device_id != b.device_id) return a.device_id < b.device_id;
    if (a.address != b.address) return a.address < b.address;
    return a.port < b.port;
  });
  return result;
}

std::optional<DiscoveredPeer> Discovery::PhysicalAlternative(
    std::string_view full_device_id, std::string_view saved_address) const {
  if (!IsFullDeviceId(full_device_id)) return std::nullopt;
  const std::string prefix(full_device_id.substr(0, 16));
  const auto it = impl_->peers.find(prefix);
  if (it == impl_->peers.end()) return std::nullopt;
  const auto now = impl_->clock();
  const PeerEndpoint* endpoint = ChooseEndpoint(
      it->second, impl_->physical_subnets, now, impl_->config.peer_ttl, true,
      saved_address);
  if (!endpoint) return std::nullopt;
  DiscoveredPeer peer = Discovered(it->first, *endpoint);
  peer.last_seen = NewestSeen(it->second, now, impl_->config.peer_ttl);
  return peer;
}

void Discovery::ObserveForTesting(std::string_view source_address,
                                  const uint8_t* data, size_t size) {
  Beacon beacon;
  if (!UnpackBeacon(data, size, beacon)) return;
  char text[INET_ADDRSTRLEN]{};
  if (source_address.empty() || source_address.size() >= sizeof(text)) return;
  memcpy(text, source_address.data(), source_address.size());
  in_addr source{};
  if (inet_pton(AF_INET, text, &source) != 1) return;
  impl_->Observe(beacon, source, impl_->clock());
}

}  // namespace crossdesk::lan
