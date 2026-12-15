#include "platform/autostart_backend.h"

#import <Foundation/Foundation.h>
#import <ServiceManagement/ServiceManagement.h>

#include <limits.h>
#include <mach-o/dyld.h>

#include <cstdlib>
#include <filesystem>

namespace crossdesk::platform {
namespace {

constexpr char kLoginAgent[] = "cn.farlink.farlinkApp";

std::filesystem::path AutostartPath(const std::string& app_name) {
  const char* home = std::getenv("HOME");
  if (!home || !home[0]) return {};
  return std::filesystem::path(home) / "Library" / "LaunchAgents" /
         (app_name + ".plist");
}

bool ConfigureLaunchAgent(const std::string& app_name,
                          const std::string& executable_path, bool create) {
  const std::filesystem::path path = AutostartPath(app_name);
  if (path.empty()) return false;

  std::error_code error;
  @autoreleasepool {
    NSString* label = @(app_name.c_str());
    NSString* executable = @(executable_path.c_str());
    NSURL* url = [NSURL fileURLWithPath:@(path.c_str())];
    NSMutableDictionary* agent = [NSMutableDictionary dictionary];
    NSDictionary* existing = nil;
    NSArray* arguments = @[executable];
    const bool login_only = app_name == kLoginAgent;
    if (std::filesystem::exists(path, error)) {
      // Migrate our existing job without losing unrelated launchd overrides.
      existing = [NSDictionary dictionaryWithContentsOfURL:url error:nullptr];
      if (!existing) return false;
      arguments = existing[@"ProgramArguments"];
      if (![existing[@"Label"] isEqual:label] || ![arguments isKindOfClass:NSArray.class]) return !create;
      if (![arguments.firstObject isEqual:executable]) {
        // An explicit request can repair our own agent after the .app moved.
        if (!create || !login_only) return !create;
        arguments = @[executable];
      }
      if (!create && arguments.count != 1 && ![arguments containsObject:@"--autostart"])
        return true;
      [agent addEntriesFromDictionary:existing];
    } else {
      if (error) return false;
      if (!create) return true;
      std::filesystem::create_directories(path.parent_path(), error);
      if (error) return false;
      agent[@"Label"] = label;
    }
    if (![arguments containsObject:@"--autostart"])
      arguments = [arguments arrayByAddingObject:@"--autostart"];
    agent[@"ProgramArguments"] = arguments;
    agent[@"LimitLoadToSessionType"] = @"Aqua";
    agent[@"RunAtLoad"] = @YES;
    // Flutter's visible login preference must still let the user quit.
    agent[@"KeepAlive"] = login_only ? @NO : @YES;
    agent[@"ProcessType"] = @"Interactive";
    agent[@"AbandonProcessGroup"] = @NO;
    if ([agent isEqualToDictionary:existing]) return true;
    NSData* plist = [NSPropertyListSerialization
        dataWithPropertyList:agent format:NSPropertyListXMLFormat_v1_0
                     options:0 error:nullptr];
    return [plist writeToURL:url options:NSDataWritingAtomic error:nullptr];
  }
}

}  // namespace

std::string GetAutostartExecutablePath() {
  char path[PATH_MAX] = {};
  uint32_t size = sizeof(path);
  if (_NSGetExecutablePath(path, &size) != 0) return {};
  char resolved[PATH_MAX] = {};
  return realpath(path, resolved) ? std::string(resolved) : std::string(path);
}

bool EnableAutostart(const std::string& app_name,
                     const std::string& executable_path) {
  return ConfigureLaunchAgent(app_name, executable_path, true);
}

bool MigrateLegacyAutostart(const std::string& app_name) {
  const auto executable = GetAutostartExecutablePath();
  return !executable.empty() && ConfigureLaunchAgent(app_name, executable, false);
}

bool DisableAutostart(const std::string& app_name) {
  const std::filesystem::path path = AutostartPath(app_name);
  if (path.empty()) return false;
  std::error_code error;
  return std::filesystem::remove(path, error) && !error;
}

bool IsAutostartEnabled(const std::string& app_name) {
  const std::filesystem::path path = AutostartPath(app_name);
  std::error_code error;
  return !path.empty() && std::filesystem::is_regular_file(path, error);
}

VisibleLoginItem GetVisibleLoginItem() {
  if (@available(macOS 13.0, *)) {
    if (![NSBundle.mainBundle.bundleIdentifier isEqualToString:@(kLoginAgent)])
      return VisibleLoginItem::unsupported;
    const auto status = SMAppService.mainAppService.status;
    if (status == SMAppServiceStatusEnabled) return VisibleLoginItem::enabled;
    if (status == SMAppServiceStatusRequiresApproval) return VisibleLoginItem::needs_approval;
    // A moved or ad-hoc signed bundle may be unknown to ServiceManagement.
    return IsAutostartEnabled(kLoginAgent) ? VisibleLoginItem::enabled : VisibleLoginItem::absent;
  }
  return VisibleLoginItem::unsupported;
}

bool SetVisibleLoginItem(bool enabled) {
  if (@available(macOS 13.0, *)) {
    if (![NSBundle.mainBundle.bundleIdentifier isEqualToString:@(kLoginAgent)]) return false;
    SMAppService* service = SMAppService.mainAppService;
    const auto status = service.status;
    const bool registered = status == SMAppServiceStatusEnabled ||
                            status == SMAppServiceStatusRequiresApproval;
    if (enabled) {
      if (registered || (status != SMAppServiceStatusNotFound && [service registerAndReturnError:nullptr])) {
        if (IsAutostartEnabled(kLoginAgent)) DisableAutostart(kLoginAgent);
        return true;
      }
      const auto executable = GetAutostartExecutablePath();
      return !executable.empty() && EnableAutostart(kLoginAgent, executable);
    }
    if (registered) [service unregisterAndReturnError:nullptr];
    if (IsAutostartEnabled(kLoginAgent)) DisableAutostart(kLoginAgent);
    return GetVisibleLoginItem() == VisibleLoginItem::absent;
  }
  return false;
}

}  // namespace crossdesk::platform
