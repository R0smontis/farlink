#pragma once
#include <windows.h>

#include <hidsdi.h>
#include <setupapi.h>

#include <mutex>
#include <vector>

#include "reports.h"

namespace crossdesk::trackpad {
// Only LocalSystem can open the vendor collection. Refuse generic or
// unrelated HID devices even if their report lengths happen to match.
class ServiceDevice {
 public:
  ServiceDevice() = default;
  ServiceDevice(const ServiceDevice&) = delete;
  ~ServiceDevice() { Close(); }
  bool Send(DWORD pid, const unsigned char* report) {
    std::lock_guard guard(mutex_);
    if (handle_ == INVALID_HANDLE_VALUE && !Open()) return false;
    if (!report) {
      unsigned char status[2] = {PAD_STATUS, 0};
      if (HidD_GetFeature(handle_, status, sizeof(status)) && status[1] == 1)
        return true;
      Close();
      return false;
    }
    if (!ValidPadReport(report)) return false;
    if (owner_ && pid != owner_ && GetTickCount64() - time_ < 1600)
      return false;
    DWORD bytes = 0;
    if (!WriteFile(handle_, report, PAD_BYTES, &bytes, nullptr) ||
        bytes != PAD_BYTES) {
      Close();
      return false;
    }
    time_ = GetTickCount64();
    owner_ = 0;
    for (int i = 0; i < report[PAD_COUNT]; ++i)
      if (report[1 + 5 * i] & 2) owner_ = pid;
    return true;
  }

 private:
  void Close() {
    if (handle_ != INVALID_HANDLE_VALUE) CloseHandle(handle_);
    handle_ = INVALID_HANDLE_VALUE;
  }
  bool Open() {
    GUID guid{};
    HidD_GetHidGuid(&guid);
    const HDEVINFO devices = SetupDiGetClassDevsW(
        &guid, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (devices == INVALID_HANDLE_VALUE) return false;
    SP_DEVICE_INTERFACE_DATA entry{};
    entry.cbSize = sizeof(entry);
    for (DWORD i = 0;
         SetupDiEnumDeviceInterfaces(devices, nullptr, &guid, i, &entry); ++i) {
      DWORD size = 0;
      SetupDiGetDeviceInterfaceDetailW(devices, &entry, nullptr, 0, &size,
                                       nullptr);
      if (size < sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W)) continue;
      std::vector<BYTE> buffer(size);
      auto* path =
          reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W*>(buffer.data());
      path->cbSize = sizeof(*path);
      SP_DEVINFO_DATA data{};
      data.cbSize = sizeof(data);
      wchar_t ids[256]{};
      if (!SetupDiGetDeviceInterfaceDetailW(devices, &entry, path, size,
                                            nullptr, &data) ||
          !SetupDiGetDeviceRegistryPropertyW(
              devices, &data, SPDRP_HARDWAREID, nullptr,
              reinterpret_cast<BYTE*>(ids), sizeof(ids) - sizeof(wchar_t),
              nullptr) ||
          _wcsicmp(ids, L"HID\\FarlinkTouchpad&Col04"))
        continue;
      handle_ = CreateFileW(path->DevicePath, GENERIC_READ | GENERIC_WRITE,
                            FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                            OPEN_EXISTING, 0, nullptr);
      if (handle_ == INVALID_HANDLE_VALUE) continue;
      HIDD_ATTRIBUTES attr{};
      attr.Size = sizeof(attr);
      if (HidD_GetAttributes(handle_, &attr) && attr.VendorID == PAD_VENDOR &&
          attr.ProductID == PAD_PRODUCT)
        break;
      Close();
    }
    SetupDiDestroyDeviceInfoList(devices);
    return handle_ != INVALID_HANDLE_VALUE;
  }
  std::mutex mutex_;
  HANDLE handle_ = INVALID_HANDLE_VALUE;
  DWORD owner_ = 0;
  ULONGLONG time_ = 0;
};
}  // namespace crossdesk::trackpad
