/*
 * @Author: DI JUNKUN
 * @Date: 2026-09-04
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _SYSTEM_INFO_H_
#define _SYSTEM_INFO_H_

#include "platform.h"

#include <ifaddrs.h>
#include <net/if_dl.h>
#include <net/if_types.h>
#include <sys/socket.h>
#include <sys/sysctl.h>
#include <unistd.h>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <nlohmann/json.hpp>

#include "rd_log.h"

namespace crossdesk {

std::string GetMac() {
  struct ifaddrs* addresses = nullptr;
  if (getifaddrs(&addresses) != 0) return {};

  std::string result;
  for (struct ifaddrs* cursor = addresses; cursor; cursor = cursor->ifa_next) {
    if (!cursor->ifa_addr || cursor->ifa_addr->sa_family != AF_LINK ||
        std::strcmp(cursor->ifa_name, "en0") != 0) {
      continue;
    }
    const auto* link =
        reinterpret_cast<const struct sockaddr_dl*>(cursor->ifa_addr);
    if (link->sdl_type != IFT_ETHER) continue;
    const auto* bytes = reinterpret_cast<const unsigned char*>(
        &link->sdl_data[link->sdl_nlen]);
    char address[16] = {};
    int length = 0;
    for (int index = 0; index < link->sdl_alen; ++index) {
      length += std::snprintf(address + length, sizeof(address) - length,
                              "%.2X", bytes[index]);
    }
    result = address;
    break;
  }
  freeifaddrs(addresses);
  return result;
}

std::string GetHostName() {
  char hostname[256] = {};
  if (gethostname(hostname, sizeof(hostname)) == -1) {
    LOG_ERROR("gethostname failed");
    return {};
  }
  return hostname;
}

bool IsWaylandSession() { return false; }

namespace {
std::string SysctlString(const char* name) {
  size_t len = 0;
  if (sysctlbyname(name, nullptr, &len, nullptr, 0) != 0 || len == 0 || len > 512) return {};
  std::string out(len, '\0');
  if (sysctlbyname(name, out.data(), &len, nullptr, 0) != 0) return {};
  while (!out.empty() && out.back() == '\0') out.pop_back();
  return out;
}
}  // namespace

std::string GetLocalDeviceInfoJson() {
  static const std::string cached = []() {
    nlohmann::json info = nlohmann::json::object();
    const std::string ver = SysctlString("kern.osproductversion");
    info["os_version"] = ver.empty() ? "macOS" : ("macOS " + ver);
    const std::string model = SysctlString("hw.model");
    if (!model.empty()) info["device_model"] = model;
    const std::string cpu = SysctlString("machdep.cpu.brand_string");
    if (!cpu.empty()) info["cpu"] = cpu;
    uint64_t mem_bytes = 0;
    size_t mem_len = sizeof(mem_bytes);
    if (sysctlbyname("hw.memsize", &mem_bytes, &mem_len, nullptr, 0) == 0 && mem_bytes > 0) {
      const auto gb = static_cast<int>(std::llround(
          static_cast<double>(mem_bytes) / (1024.0 * 1024.0 * 1024.0)));
      if (gb > 0) info["memory_gb"] = gb;
    }
    return info.dump();
  }();
  return cached;
}

}  // namespace crossdesk


#endif