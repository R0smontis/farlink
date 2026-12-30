#if defined(_WIN32)
#include <windows.h>
#include <winhttp.h>
#elif defined(__APPLE__)
#include <CFNetwork/CFProxySupport.h>
#endif

#include "network_proxy.h"

#include <charconv>
#include <cstdlib>
#include <memory>
#include <optional>
#include <system_error>

namespace crossdesk::network {
namespace {

using Mode = ConfigCenter::NetworkProxy::Mode;
constexpr auto kUnavailable = MiniRtcProxyUnavailable;

ProxyRoute Endpoint(std::string host, int port, Mode mode) {
  if (!host.empty() && host[0] != '[' && host.find(':') != host.rfind(':'))
    host = '[' + host + ']';
  ConfigCenter::NetworkProxy proxy{mode, std::move(host), port};
  if (!proxy.IsValid()) return {kUnavailable};
  return {mode == Mode::http ? MiniRtcProxyHttp : MiniRtcProxySocks5,
          std::move(proxy.host), port};
}

std::string_view HostOf(std::string_view url) {
  url.remove_prefix(url.find("://") + 3);
  if (url.starts_with("[")) return url.substr(0, url.find(']') + 1);
  return url.substr(0, url.find_first_of(":/?#"));
}

bool Excluded(std::string_view host, std::string_view list) {
  while (!list.empty()) {
    const auto end = list.find_first_of(";, ");
    auto entry = list.substr(0, end);
    if (entry == "*" || entry == host ||
        (entry == "<local>" && host.find('.') == host.npos && host.find(':') == host.npos))
      return true;
    if (entry.starts_with("*.")) entry.remove_prefix(1);
    if (!entry.empty() && host.ends_with(entry) &&
        (entry.front() == '.' || (host.size() > entry.size() && host[host.size() - entry.size() - 1] == '.')))
      return true;
    if (end == list.npos) break;
    list.remove_prefix(end + 1);
  }
  return false;
}

[[maybe_unused]] ProxyRoute ParseEndpoint(std::string_view value, Mode mode) {
  if (value.starts_with("http://")) {
    value.remove_prefix(7);
    mode = Mode::http;
  } else if (value.starts_with("socks5://") || value.starts_with("socks5h://")) {
    value.remove_prefix(value.find("://") + 3);
    mode = Mode::socks5;
  }
  if (value.ends_with('/')) value.remove_suffix(1);
  if (value.find_first_of("/@?#\\ ") != value.npos) return {kUnavailable};
  const auto separator = value.rfind(':');
  if (separator == value.npos || value.ends_with(']'))
    return Endpoint(std::string(value), mode == Mode::http ? 80 : 1080, mode);
  const auto port_text = value.substr(separator + 1);
  int port = 0;
  const auto parsed = std::from_chars(port_text.data(), port_text.data() + port_text.size(), port);
  if (parsed.ec != std::errc{} || parsed.ptr != port_text.data() + port_text.size())
    return {kUnavailable};
  return Endpoint(std::string(value.substr(0, separator)), port, mode);
}

#if defined(__APPLE__)
ProxyRoute MacProxyEntry(CFDictionaryRef entry) {
  const auto type = CFDictionaryGetValue(entry, kCFProxyTypeKey);
  if (type && CFEqual(type, kCFProxyTypeNone)) return {};
  if (!type || (!CFEqual(type, kCFProxyTypeHTTPS) && !CFEqual(type, kCFProxyTypeHTTP) &&
                !CFEqual(type, kCFProxyTypeSOCKS))) return {kUnavailable};
  const auto proxy = static_cast<CFStringRef>(CFDictionaryGetValue(entry, kCFProxyHostNameKey));
  const auto number = static_cast<CFNumberRef>(CFDictionaryGetValue(entry, kCFProxyPortNumberKey));
  char host[256];
  int port = 0;
  if (!proxy || !number || !CFStringGetCString(proxy, host, sizeof(host), kCFStringEncodingUTF8) ||
      !CFNumberGetValue(number, kCFNumberIntType, &port)) return {kUnavailable};
  return Endpoint(host, port, CFEqual(type, kCFProxyTypeSOCKS) ? Mode::socks5 : Mode::http);
}

ProxyRoute MacProxyForUrl(CFURLRef destination, CFDictionaryRef entry) {
  const auto type = CFDictionaryGetValue(entry, kCFProxyTypeKey);
  if (!type || (!CFEqual(type, kCFProxyTypeAutoConfigurationURL) &&
                !CFEqual(type, kCFProxyTypeAutoConfigurationJavaScript))) return MacProxyEntry(entry);
  ProxyRoute result{kUnavailable};
  CFStreamClientContext context{0, &result, nullptr, nullptr, nullptr};
  const auto callback = [](void* data, CFArrayRef proxies, CFErrorRef error) {
    if (!error && proxies && CFArrayGetCount(proxies) > 0) {
      const auto first = static_cast<CFDictionaryRef>(CFArrayGetValueAtIndex(proxies, 0));
      *static_cast<ProxyRoute*>(data) = MacProxyEntry(first);
    }
  };
  CFRunLoopSourceRef source = nullptr;
  if (CFEqual(type, kCFProxyTypeAutoConfigurationURL)) {
    const auto pac = static_cast<CFURLRef>(CFDictionaryGetValue(entry, kCFProxyAutoConfigurationURLKey));
    if (pac) source = CFNetworkExecuteProxyAutoConfigurationURL(pac, destination, callback, &context);
  } else {
    const auto script = static_cast<CFStringRef>(CFDictionaryGetValue(entry, kCFProxyAutoConfigurationJavaScriptKey));
    if (script) source = CFNetworkExecuteProxyAutoConfigurationScript(script, destination, callback, &context);
  }
  if (!source) return result;
  const auto loop = CFRunLoopGetCurrent();
  const auto mode = CFSTR("cn.farlink.proxy-resolution");
  CFRunLoopAddSource(loop, source, mode);
  CFRunLoopRunInMode(mode, 2.0, true);
  CFRunLoopSourceInvalidate(source);
  CFRelease(source);
  return result;
}

ProxyRoute SystemRoute(std::string_view url) {
  const auto settings = CFNetworkCopySystemProxySettings();
  if (!settings) return {kUnavailable};
  const auto destination = CFURLCreateWithBytes(nullptr, reinterpret_cast<const UInt8*>(url.data()),
      url.size(), kCFStringEncodingUTF8, nullptr);
  const auto entries = destination ? CFNetworkCopyProxiesForURL(destination, settings) : nullptr;
  CFRelease(settings);
  ProxyRoute route{kUnavailable};
  if (entries) {
    if (CFArrayGetCount(entries) > 0)
      route = MacProxyForUrl(destination, static_cast<CFDictionaryRef>(CFArrayGetValueAtIndex(entries, 0)));
    CFRelease(entries);
  }
  if (destination) CFRelease(destination);
  return route;
}
#elif defined(_WIN32)
std::string Ascii(const wchar_t* value) {
  std::string out;
  if (!value) return out;
  for (; *value; ++value) {
    if (*value > 127) return {};
    out += static_cast<char>(*value);
  }
  return out;
}

ProxyRoute WindowsProxyList(const wchar_t* proxy, const wchar_t* bypass, std::string_view url) {
  if (!proxy || Excluded(HostOf(url), Ascii(bypass))) return {};
  const auto text = Ascii(proxy);
  if (text.empty()) return {kUnavailable};
  if (text.find('=') == text.npos) {
    const auto first = std::string_view(text).substr(0, text.find_first_of("; "));
    return ParseEndpoint(first, Mode::http);
  }
  std::string_view list = text;
  std::optional<ProxyRoute> socks;
  while (!list.empty()) {
    const auto end = list.find(';');
    const auto entry = list.substr(0, end);
    if (entry.starts_with("https=")) return ParseEndpoint(entry.substr(6), Mode::http);
    if (entry.starts_with("socks=")) socks = ParseEndpoint(entry.substr(6), Mode::socks5);
    if (end == list.npos) break;
    list.remove_prefix(end + 1);
  }
  return socks.value_or(ProxyRoute{});
}

ProxyRoute SystemRoute(std::string_view url) {
  WINHTTP_CURRENT_USER_IE_PROXY_CONFIG ie{};
  if (!WinHttpGetIEProxyConfigForCurrentUser(&ie))
    return GetLastError() == ERROR_FILE_NOT_FOUND ? ProxyRoute{} : ProxyRoute{kUnavailable};
  using SystemString = std::unique_ptr<wchar_t, decltype(&GlobalFree)>;
  const SystemString auto_url(ie.lpszAutoConfigUrl, GlobalFree);
  const SystemString proxies(ie.lpszProxy, GlobalFree);
  const SystemString bypass(ie.lpszProxyBypass, GlobalFree);
  if (!ie.fAutoDetect && !auto_url) return WindowsProxyList(proxies.get(), bypass.get(), url);

  // Ask WinHTTP to evaluate the user's PAC/WPAD configuration for this exact
  // destination. Never offer Windows credentials to an automatic proxy server.
  using InternetHandle = std::unique_ptr<void, decltype(&WinHttpCloseHandle)>;
  const InternetHandle session(WinHttpOpen(L"Farlink", WINHTTP_ACCESS_TYPE_NO_PROXY,
      WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0), WinHttpCloseHandle);
  if (!session || !WinHttpSetTimeouts(session.get(), 2000, 2000, 2000, 2000)) return {kUnavailable};
  WINHTTP_AUTOPROXY_OPTIONS options{};
  if (auto_url) {
    options.dwFlags = WINHTTP_AUTOPROXY_CONFIG_URL;
    options.lpszAutoConfigUrl = auto_url.get();
  } else {
    options.dwFlags = WINHTTP_AUTOPROXY_AUTO_DETECT;
    options.dwAutoDetectFlags = WINHTTP_AUTO_DETECT_TYPE_DHCP | WINHTTP_AUTO_DETECT_TYPE_DNS_A;
  }
  WINHTTP_PROXY_INFO result{};
  const int size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, url.data(),
                                      static_cast<int>(url.size()), nullptr, 0);
  if (!size) return {kUnavailable};
  std::wstring destination(size, L'\0');
  if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, url.data(), static_cast<int>(url.size()),
                           destination.data(), size)) return {kUnavailable};
  if (!WinHttpGetProxyForUrl(session.get(), destination.c_str(), &options, &result)) {
    if (!auto_url && GetLastError() == ERROR_WINHTTP_AUTODETECTION_FAILED)
      return WindowsProxyList(proxies.get(), bypass.get(), url);
    return {kUnavailable};
  }
  const SystemString resolved(result.lpszProxy, GlobalFree);
  const SystemString exclusions(result.lpszProxyBypass, GlobalFree);
  if (result.dwAccessType == WINHTTP_ACCESS_TYPE_NO_PROXY) return {};
  if (result.dwAccessType != WINHTTP_ACCESS_TYPE_NAMED_PROXY || !resolved) return {kUnavailable};
  return WindowsProxyList(resolved.get(), exclusions.get(), url);
}
#else
ProxyRoute SystemRoute(std::string_view url) {
  // Linux desktop launchers and shells expose the user's proxy via these
  // environment settings. Empty values explicitly leave the route direct.
  const char* bypass = std::getenv("no_proxy");
  if (!bypass) bypass = std::getenv("NO_PROXY");
  if (bypass && Excluded(HostOf(url), bypass)) return {};
  const char* configured = std::getenv("https_proxy");
  if (!configured) configured = std::getenv("HTTPS_PROXY");
  if (!configured) configured = std::getenv("all_proxy");
  if (!configured) configured = std::getenv("ALL_PROXY");
  return configured && *configured ? ParseEndpoint(configured, Mode::http) : ProxyRoute{};
}
#endif

}  // namespace

