#include "desktop_automation.h"

#import <AppKit/AppKit.h>
#import <ImageIO/ImageIO.h>
#include <ApplicationServices/ApplicationServices.h>
#include <algorithm>
#include <chrono>
#include <deque>
#include <memory>
#include <stdexcept>

namespace crossdesk {
namespace {
using nlohmann::json;
using Element = std::shared_ptr<const __AXUIElement>;
Element Own(AXUIElementRef element) { return Element(element, [](auto value) { if (value) CFRelease(value); }); }
CFTypeRef Attribute(AXUIElementRef element, CFStringRef name) {
  CFTypeRef value = nullptr;
  AXUIElementCopyAttributeValue(element, name, &value);
  return value;
}
std::string String(CFTypeRef value) {
  if (!value || CFGetTypeID(value) != CFStringGetTypeID()) return {};
  char bytes[2048]{};
  CFIndex used = 0;
  const auto count = CFStringGetBytes(static_cast<CFStringRef>(value),
      CFRangeMake(0, std::min<CFIndex>(CFStringGetLength(static_cast<CFStringRef>(value)), 256)),
      kCFStringEncodingUTF8, 0, false, reinterpret_cast<UInt8*>(bytes), sizeof(bytes) - 1, &used);
  (void)count;
  return DesktopText(std::string(bytes, size_t(used)));
}
std::string Text(AXUIElementRef element, CFStringRef name) {
  const auto value = Attribute(element, name);
  auto result = String(value);
  if (value) CFRelease(value);
  return result;
}
void Accessible() { if (!AXIsProcessTrusted()) throw std::runtime_error("ACCESSIBILITY_PERMISSION_REQUIRED"); }
json Perform(Element element, const std::string& operation, const std::string& value) {
  Accessible();
  if (Text(element.get(), kAXSubroleAttribute) == "AXSecureTextField") throw std::runtime_error("SECURE_ELEMENT");
  AXError error = kAXErrorActionUnsupported;
  if (operation == "press") error = AXUIElementPerformAction(element.get(), kAXPressAction);
  else if (operation == "activate") {
    pid_t pid = 0;
    AXUIElementGetPid(element.get(), &pid);
    [[NSRunningApplication runningApplicationWithProcessIdentifier:pid] activateWithOptions:0];
    error = AXUIElementPerformAction(element.get(), kAXRaiseAction);
  } else if (operation == "focus") error = AXUIElementSetAttributeValue(element.get(), kAXFocusedAttribute, kCFBooleanTrue);
  else if (operation == "set_value") {
    const auto text = CFStringCreateWithBytes(nullptr, reinterpret_cast<const UInt8*>(value.data()), value.size(), kCFStringEncodingUTF8, false);
    if (!text) throw std::invalid_argument("INVALID_ARGUMENT");
    error = AXUIElementSetAttributeValue(element.get(), kAXValueAttribute, text);
    CFRelease(text);
  }
  if (error != kAXErrorSuccess) throw std::runtime_error(error == kAXErrorInvalidUIElement ? "STALE_ELEMENT" : "UI_ACTION_FAILED");
  return {{"accepted", true}};
}
DesktopSnapshot Tree(Element root, int limit, int depth) {
  Accessible();
  struct Entry { Element element; int depth, parent; };
  std::deque<Entry> queue{{root, 0, -1}};
  DesktopSnapshot result;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(1200);
  while (!queue.empty() && int(result.items.size()) < limit && std::chrono::steady_clock::now() < deadline) {
    auto entry = std::move(queue.front()); queue.pop_front();
    const auto element = entry.element.get();
    AXUIElementSetMessagingTimeout(element, .1f);
    const auto role = Text(element, kAXRoleAttribute);
    if (role.empty()) continue;
    const bool secure = Text(element, kAXSubroleAttribute) == "AXSecureTextField";
    json data{{"role", role}, {"name", Text(element, kAXTitleAttribute)}, {"parent", entry.parent}, {"secure", secure}};
    if (!secure) data["value"] = Text(element, kAXValueAttribute);
    CGPoint point{}; CGSize size{};
    auto position = Attribute(element, kAXPositionAttribute), extent = Attribute(element, kAXSizeAttribute);
    if (position && extent && CFGetTypeID(position) == AXValueGetTypeID() && CFGetTypeID(extent) == AXValueGetTypeID() &&
        AXValueGetValue(static_cast<AXValueRef>(position), kAXValueTypeCGPoint, &point) &&
        AXValueGetValue(static_cast<AXValueRef>(extent), kAXValueTypeCGSize, &size))
      data["bounds"] = {{"x", point.x}, {"y", point.y}, {"width", size.width}, {"height", size.height}};
    if (position) CFRelease(position);
    if (extent) CFRelease(extent);
    const int index = int(result.items.size());
    result.items.push_back({data,
      [element = entry.element](const auto& operation, const auto& value) { return Perform(element, operation, value); },
      [element = entry.element](int max, int levels) { return Tree(element, max, levels); }});
    CFIndex count = 0;
    if (AXUIElementGetAttributeValueCount(element, kAXChildrenAttribute, &count) != kAXErrorSuccess || count <= 0) continue;
    if (entry.depth >= depth) { result.truncated = true; continue; }
    const auto available = std::max(0, limit - int(result.items.size()) - int(queue.size()));
    if (count > available) result.truncated = true;
    CFArrayRef children = nullptr;
    if (available && AXUIElementCopyAttributeValues(element, kAXChildrenAttribute, 0, std::min<CFIndex>(count, available), &children) == kAXErrorSuccess) {
      for (CFIndex index = 0; index < CFArrayGetCount(children); ++index) {
        const auto child = static_cast<AXUIElementRef>(CFArrayGetValueAtIndex(children, index));
        if (CFGetTypeID(child) == AXUIElementGetTypeID()) {
          CFRetain(child); queue.push_back({Own(child), entry.depth + 1, int(result.items.size()) - 1});
        }
      }
      CFRelease(children);
    }
  }
  result.truncated |= !queue.empty();
  return result;
}
} // namespace
static NSString* LocalizedApplicationName(NSBundle* bundle, NSString* path) {
  // Read the OS user's actual AppleLanguages preference (not the calling app's
  // own lproj list, which only declares English for Farlink and otherwise makes
  // NSURLLocalizedNameKey / localizedInfoDictionary return English names for
  // /System/Applications on Chinese macOS).
  NSArray* appleLangs = [NSUserDefaults.standardUserDefaults arrayForKey:@"AppleLanguages"];
  NSString* preferredLang =
      (appleLangs.count > 0 && [appleLangs.firstObject isKindOfClass:NSString.class])
          ? appleLangs.firstObject
          : (NSLocale.preferredLanguages.firstObject ?: @"");

  if (bundle && preferredLang.length) {
    NSMutableArray<NSString*>* candidates = [NSMutableArray array];
    if ([preferredLang hasPrefix:@"zh-Hant"] || [preferredLang hasPrefix:@"zh_TW"] ||
        [preferredLang hasPrefix:@"zh-TW"] || [preferredLang hasPrefix:@"zh-HK"]) {
      [candidates addObjectsFromArray:@[@"zh_TW", @"zh-Hant", @"zh_HK", @"zh-Hant-TW"]];
    } else if ([preferredLang hasPrefix:@"zh"]) {
      [candidates addObjectsFromArray:@[@"zh_CN", @"zh-Hans", @"zh_Hans", @"zh-Hans-CN"]];
    } else {
      [candidates addObject:preferredLang];
      NSString* langPrefix = [preferredLang componentsSeparatedByString:@"-"].firstObject;
      if (langPrefix.length && ![langPrefix isEqualToString:preferredLang]) {
        [candidates addObject:langPrefix];
      }
    }

    // macOS 13+ stores /System/Applications localized names in InfoPlist.loctable.
    NSString* loctablePath = [bundle pathForResource:@"InfoPlist" ofType:@"loctable"];
    if (loctablePath.length) {
      NSDictionary* table = [NSDictionary dictionaryWithContentsOfFile:loctablePath];
      if ([table isKindOfClass:NSDictionary.class]) {
        for (NSString* lang in candidates) {
          id entry = table[lang];
          if (![entry isKindOfClass:NSDictionary.class]) continue;
          for (NSString* key in @[@"CFBundleDisplayName", @"CFBundleName"]) {
            id value = entry[key];
            if ([value isKindOfClass:NSString.class] && [value length]) return value;
          }
        }
      }
    }

    // Classic *.lproj/InfoPlist.strings for third-party & older bundles.
    for (NSString* lproj in candidates) {
      NSString* stringsPath = [bundle pathForResource:@"InfoPlist"
                                               ofType:@"strings"
                                          inDirectory:nil
                                      forLocalization:lproj];
      if (!stringsPath.length) continue;
      NSDictionary* dict = [NSDictionary dictionaryWithContentsOfFile:stringsPath];
      if (![dict isKindOfClass:NSDictionary.class]) continue;
      for (NSString* key in @[@"CFBundleDisplayName", @"CFBundleName"]) {
        id value = dict[key];
        if ([value isKindOfClass:NSString.class] && [value length]) return value;
      }
    }
  }

  NSURL* url = path.length ? [NSURL fileURLWithPath:path] : nil;
  NSString* urlLocalized = nil;
  if (url && [url getResourceValue:&urlLocalized forKey:NSURLLocalizedNameKey error:nil] &&
      urlLocalized.length) {
    if ([urlLocalized.pathExtension.lowercaseString isEqualToString:@"app"])
      urlLocalized = urlLocalized.stringByDeletingPathExtension;
    if (urlLocalized.length) return urlLocalized;
  }
  NSString* display = [NSFileManager.defaultManager displayNameAtPath:path];
  if ([display.pathExtension.lowercaseString isEqualToString:@"app"])
    display = display.stringByDeletingPathExtension;
  if (display.length) return display;
  for (NSDictionary* dictionary in @[bundle.localizedInfoDictionary ?: @{}, bundle.infoDictionary ?: @{}]) {
    for (NSString* key in @[@"CFBundleDisplayName", @"CFBundleName"]) {
      id value = dictionary[key];
      if ([value isKindOfClass:NSString.class] && [value length]) return value;
    }
  }
  return display ?: @"";
}

nlohmann::json DesktopCapabilities() {
  return {{"available", true}, {"backend", "macos-ax"}, {"accessibility_permission", bool(AXIsProcessTrusted())},
    {"windows", bool(AXIsProcessTrusted())}, {"tree", bool(AXIsProcessTrusted())}, {"launch", true},
    {"list_installed_apps", true}, {"open_url", true}};
}
std::vector<DesktopApplication> DesktopInstalledApps() {
  @autoreleasepool {
    std::vector<DesktopApplication> apps;
    NSFileManager* manager = NSFileManager.defaultManager;
    NSMutableSet<NSString*>* seen = [NSMutableSet set];
    for (NSString* root in @[@"/Applications", [@"~/Applications" stringByExpandingTildeInPath], @"/System/Applications"]) {
      NSDirectoryEnumerator<NSURL*>* contents = [manager enumeratorAtURL:[NSURL fileURLWithPath:root]
          includingPropertiesForKeys:@[NSURLIsDirectoryKey]
          options:NSDirectoryEnumerationSkipsHiddenFiles | NSDirectoryEnumerationSkipsPackageDescendants
          errorHandler:nil];
      for (NSURL* url in contents) {
        @autoreleasepool {
          if (contents.level >= 3) [contents skipDescendants];
          if (![url.pathExtension.lowercaseString isEqualToString:@"app"]) continue;
          [contents skipDescendants];
          NSBundle* bundle = [NSBundle bundleWithURL:url];
          if (!bundle.executableURL) continue;
          NSString* path = url.path;
          NSString* display = LocalizedApplicationName(bundle, path);
          NSString* key = bundle.bundleIdentifier ?: url.URLByResolvingSymlinksInPath.path;
          if (!display.length || !key.length || [seen containsObject:key]) continue;
          std::string name = display.UTF8String ?: "";
          if (DesktopUninstaller(name)) continue;
          [seen addObject:key];
          apps.push_back({std::move(name), path.UTF8String, {}});
        }
      }
    }
    return apps;
  }
}
std::string DesktopApplicationIcon(const DesktopApplication& app, int size) {
  @autoreleasepool {
    NSString* path = [NSString stringWithUTF8String:app.path.c_str()];
    NSImage* image = path ? [NSWorkspace.sharedWorkspace iconForFile:path] : nil;
    if (!image) return {};
    const int target = std::max(16, std::min(size, kDesktopIconEdge));
    // CoreGraphics rendering is safe on the automation worker; a detailed icon
    // that does not fit at the target edge is stepped down only when needed.
    // Request a high-DPI representation (256pt) so NSImage never picks a tiny
    // 32x32 bitmap rep from .icns before we downscale cleanly to target edge.
    NSRect hiResRect = NSMakeRect(0, 0, 256, 256);
    CGImageRef bestSource =
        [image CGImageForProposedRect:&hiResRect context:nil hints:nil];
    for (int edge = target; edge >= 16; edge /= 2) {
      NSRect proposed = NSMakeRect(0, 0, edge, edge);
      CGImageRef source = bestSource
          ? bestSource
          : [image CGImageForProposedRect:&proposed context:nil hints:nil];
      if (!source) return {};
      CGColorSpaceRef space = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
      if (!space) return {};
      CGContextRef context = CGBitmapContextCreate(nullptr, static_cast<size_t>(edge),
          static_cast<size_t>(edge), 8, 0, space, kCGImageAlphaPremultipliedLast);
      CGColorSpaceRelease(space);
      if (!context) return {};
      CGContextSetInterpolationQuality(context, kCGInterpolationHigh);
      CGContextDrawImage(context, CGRectMake(0, 0, edge, edge), source);
      CGImageRef scaled = CGBitmapContextCreateImage(context);
      CGContextRelease(context);
      if (!scaled) return {};
      CFMutableDataRef data = CFDataCreateMutable(kCFAllocatorDefault, 0);
      CGImageDestinationRef destination = data
          ? CGImageDestinationCreateWithData(data, CFSTR("public.png"), 1, nullptr) : nullptr;
      bool encoded = false;
      if (destination) {
        CGImageDestinationAddImage(destination, scaled, nullptr);
        encoded = CGImageDestinationFinalize(destination);
        CFRelease(destination);
      }
      CGImageRelease(scaled);
      if (encoded && data && CFDataGetLength(data) > 0 &&
          static_cast<size_t>(CFDataGetLength(data)) <= kDesktopIconBase64 / 4 * 3) {
        NSData* png = CFBridgingRelease(data);
        NSString* base64 = [png base64EncodedStringWithOptions:0];
        return base64.UTF8String ? std::string(base64.UTF8String) : std::string{};
      }
      if (data) CFRelease(data);
    }
    return {};
  }
}
DesktopSnapshot DesktopTree(int pid, int limit, int depth) {
  @autoreleasepool {
    if (!pid) pid = NSWorkspace.sharedWorkspace.frontmostApplication.processIdentifier;
    if (pid <= 0) throw std::runtime_error("APPLICATION_UNAVAILABLE");
    return Tree(Own(AXUIElementCreateApplication(pid)), limit, depth);
  }
}
DesktopSnapshot DesktopWindows() {
  @autoreleasepool {
    DesktopSnapshot result;
    const auto front = NSWorkspace.sharedWorkspace.frontmostApplication.processIdentifier;
    // AX window references provide exact activation targets when permission is present.
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(1200);
    Accessible();
    for (NSRunningApplication* app in NSWorkspace.sharedWorkspace.runningApplications) {
      if (std::chrono::steady_clock::now() >= deadline) { result.truncated = true; break; }
      if (app.activationPolicy != NSApplicationActivationPolicyRegular) continue;
      auto application = Own(AXUIElementCreateApplication(app.processIdentifier));
      AXUIElementSetMessagingTimeout(application.get(), .1f);
      const auto raw = Attribute(application.get(), kAXWindowsAttribute);
      if (raw && CFGetTypeID(raw) == CFArrayGetTypeID()) {
        const auto windows = static_cast<CFArrayRef>(raw);
        for (CFIndex index = 0; index < CFArrayGetCount(windows) && result.items.size() < 128; ++index) {
          if (std::chrono::steady_clock::now() >= deadline) { result.truncated = true; break; }
          const auto window = static_cast<AXUIElementRef>(CFArrayGetValueAtIndex(windows, index));
          if (CFGetTypeID(window) != AXUIElementGetTypeID()) continue;
          CFRetain(window); const auto element = Own(window);
          const auto main = Attribute(window, kAXMainAttribute);
          const bool foreground = app.processIdentifier == front && main == kCFBooleanTrue;
          if (main) CFRelease(main);
          result.items.push_back({{{"role", "window"}, {"name", Text(window, kAXTitleAttribute)},
              {"application", DesktopText(app.localizedName.UTF8String ?: "")}, {"pid", app.processIdentifier}, {"foreground", foreground}, {"foreground_application", app.processIdentifier == front}},
            [element](const auto& operation, const auto& value) { return Perform(element, operation, value); },
            [element](int max, int levels) { return Tree(element, max, levels); }});
        }
      }
      if (raw) CFRelease(raw);
      if (result.items.size() >= 128) { result.truncated = true; break; }
    }
    if (!AXIsProcessTrusted()) throw std::runtime_error("ACCESSIBILITY_PERMISSION_REQUIRED");
    return result;
  }
}
nlohmann::json DesktopLaunch(const std::string& application) {
  @autoreleasepool {
    NSString* value = [NSString stringWithUTF8String:application.c_str()];
    if (!value.length) throw std::runtime_error("APPLICATION_UNAVAILABLE");
    NSURL* url = [value hasPrefix:@"/"] ? [NSURL fileURLWithPath:value] :
        [NSWorkspace.sharedWorkspace URLForApplicationWithBundleIdentifier:value];
    if (!url || ![url.path.pathExtension.lowercaseString isEqualToString:@"app"] ||
        ![NSBundle bundleWithURL:url].executableURL)
      throw std::runtime_error("APPLICATION_UNAVAILABLE");
    dispatch_semaphore_t done = dispatch_semaphore_create(0);
    __block BOOL opened = NO;
    void (^completion)(NSRunningApplication*, NSError*) = ^(NSRunningApplication* app, NSError* error) {
      opened = app != nil && error == nil;
      dispatch_semaphore_signal(done);
    };
    [NSWorkspace.sharedWorkspace openApplicationAtURL:url
        configuration:NSWorkspaceOpenConfiguration.configuration
        completionHandler:completion];
    if ([NSThread isMainThread]) {
      const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
      while (dispatch_semaphore_wait(done, DISPATCH_TIME_NOW) != 0 &&
             std::chrono::steady_clock::now() < deadline) {
        [[NSRunLoop currentRunLoop] runMode:NSDefaultRunLoopMode
                                 beforeDate:[NSDate dateWithTimeIntervalSinceNow:0.01]];
      }
    } else {
      dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 5 * NSEC_PER_SEC));
    }
    if (!opened) throw std::runtime_error("UI_ACTION_FAILED");
    return {{"ok", true}, {"accepted", true}, {"state", "launched"}};
  }
}
nlohmann::json DesktopOpenUrl(const std::string& value) {
  @autoreleasepool {
    NSURL* url = [NSURL URLWithString:[NSString stringWithUTF8String:value.c_str()]];
    if (!url || ![NSWorkspace.sharedWorkspace openURL:url]) throw std::runtime_error("UI_ACTION_FAILED");
    return {{"ok", true}, {"accepted", true}};
  }
}
} // namespace crossdesk
