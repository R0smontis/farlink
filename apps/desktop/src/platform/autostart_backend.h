#ifndef CROSSDESK_PLATFORM_AUTOSTART_BACKEND_H_
#define CROSSDESK_PLATFORM_AUTOSTART_BACKEND_H_

#include <string>

namespace crossdesk::platform {

std::string GetAutostartExecutablePath();
bool EnableAutostart(const std::string& app_name,
                     const std::string& executable_path);
bool DisableAutostart(const std::string& app_name);
bool IsAutostartEnabled(const std::string& app_name);
// Upgrade existing login entries for this installation without enabling startup.
bool MigrateLegacyAutostart(const std::string& app_name);

// Flutter uses its own per-user entry. It never starts a service or changes
// Startup Apps approval, and an unregistered app is never registered at launch.
enum class VisibleLoginItem { unsupported, absent, enabled, needs_approval, unavailable };
#if defined(_WIN32) || defined(__APPLE__)
VisibleLoginItem GetVisibleLoginItem();
bool SetVisibleLoginItem(bool enabled);
#endif

}  // namespace crossdesk::platform

#endif  // CROSSDESK_PLATFORM_AUTOSTART_BACKEND_H_
