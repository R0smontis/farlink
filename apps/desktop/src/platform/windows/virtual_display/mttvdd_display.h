#ifndef FARLINK_MTT_VDD_DISPLAY_H_
#define FARLINK_MTT_VDD_DISPLAY_H_

#include <Windows.h>

#include <string>
#include <vector>

#include "super_screen_policy.h"

namespace crossdesk {

// The installed service or a portable user's Windows consent starts a
// dedicated helper that owns only Farlink's software devices.
// Closing its parent pipe, including on host crash, releases its devices.
class MttVddDisplay {
 public:
  MttVddDisplay() = default;
  ~MttVddDisplay() { Close(); }
  MttVddDisplay(const MttVddDisplay&) = delete;
  MttVddDisplay& operator=(const MttVddDisplay&) = delete;

  static bool Available();
  bool Add(super_screen_policy::Mode mode, std::wstring* device, std::string* error);
  bool RetirePrevious(std::string* error);
  void Close();

 private:
  friend class SessionVirtualDisplayWin;
  bool AddSlot(int slot, super_screen_policy::Mode mode,
               std::wstring* device, std::string* error);
  bool Start(super_screen_policy::Mode mode, std::string* error);
  bool Command(int slot, super_screen_policy::Mode mode,
               std::wstring* device, std::string* error);
  HANDLE pipe_ = INVALID_HANDLE_VALUE;
  HANDLE process_ = nullptr;
  int active_slot_ = -1;
  int previous_slot_ = -1;
};

// Owns up to kMaxSessionVirtualDisplays extended outputs, independently of
// Super Screen. Run creation and release on the provisioning worker, outside
// capture locks.
class SessionVirtualDisplayWin {
 public:
  static constexpr int kMaxSessionVirtualDisplays = 4;
  static bool IsSupported();
  // The device is the UTF-8 GDI source name (including the \\.\ prefix).
  // The key identifies that source and its single target for SwitchToKeyed.
  bool Create(std::string* out_display_device, std::string* out_display_key,
              std::string* out_error,
              super_screen_policy::Mode mode = {1920, 1080, 60});
  bool ReleaseKey(const std::string& display_key, std::string* out_error);
  bool Release(std::string* out_error);
  size_t ActiveCount() const { return entries_.size(); }

 private:
  struct Entry {
    int slot = -1;
    std::wstring device;
    std::string key;
  };
  MttVddDisplay display_;
  std::vector<Entry> entries_;
};

// Called exclusively from farlink_session_helper --super-screen-mttvdd.
inline constexpr char kMttVddHelperArgument[] = "--super-screen-mttvdd";
int RunMttVddHelper(const std::string& channel, bool (*trusted_parent)(DWORD));

}  // namespace crossdesk

#endif
