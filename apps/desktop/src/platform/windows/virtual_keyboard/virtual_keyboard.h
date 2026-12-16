#pragma once

#include <Windows.h>
#include <bcrypt.h>

#include <cstdint>
#include <filesystem>

#include "virtual_keyboard_keys.h"

namespace crossdesk::virtual_keyboard {

// The driver package sits in this directory beside the service.
inline constexpr wchar_t kPackageDirectory[] = L"virtual_keyboard";

// Installs the driver package and creates the keyboard, or replaces a
// keyboard of another version. Needs an administrator. Returns a Win32 error.
DWORD Install(const std::filesystem::path& package);

// Removes the keyboard, its driver package and its certificate.
DWORD Remove(const std::filesystem::path& package);

// The service's handle on the keyboard. The driver types only the reports
// signed with the key this object makes and publishes, and publishing takes
// an administrator.
class Device {
 public:
  Device() = default;
  Device(const Device&) = delete;
  Device& operator=(const Device&) = delete;
  ~Device();

  // Tells Windows which keys are down. Returns a Win32 error, which is
  // ERROR_DEVICE_NOT_CONNECTED without a keyboard.
  DWORD Write(const State& state);
  // Lets go of the keyboard, which Windows cannot update while it is open.
  void Close();

 private:
  DWORD MakeKey();
  bool Send(const State& state);

  HANDLE handle_ = INVALID_HANDLE_VALUE;
  BCRYPT_ALG_HANDLE ecdsa_ = nullptr;
  BCRYPT_ALG_HANDLE sha256_ = nullptr;
  BCRYPT_KEY_HANDLE key_ = nullptr;
  uint32_t counter_ = 0;
};

}  // namespace crossdesk::virtual_keyboard
