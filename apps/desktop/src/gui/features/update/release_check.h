#pragma once

#include <chrono>
#include <string>
#include <string_view>

namespace crossdesk::updates {

inline constexpr auto kCheckDeadline = std::chrono::seconds(8);

enum class CheckError {
  none,
  invalid_version,
  network,
  timeout,
  tls,
  rate_limited,
  http,
  invalid_response,
};

struct CheckResult {
  CheckError error = CheckError::none;
  int http_status = 0;
  std::string tag;
  std::string release_url;
};

// Selects the highest eligible release from the public GitHub response. A
// successful result with an empty tag means no newer release on this channel.
CheckResult SelectRelease(std::string_view current_version,
                          std::string_view json);

// Synchronous transport entry point. Call it off the GUI thread.
CheckResult CheckForUpdate(std::string_view current_version);

}  // namespace crossdesk::updates
