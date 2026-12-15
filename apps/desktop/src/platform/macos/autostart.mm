#include "platform/autostart_backend.h"

#import <Foundation/Foundation.h>
#import <ServiceManagement/ServiceManagement.h>

#include <limits.h>
#include <mach-o/dyld.h>

#include <cstdlib>
#include <filesystem>

namespace crossdesk::platform {
namespace {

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
    if (std::filesystem::exists(path, error)) {
      // Migrate our existing job without losing unrelated launchd overrides.
      existing = [NSDictionary dictionaryWithContentsOfURL:url error:nullptr];
      if (!existing) return false;
      arguments = existing[@"ProgramArguments"];
      if (![existing[@"Label"] isEqual:label] || ![arguments isKindOfClass:NSArray.class] ||
          ![arguments.firstObject isEqual:executable]) return !create;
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
    agent[@"KeepAlive"] = @YES;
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
  return !path.empty() && std::filesystem::is_regular_file(path);
}

VisibleLoginItem GetVisibleLoginItem() {
  if (@available(macOS 13.0, *)) {
    if (![NSBundle.mainBundle.bundleIdentifier isEqualToString:@"cn.farlink.farlinkApp"])
      return VisibleLoginItem::unsupported;
    switch (SMAppService.mainAppService.status) {
      case SMAppServiceStatusNotRegistered: return VisibleLoginItem::absent;
      case SMAppServiceStatusEnabled: return VisibleLoginItem::enabled;
      case SMAppServiceStatusRequiresApproval: return VisibleLoginItem::needs_approval;
      case SMAppServiceStatusNotFound: return VisibleLoginItem::unavailable;
    }
  }
  return VisibleLoginItem::unsupported;
}

bool SetVisibleLoginItem(bool enabled) {
  if (@available(macOS 13.0, *)) {
    const auto state = GetVisibleLoginItem();
    if (state == VisibleLoginItem::unsupported || state == VisibleLoginItem::unavailable)
      return false;
    if (enabled && (state == VisibleLoginItem::enabled || state == VisibleLoginItem::needs_approval))
      return true;
    if (!enabled && state == VisibleLoginItem::absent) return true;
    return enabled ? [SMAppService.mainAppService registerAndReturnError:nullptr]
                   : [SMAppService.mainAppService unregisterAndReturnError:nullptr];
  }
  return false;
}

}  // namespace crossdesk::platform