ProxyRoute ResolveProxy(const ConfigCenter::NetworkProxy& proxy, std::string_view url) {
  if (proxy.mode == Mode::direct) return {};
  if (proxy.mode == Mode::system) {
    // System proxy selection uses HTTPS policy for the underlying TLS tunnel.
    if (url.starts_with("wss://")) return SystemRoute("https://" + std::string(url.substr(6)));
    return SystemRoute(url);
  }
  return Endpoint(proxy.host, proxy.port, proxy.mode);
}

MiniRtcProxyMode ApplySignalingProxy(MiniRtcPeerPtr* peer, const ConfigCenter::NetworkProxy& proxy,
                                     std::string_view address, int port) {
  // A PAC returning DIRECT still follows the system's interface policy.
  // Only the user's explicit "no proxy" selection excludes tunnel adapters.
  if (MiniRtcSetBypassTunnels(peer, proxy.BypassTunnels()) != 0)
    return kUnavailable;
  ProxyRoute route{kUnavailable};
  if (proxy.mode == Mode::direct) {
    route = {};
  } else if (proxy.mode != Mode::system) {
    route = Endpoint(proxy.host, proxy.port, proxy.mode);
  } else {
    MiniRtcSignalServerAddress parsed{};
    if (MiniRtcParseSignalServerAddress(address.data(), address.size(), &parsed) == 0) {
      const std::string url = "https://" + std::string(parsed.host) + ':' +
          std::to_string(parsed.port ? parsed.port : (port > 0 ? port : 443)) + parsed.target;
      route = ResolveProxy(proxy, url);
    }
  }
  if (MiniRtcSetSignalingProxy(peer, route.mode, route.host.empty() ? nullptr : route.host.c_str(), route.port) == 0)
    return route.mode;
  MiniRtcSetSignalingProxy(peer, kUnavailable, nullptr, 0);
  return kUnavailable;
}

}  // namespace crossdesk::network
