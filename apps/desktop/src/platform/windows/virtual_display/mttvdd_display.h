#ifndef FARLINK_MTT_VDD_DISPLAY_H_
#define FARLINK_MTT_VDD_DISPLAY_H_

#include <Windows.h>

#include <string>

#include "super_screen_policy.h"

namespace crossdesk {

// The installed service or a portable user's Windows consent starts a
// dedicated helper that owns only Farlink's software devices.
// Closing its parent pipe, including on host crash, releases both devices.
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
  bool Start(super_screen_policy::Mode mode, std::string* error);
  bool Command(int slot, super_screen_policy::Mode mode,
               std::wstring* device, std::string* error);
  HANDLE pipe_ = INVALID_HANDLE_VALUE;
  HANDLE process_ = nullptr;
  int active_slot_ = -1;
  int previous_slot_ = -1;
};

// Called exclusively from farlink_session_helper --super-screen-mttvdd.
inline constexpr char kMttVddHelperArgument[] = "--super-screen-mttvdd";
int RunMttVddHelper(const std::string& channel, bool (*trusted_parent)(DWORD));

}  // namespace crossdesk

#endif
