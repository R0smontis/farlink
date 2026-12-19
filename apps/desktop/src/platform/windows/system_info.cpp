#include "platform.h"

#include <Winsock2.h>
#include <Windows.h>
#include <iphlpapi.h>

#include <cmath>
#include <cstdio>
#include <nlohmann/json.hpp>

#include "rd_log.h"

namespace crossdesk {

std::string GetMac() {
  IP_ADAPTER_INFO adapters[16] = {};
  DWORD size = sizeof(adapters);
  if (GetAdaptersInfo(adapters, &size) != ERROR_SUCCESS) return {};

  char address[16] = {};
  int length = 0;
  const PIP_ADAPTER_INFO adapter = adapters;
  for (UINT index = 0; index < adapter->AddressLength; ++index) {
    length += sprintf_s(address + length, sizeof(address) - length, "%.2X",
                        adapter->Address[index]);
  }
  return address;
}

std::string GetHostName() {
  // Read Unicode directly; Winsock's narrow hostname is not guaranteed UTF-8.
  DWORD size = 0;
  if (!GetComputerNameExW(ComputerNameDnsHostname, nullptr, &size) &&
      GetLastError() != ERROR_MORE_DATA) {
    LOG_ERROR("GetComputerNameExW size query failed: {}", GetLastError());
    return {};
  }
  if (size == 0) return {};

  std::wstring hostname(size, L'\0');
  if (!GetComputerNameExW(ComputerNameDnsHostname, hostname.data(), &size)) {
    LOG_ERROR("GetComputerNameExW failed: {}", GetLastError());
    return {};
  }
  if (size == 0) return {};

  const int length = static_cast<int>(size);
  const int utf8_size =
      WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, hostname.data(),
                          length, nullptr, 0, nullptr, nullptr);
  if (utf8_size == 0) {
    LOG_ERROR("Hostname UTF-8 size query failed: {}", GetLastError());
    return {};
  }
  std::string utf8_name(utf8_size, '\0');
  if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, hostname.data(),
                          length, utf8_name.data(), utf8_size, nullptr,
                          nullptr) == 0) {
    LOG_ERROR("Hostname UTF-8 conversion failed: {}", GetLastError());
    return {};
  }
  return utf8_name;
}

bool IsWaylandSession() { return false; }

namespace {
std::string ReadRegString(HKEY root, const wchar_t* subkey, const wchar_t* value) {
  wchar_t buf[512]{};
  DWORD size = sizeof(buf) - sizeof(wchar_t);
  DWORD type = 0;
  if (RegGetValueW(root, subkey, value, RRF_RT_REG_SZ, &type, buf, &size) != ERROR_SUCCESS) {
    return {};
  }
  const int len = static_cast<int>(wcslen(buf));
  if (len <= 0) return {};
  const int utf8_len = WideCharToMultiByte(CP_UTF8, 0, buf, len, nullptr, 0, nullptr, nullptr);
  if (utf8_len <= 0) return {};
  std::string out(utf8_len, '\0');
  WideCharToMultiByte(CP_UTF8, 0, buf, len, out.data(), utf8_len, nullptr, nullptr);
  while (!out.empty() && (out.back() == ' ' || out.back() == '\t' || out.back() == '\r' || out.back() == '\n')) {
    out.pop_back();
  }
  return out;
}
}  // namespace

std::string GetLocalDeviceInfoJson() {
  static const std::string cached = []() {
    nlohmann::json info = nlohmann::json::object();
    std::string product = ReadRegString(HKEY_LOCAL_MACHINE,
        L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", L"ProductName");
    std::string build_str = ReadRegString(HKEY_LOCAL_MACHINE,
        L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", L"CurrentBuildNumber");
    int build = 0;
    try { build = std::stoi(build_str); } catch (...) {}
    if (build >= 22000 && product.find("Windows 10") != std::string::npos) {
      product.replace(product.find("Windows 10"), 10, "Windows 11");
    }
    if (!product.empty()) {
      info["os_version"] = product + " 64 位";
    }
    std::string model = ReadRegString(HKEY_LOCAL_MACHINE,
        L"HARDWARE\\DESCRIPTION\\System\\BIOS", L"BaseBoardProduct");
    if (model.empty() || model == "Default string" || model == "To be filled by O.E.M.") {
      model = ReadRegString(HKEY_LOCAL_MACHINE,
          L"HARDWARE\\DESCRIPTION\\System\\BIOS", L"SystemProductName");
    }
    if (!model.empty() && model != "Default string" && model != "To be filled by O.E.M.") {
      info["device_model"] = model;
    }
    const std::string cpu = ReadRegString(HKEY_LOCAL_MACHINE,
        L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", L"ProcessorNameString");
    if (!cpu.empty()) info["cpu"] = cpu;

    MEMORYSTATUSEX mem{};
    mem.dwLength = sizeof(mem);
    if (GlobalMemoryStatusEx(&mem) && mem.ullTotalPhys > 0) {
      const auto gb = static_cast<int>(std::llround(
          static_cast<double>(mem.ullTotalPhys) / (1024.0 * 1024.0 * 1024.0)));
      if (gb > 0) info["memory_gb"] = gb;
    }

    for (DWORD i = 0; i < 32; ++i) {
      DISPLAY_DEVICEW dd{};
      dd.cb = sizeof(dd);
      if (!EnumDisplayDevicesW(nullptr, i, &dd, 0)) break;
      if (dd.DeviceString[0] == L'\0') continue;
      const int len = static_cast<int>(wcslen(dd.DeviceString));
      const int u8 = WideCharToMultiByte(CP_UTF8, 0, dd.DeviceString, len, nullptr, 0, nullptr, nullptr);
      if (u8 <= 0) continue;
      std::string gpu(u8, '\0');
      WideCharToMultiByte(CP_UTF8, 0, dd.DeviceString, len, gpu.data(), u8, nullptr, nullptr);
      if (gpu.find("Virtual") != std::string::npos ||
          gpu.find("Basic") != std::string::npos ||
          gpu.find("Indirect") != std::string::npos ||
          gpu.find("Zako") != std::string::npos ||
          gpu.find("MuMu") != std::string::npos ||
          gpu.find("USB Mobile") != std::string::npos) {
        continue;
      }
      info["gpu"] = gpu;
      break;
    }
    return info.dump();
  }();
  return cached;
}

}  // namespace crossdesk
