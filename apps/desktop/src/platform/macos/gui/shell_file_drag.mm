#include "platform/shell_file_drag.h"

#import <AppKit/AppKit.h>
#import <ApplicationServices/ApplicationServices.h>
#import <CoreGraphics/CoreGraphics.h>
#import <CoreServices/CoreServices.h>
#import <objc/runtime.h>
#include <dispatch/dispatch.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <sys/types.h>
#include <memory>
#include <mutex>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include "gui/features/file_transfer/shell_drag_controller.h"
#include "rd_log.h"
#include "platform/macos/input/mac_injected_event.h"

using crossdesk::get_logger;
using crossdesk::shell_drag::DropCallbacks;
using crossdesk::shell_drag::Operation;
using ShellPoint = crossdesk::shell_drag::Point;

// AppKit can choose either the Flutter view or its window as a drag destination.
// Both use the same target, preserving the native backend for unrelated drags.
namespace {

constexpr CFIndex kPathBufferSize = 4096;
constexpr int kMaxAccessibilityDepth = 32;
constexpr CFIndex kMaxSelectedChildren = 4096;
constexpr float kAccessibilityTimeout = 0.2f;

class CFAuto {
 public:
  explicit CFAuto(CFTypeRef value = nullptr) : value_(value) {}
  ~CFAuto() {
    if (value_) CFRelease(value_);
  }
  CFAuto(const CFAuto&) = delete;
  CFAuto& operator=(const CFAuto&) = delete;
  CFAuto(CFAuto&& other) noexcept : value_(other.value_) { other.value_ = nullptr; }
  CFAuto& operator=(CFAuto&& other) noexcept {
    if (this != &other) {
      if (value_) CFRelease(value_);
      value_ = other.value_;
      other.value_ = nullptr;
    }
    return *this;
  }
  CFTypeRef get() const { return value_; }
  explicit operator bool() const { return value_ != nullptr; }

 private:
  CFTypeRef value_ = nullptr;
};

struct AXDeleter {
  void operator()(AXUIElementRef element) const {
    if (element) CFRelease(element);
  }
};
using AXRef = std::unique_ptr<std::remove_pointer_t<AXUIElementRef>, AXDeleter>;

std::string CFStringToUtf8(CFStringRef value) {
  if (!value) return {};
  const CFIndex length = CFStringGetLength(value);
  if (length <= 0 || length > (1 << 20)) return {};
  const CFIndex capacity = CFStringGetMaximumSizeForEncoding(length, kCFStringEncodingUTF8);
  if (capacity <= 0 || capacity > (1 << 24)) return {};
  std::string result(static_cast<size_t>(capacity), '\0');
  CFIndex used = 0;
  if (!CFStringGetBytes(value, CFRangeMake(0, length), kCFStringEncodingUTF8, 0, false,
                        reinterpret_cast<UInt8*>(result.data()), capacity, &used) ||
      used <= 0) {
    return {};
  }
  result.resize(static_cast<size_t>(used));
  return result;
}

bool CFValueToFilePath(CFTypeRef value, std::string* path) {
  if (!value || !path) return false;
  CFURLRef url = nullptr;
  CFURLRef created = nullptr;
  if (CFGetTypeID(value) == CFURLGetTypeID()) {
    url = static_cast<CFURLRef>(value);
  } else if (CFGetTypeID(value) == CFStringGetTypeID()) {
    CFStringRef text = static_cast<CFStringRef>(value);
    // AXDocument and AXURL are file URLs. Refuse arbitrary path-like strings
    // so a malformed accessibility value cannot be mistaken for a shell path.
    if (!CFStringHasPrefix(text, CFSTR("file://"))) return false;
    created = CFURLCreateWithString(kCFAllocatorDefault, text, nullptr);
    if (!created) return false;
    url = created;
  }
  bool ok = false;
  if (url) {
    @autoreleasepool {
      // Finder item URLs are file-reference URLs (file:///.file/id=...).
      // NSURL.filePathURL resolves those to the real POSIX path; converting the
      // CFURL directly would leave the opaque "/.file/id=..." spelling.
      NSURL* ns_url = (__bridge NSURL*)url;
      NSURL* file_url = ns_url.isFileURL ? ns_url.filePathURL : nil;
      NSString* file_path = file_url.path;
      if (file_path.isAbsolutePath) {
        NSData* data = [file_path dataUsingEncoding:NSUTF8StringEncoding
                                allowLossyConversion:NO];
        if (data.length > 0 && data.length < kPathBufferSize) {
          std::string result(static_cast<const char*>(data.bytes),
                             static_cast<size_t>(data.length));
          while (result.size() > 1 && result.back() == '/') result.pop_back();
          if (result.front() == '/' && result.find('\0') == std::string::npos) {
            *path = std::move(result);
            ok = true;
          }
        }
      }
    }
  }
  if (created) CFRelease(created);
  return ok;
}

CFTypeRef CopyAccessibilityAttribute(AXUIElementRef element, CFStringRef name) {
  CFTypeRef value = nullptr;
  if (!element || !name) return nullptr;
  if (AXUIElementCopyAttributeValue(element, name, &value) != kAXErrorSuccess) return nullptr;
  return value;
}

std::string AccessibilityString(AXUIElementRef element, CFStringRef name) {
  CFAuto value(CopyAccessibilityAttribute(element, name));
  if (!value || CFGetTypeID(value.get()) != CFStringGetTypeID()) return {};
  return CFStringToUtf8(static_cast<CFStringRef>(value.get()));
}

bool AccessibilityBool(AXUIElementRef element, CFStringRef name) {
  CFAuto value(CopyAccessibilityAttribute(element, name));
  return value && CFGetTypeID(value.get()) == CFBooleanGetTypeID() &&
         CFBooleanGetValue(static_cast<CFBooleanRef>(value.get()));
}

bool AccessibilityURLPath(AXUIElementRef element, CFStringRef name, std::string* path) {
  CFAuto value(CopyAccessibilityAttribute(element, name));
  return value && CFValueToFilePath(value.get(), path);
}

bool AccessibilityProxyPath(AXUIElementRef window, std::string* path) {
  // Finder exposes the current folder through the title-bar proxy icon even
  // when AXDocument is empty. The AXProxy value is normally an AXUIElement
  // whose AXURL is the folder; tolerate a direct URL/string on other releases.
  CFAuto value(CopyAccessibilityAttribute(window, kAXProxyAttribute));
  if (!value) return false;
  if (CFGetTypeID(value.get()) == AXUIElementGetTypeID()) {
    AXUIElementRef proxy = static_cast<AXUIElementRef>(const_cast<void*>(value.get()));
    AXUIElementSetMessagingTimeout(proxy, kAccessibilityTimeout);
    return AccessibilityURLPath(proxy, kAXURLAttribute, path);
  }
  return CFValueToFilePath(value.get(), path);
}

bool FinderAutomationAllowed(bool allow_prompt) {
  AEAddressDesc address{};
  const char* bundle = "com.apple.finder";
  if (AECreateDesc(typeApplicationBundleID, bundle, static_cast<Size>(strlen(bundle)),
                   &address) != noErr) {
    return false;
  }
  OSStatus permission =
      AEDeterminePermissionToAutomateTarget(&address, typeWildCard, typeWildCard, false);
  if (permission == errAEEventWouldRequireUserConsent && allow_prompt) {
    // The user just released a drag over a Finder folder and the shipping
    // plist explains why automation is needed. This is the only prompting
    // path; tests and passive resolution stay silent.
    permission = AEDeterminePermissionToAutomateTarget(&address, typeWildCard, typeWildCard,
                                                       true);
  }
  AEDisposeDesc(&address);
  return permission == noErr;
}

std::string FinderWindowDirectory(CGWindowID window_id, CGRect window_bounds, bool allow_prompt) {
  if ((window_id == kCGNullWindowID && CGRectIsEmpty(window_bounds)) ||
      !FinderAutomationAllowed(allow_prompt)) {
    return {};
  }
  if (!NSThread.isMainThread) {
    auto result = std::make_shared<std::string>();
    dispatch_semaphore_t completed = dispatch_semaphore_create(0);
    dispatch_async(dispatch_get_main_queue(), ^{
      *result = FinderWindowDirectory(window_id, window_bounds, allow_prompt);
      dispatch_semaphore_signal(completed);
    });
    if (dispatch_semaphore_wait(completed, dispatch_time(DISPATCH_TIME_NOW, 2 * NSEC_PER_SEC))) return {};
    return *result;
  }
  // Match by WindowServer ID first; if macOS Finder's scripting window ID
  // diverges (e.g. tabbed Finder windows on macOS 15/26), fall back to matching
  // window bounds {left, top, right, bottom}.
  const int bx1 = static_cast<int>(std::lround(CGRectGetMinX(window_bounds)));
  const int by1 = static_cast<int>(std::lround(CGRectGetMinY(window_bounds)));
  const int bx2 = static_cast<int>(std::lround(CGRectGetMaxX(window_bounds)));
  const int by2 = static_cast<int>(std::lround(CGRectGetMaxY(window_bounds)));
  NSString* source = [NSString stringWithFormat:
      @"tell application id \"com.apple.finder\"\n"
       "  try\n"
       "    return URL of target of Finder window id %u\n"
       "  end try\n"
       "  repeat with w in Finder windows\n"
       "    try\n"
       "      set b to bounds of w\n"
       "      set dx1 to (item 1 of b) - %d\n"
       "      if dx1 < 0 then set dx1 to -dx1\n"
       "      set dy1 to (item 2 of b) - %d\n"
       "      if dy1 < 0 then set dy1 to -dy1\n"
       "      set dx2 to (item 3 of b) - %d\n"
       "      if dx2 < 0 then set dx2 to -dx2\n"
       "      set dy2 to (item 4 of b) - %d\n"
       "      if dy2 < 0 then set dy2 to -dy2\n"
       "      if dx1 <= 24 and dy1 <= 48 and dx2 <= 24 and dy2 <= 48 then\n"
       "        return URL of target of w\n"
       "      end if\n"
       "    end try\n"
       "  end repeat\n"
       "  return \"\"\n"
       "end tell",
      window_id, bx1, by1, bx2, by2];
  NSAppleScript* script = [[NSAppleScript alloc] initWithSource:source];
  NSDictionary* error = nil;
  NSString* url = [script executeAndReturnError:&error].stringValue;
  std::string path;
  if (!error && url.length > 0) CFValueToFilePath((__bridge CFStringRef)url, &path);
  return path;
}

std::vector<std::string> FinderSelectionPaths(bool allow_prompt) {
  if (!FinderAutomationAllowed(allow_prompt)) return {};
  if (!NSThread.isMainThread) {
    auto result = std::make_shared<std::vector<std::string>>();
    dispatch_semaphore_t completed = dispatch_semaphore_create(0);
    dispatch_async(dispatch_get_main_queue(), ^{
      *result = FinderSelectionPaths(false);
      dispatch_semaphore_signal(completed);
    });
    if (dispatch_semaphore_wait(completed, dispatch_time(DISPATCH_TIME_NOW, 2 * NSEC_PER_SEC)))
      return {};
    return *result;
  }
  NSString* source = [NSString stringWithUTF8String:
      "tell application id \"com.apple.finder\"\n"
      "set chosenItems to selection\n"
      "if (count of chosenItems) is 0 then return \"\"\n"
      "set output to \"\"\n"
      "repeat with chosenItem in chosenItems\n"
      "  try\n"
      "    set output to output & (POSIX path of (chosenItem as alias)) & linefeed\n"
      "  end try\n"
      "end repeat\n"
      "return output\n"
      "end tell"];
  if (!source) return {};
  NSAppleScript* script = [[NSAppleScript alloc] initWithSource:source];
  NSDictionary* error = nil;
  NSString* output = [script executeAndReturnError:&error].stringValue;
  if (error || !output) return {};
  std::vector<std::string> paths;
  for (NSString* line in [output componentsSeparatedByString:@"\n"]) {
    if (line.length == 0) continue;
    std::string value = CFStringToUtf8((__bridge CFStringRef)line);
    while (value.size() > 1 && value.back() == '/') value.pop_back();
    if (value.empty() || value.front() != '/' || value.size() >= kPathBufferSize ||
        value.find('\0') != std::string::npos)
      continue;
    if (std::find(paths.begin(), paths.end(), value) == paths.end())
      paths.push_back(std::move(value));
  }
  return paths;
}

std::vector<std::string> AccessibilityChildPaths(AXUIElementRef element, CFStringRef name) {
  std::vector<std::string> paths;
  CFAuto value(CopyAccessibilityAttribute(element, name));
  if (!value || CFGetTypeID(value.get()) != CFArrayGetTypeID()) return paths;
  CFArrayRef array = static_cast<CFArrayRef>(value.get());
  CFIndex count = CFArrayGetCount(array);
  if (count <= 0) return paths;
  count = std::min<CFIndex>(count, kMaxSelectedChildren);
  for (CFIndex index = 0; index < count; ++index) {
    CFTypeRef item = CFArrayGetValueAtIndex(array, index);
    if (!item || CFGetTypeID(item) != AXUIElementGetTypeID()) continue;
    AXUIElementRef child = static_cast<AXUIElementRef>(const_cast<void*>(item));
    AXUIElementSetMessagingTimeout(child, kAccessibilityTimeout);
    std::string path;
    if (AccessibilityURLPath(child, kAXURLAttribute, &path) &&
        std::find(paths.begin(), paths.end(), path) == paths.end()) {
      paths.push_back(std::move(path));
    }
  }
  return paths;
}

struct HitElement {
  AXRef element;
  pid_t pid = 0;
};

HitElement AccessibilityElementAtPoint(ShellPoint point) {
  // Read the existing permission only. Never show a prompt or open System
  // Settings from a drag gesture.
  if (!AXIsProcessTrusted()) return {};
  if (!std::isfinite(point.x) || !std::isfinite(point.y)) return {};
  AXRef system(AXUIElementCreateSystemWide());
  if (!system) return {};
  AXUIElementSetMessagingTimeout(system.get(), kAccessibilityTimeout);
  AXUIElementRef raw = nullptr;
  if (AXUIElementCopyElementAtPosition(system.get(), static_cast<float>(point.x),
                                      static_cast<float>(point.y), &raw) != kAXErrorSuccess ||
      !raw) {
    return {};
  }
  AXRef element(raw);
  AXUIElementSetMessagingTimeout(element.get(), kAccessibilityTimeout);
  pid_t pid = 0;
  if (AXUIElementGetPid(element.get(), &pid) != kAXErrorSuccess || pid <= 0) return {};
  return {std::move(element), pid};
}

struct TopWindow {
  bool found = false;
  pid_t pid = 0;
  // Finder's normal windows are layer 0. Negative layers are the desktop and
  // other system surfaces. The list is ordered front to back.
  NSInteger layer = 0;
  CGWindowID id = kCGNullWindowID;
  CGRect bounds = CGRectZero;
};

bool IsNonOccludingSystemOverlay(pid_t pid, NSInteger layer, CGRect rect, NSString* owner_name) {
  // Tiny 1x1-4x4 helper/hot-corner windows (e.g. screenshot tools) never occlude Finder.
  if (rect.size.width <= 4.0 || rect.size.height <= 4.0) return true;
  if (layer <= 0) return false;
  // Ignore our own floating click-through overlays (e.g. HostAnnotationOverlay).
  if (pid == getpid()) return true;
  if ([owner_name isEqualToString:@"Window Server"]) return true;
  NSRunningApplication* app = [NSRunningApplication runningApplicationWithProcessIdentifier:pid];
  NSString* bundle = app.bundleIdentifier ?: @"";
  if ([bundle isEqualToString:@"com.apple.dock"] ||
      [bundle isEqualToString:@"com.apple.notificationcenterui"] ||
      [bundle isEqualToString:@"com.apple.controlcenter"] ||
      [bundle isEqualToString:@"com.apple.WindowManager"] ||
      [bundle isEqualToString:@"com.apple.universalcontrol"] ||
      [bundle isEqualToString:@"com.apple.CursorUIViewService"] ||
      [bundle isEqualToString:@"com.apple.ScreenCaptureUI"]) {
    return true;
  }
  return false;
}

TopWindow TopmostWindowAt(ShellPoint point) {
  if (!std::isfinite(point.x) || !std::isfinite(point.y)) return {};
  CFArrayRef raw = CGWindowListCopyWindowInfo(kCGWindowListOptionOnScreenOnly, kCGNullWindowID);
  NSArray<NSDictionary*>* windows = CFBridgingRelease(raw);
  const CGPoint location = CGPointMake(point.x, point.y);
  for (NSDictionary* window in windows) {
    NSNumber* alpha = window[(__bridge NSString*)kCGWindowAlpha];
    if (alpha && alpha.doubleValue <= 0.01) continue;
    NSDictionary* bounds = window[(__bridge NSString*)kCGWindowBounds];
    CGRect rect = CGRectZero;
    if (!bounds ||
        !CGRectMakeWithDictionaryRepresentation((__bridge CFDictionaryRef)bounds, &rect) ||
        !CGRectContainsPoint(rect, location)) {
      continue;
    }
    NSNumber* owner = window[(__bridge NSString*)kCGWindowOwnerPID];
    NSNumber* layer = window[(__bridge NSString*)kCGWindowLayer];
    NSString* owner_name = window[(__bridge NSString*)kCGWindowOwnerName] ?: @"";
    // The hardware cursor and the drag image are windows at the release point.
    // Neither is hit-testable. Menus and normal application windows still occlude Finder.
    if (layer.integerValue == CGWindowLevelForKey(kCGCursorWindowLevelKey) ||
        layer.integerValue == CGWindowLevelForKey(kCGDraggingWindowLevelKey)) continue;
    if (!owner) continue;
    if (IsNonOccludingSystemOverlay(static_cast<pid_t>(owner.intValue), layer.integerValue,
                                    rect, owner_name)) {
      continue;
    }
    return {true, static_cast<pid_t>(owner.intValue),
            layer.integerValue, [window[(__bridge NSString*)kCGWindowNumber] unsignedIntValue],
            rect};
  }
  return {};
}

bool IsFinderProcess(pid_t pid) {
  if (pid <= 0) return false;
  NSRunningApplication* application =
      [NSRunningApplication runningApplicationWithProcessIdentifier:pid];
  return application != nil &&
         [application.bundleIdentifier isEqualToString:@"com.apple.finder"];
}

struct PathInfo {
  bool exists = false;
  bool directory = false;
  bool package = false;
};

PathInfo InspectPath(const std::string& path) {
  PathInfo info;
  if (path.empty() || path.front() != '/' || path.size() >= kPathBufferSize ||
      path.find('\0') != std::string::npos) {
    return info;
  }
  @autoreleasepool {
    NSString* text = [NSString stringWithUTF8String:path.c_str()];
    if (text.length == 0) return info;
    NSURL* url = [NSURL fileURLWithPath:text];
    NSNumber* is_directory = nil;
    NSNumber* is_package = nil;
    NSError* error = nil;
    if (![url getResourceValue:&is_directory forKey:NSURLIsDirectoryKey error:&error] ||
        !is_directory) {
      return info;
    }
    error = nil;
    if (![url getResourceValue:&is_package forKey:NSURLIsPackageKey error:&error] ||
        !is_package) {
      return info;
    }
    info.exists = true;
    info.directory = is_directory.boolValue;
    info.package = is_package.boolValue;
  }
  return info;
}

bool IsDirectory(const PathInfo& info) { return info.exists && info.directory && !info.package; }

std::string ParentDirectoryPath(const std::string& path) {
  if (path.empty() || path == "/") return {};
  @autoreleasepool {
    NSString* ns = [NSString stringWithUTF8String:path.c_str()];
    if (!ns.length) return {};
    NSString* parent = [ns stringByDeletingLastPathComponent];
    if (!parent.length) return {};
    const char* utf8 = parent.UTF8String;
    return utf8 ? std::string(utf8) : std::string{};
  }
}

// Searches up to 3 levels inside a hit AXRow / AXCell / AXGroup for a child
// (such as ListView's Name-column AXTextField or IconView's AXImage) carrying AXURL.
bool FindDescendantURLPath(AXUIElementRef element, int depth, std::string* out_path) {
  if (!element || !out_path || depth > 3) return false;
  if (depth > 0 && AccessibilityURLPath(element, kAXURLAttribute, out_path)) {
    return true;
  }
  CFAuto children(CopyAccessibilityAttribute(element, kAXChildrenAttribute));
  if (!children || CFGetTypeID(children.get()) != CFArrayGetTypeID()) return false;
  CFArrayRef arr = static_cast<CFArrayRef>(children.get());
  const CFIndex count = std::min<CFIndex>(CFArrayGetCount(arr), 16);
  for (CFIndex i = 0; i < count; ++i) {
    CFTypeRef raw = CFArrayGetValueAtIndex(arr, i);
    if (!raw || CFGetTypeID(raw) != AXUIElementGetTypeID()) continue;
    AXUIElementRef child = static_cast<AXUIElementRef>(const_cast<void*>(raw));
    AXUIElementSetMessagingTimeout(child, kAccessibilityTimeout);
    if (FindDescendantURLPath(child, depth + 1, out_path)) return true;
  }
  return false;
}

// Resolves a macOS 15/26 Finder AXWindow's active folder directly from AX when
// AXDocument/AXURL/AXProxy are nil on the window itself:
//  1) Path bar (`AXList` whose last child carries the current directory's `AXURL`),
//  2) Main content view (`ListView` / `IconView` / `AXBrowser` after `AXSplitter`)
//     by taking the parent directory of the first visible item's `AXURL`.
std::string ResolveFinderWindowDirectoryFromAX(AXUIElementRef window_el, int depth = 0,
                                               bool in_content_pane = false) {
  if (!window_el || depth > 8) return {};
  const std::string role = AccessibilityString(window_el, kAXRoleAttribute);
  const std::string ident = AccessibilityString(window_el, kAXIdentifierAttribute);
  const std::string desc = AccessibilityString(window_el, kAXDescriptionAttribute);
  // Never inspect Finder's left Favorites/Sidebar outline (`_NS:8` / `边栏` / `Sidebar`).
  if (ident == "_NS:8" || ident.find("Sidebar") != std::string::npos ||
      desc == "边栏" || desc == "Sidebar") {
    return {};
  }
  if (role == "AXList" && (desc == "路径" || desc == "Path" || ident.find("Path") != std::string::npos)) {
    CFAuto children(CopyAccessibilityAttribute(window_el, kAXChildrenAttribute));
    if (children && CFGetTypeID(children.get()) == CFArrayGetTypeID()) {
      CFArrayRef arr = static_cast<CFArrayRef>(children.get());
      for (CFIndex i = CFArrayGetCount(arr) - 1; i >= 0; --i) {
        CFTypeRef raw = CFArrayGetValueAtIndex(arr, i);
        if (!raw || CFGetTypeID(raw) != AXUIElementGetTypeID()) continue;
        AXUIElementRef child = static_cast<AXUIElementRef>(const_cast<void*>(raw));
        std::string p;
        if (AccessibilityURLPath(child, kAXURLAttribute, &p) && IsDirectory(InspectPath(p))) {
          return p;
        }
      }
    }
  }
  if (in_content_pane && role != "AXWindow") {
    std::string item_url;
    if (AccessibilityURLPath(window_el, kAXURLAttribute, &item_url)) {
      const std::string parent = ParentDirectoryPath(item_url);
      if (!parent.empty() && IsDirectory(InspectPath(parent))) return parent;
    }
  }
  const bool next_in_content =
      in_content_pane || ident == "ListView" || ident == "IconView" ||
      role == "AXBrowser" || desc == "列表视图" || desc == "图标视图";

  for (CFStringRef attr : {kAXChildrenAttribute, kAXVisibleChildrenAttribute, kAXRowsAttribute}) {
    CFAuto children(CopyAccessibilityAttribute(window_el, attr));
    if (!children || CFGetTypeID(children.get()) != CFArrayGetTypeID()) continue;
    CFArrayRef arr = static_cast<CFArrayRef>(children.get());
    const CFIndex count = std::min<CFIndex>(CFArrayGetCount(arr), 16);
    bool passed_splitter = false;
    // In a two-pane AXSplitGroup (Sidebar | Splitter | Content), prefer children
    // after AXSplitter first so Path Bar & Content win immediately.
    if (role == "AXSplitGroup") {
      for (CFIndex i = 0; i < count; ++i) {
        CFTypeRef raw = CFArrayGetValueAtIndex(arr, i);
        if (!raw || CFGetTypeID(raw) != AXUIElementGetTypeID()) continue;
        AXUIElementRef child = static_cast<AXUIElementRef>(const_cast<void*>(raw));
        if (AccessibilityString(child, kAXRoleAttribute) == "AXSplitter") {
          passed_splitter = true;
          continue;
        }
        if (!passed_splitter) continue;
        AXUIElementSetMessagingTimeout(child, kAccessibilityTimeout);
        std::string found = ResolveFinderWindowDirectoryFromAX(child, depth + 1, true);
        if (!found.empty()) return found;
      }
    }
    for (CFIndex i = 0; i < count; ++i) {
      CFTypeRef raw = CFArrayGetValueAtIndex(arr, i);
      if (!raw || CFGetTypeID(raw) != AXUIElementGetTypeID()) continue;
      AXUIElementRef child = static_cast<AXUIElementRef>(const_cast<void*>(raw));
      if (AccessibilityString(child, kAXRoleAttribute) == "AXSplitter") continue;
      AXUIElementSetMessagingTimeout(child, kAccessibilityTimeout);
      std::string found = ResolveFinderWindowDirectoryFromAX(child, depth + 1, next_in_content);
      if (!found.empty()) return found;
    }
  }
  return {};
}

bool IsContentAccessibilityRole(const std::string& role) {
  return role == "AXScrollArea" || role == "AXOutline" || role == "AXList" ||
         role == "AXTable" || role == "AXBrowser" || role == "AXGroup" ||
         role == "AXRow" || role == "AXCell" || role == "AXImage" ||
         role == "AXStaticText" || role == "AXTextField" || role == "AXSplitGroup";
}

bool IsBlockedAccessibilityRole(const std::string& role, const std::string& subrole) {
  // Toolbars, titlebars, menus and dialog chrome never identify a drop folder.
  if (role == "AXMenuBar" || role == "AXMenu" || role == "AXMenuItem" ||
      role == "AXMenuButton" || role == "AXToolbar" || role == "AXTitleBar" ||
      role == "AXButton" || role == "AXPopUpButton" || role == "AXSheet" ||
      role == "AXDialog" || role == "AXSystemDialog") {
    return true;
  }
  if (subrole == "AXDialog" || subrole == "AXSheet" || subrole == "AXSystemDialog") return true;
  return false;
}

std::string JoinChildPath(const std::string& directory, const std::string& child) {
  if (directory.empty() || child.empty() || child == "." || child == ".." ||
      child.find('/') != std::string::npos || child.find('\0') != std::string::npos) {
    return {};
  }
  if (directory.back() == '/') return directory + child;
  return directory + "/" + child;
}

struct ShellHit {
  bool valid = false;
  bool blocked = false;
  bool desktop = false;
  bool item_path_present = false;
  bool item_selected = false;
  bool content_reached = false;
  PathInfo item;
  std::string item_path;
  std::string window_document;
  PathInfo window_document_info;
  std::string filename;
  std::vector<std::string> selected_paths;
};

ShellHit ResolveShellHit(ShellPoint point, bool resolve_directory, bool allow_prompt = false) {
  ShellHit hit;
  if (!std::isfinite(point.x) || !std::isfinite(point.y)) return hit;

  HitElement element = AccessibilityElementAtPoint(point);
  if (!element.element || !IsFinderProcess(element.pid)) return hit;

  // AX hit testing can return a visible element from a covered Finder window
  // when another application exposes no accessibility element at that point.
  // Require the frontmost Core Graphics window under the pointer to be the
  // same process before trusting any path from Finder (except Desktop icons,
  // where macOS 14+ WallpaperAgent/Dock layers sit at negative z-order).
  const TopWindow top = TopmostWindowAt(point);
  const bool desktop_layer = top.found && top.layer < 0;
  if (!top.found || (!desktop_layer && top.pid != element.pid)) return hit;

  hit.valid = true;
  hit.desktop = desktop_layer;

  AXUIElementRef current = element.element.get();
  CFAuto parent;
  for (int depth = 0; depth < kMaxAccessibilityDepth && current; ++depth) {
    const std::string role = AccessibilityString(current, kAXRoleAttribute);
    const std::string subrole = AccessibilityString(current, kAXSubroleAttribute);
    if (IsBlockedAccessibilityRole(role, subrole)) hit.blocked = true;
    if (!hit.content_reached && IsContentAccessibilityRole(role)) hit.content_reached = true;

    if (subrole == "AXDesktop") hit.desktop = true;
    if (role == "AXWindow") {
      AXUIElementSetMessagingTimeout(current, kAccessibilityTimeout);
      if (!subrole.empty() && subrole != "AXStandardWindow" && subrole != "AXDesktop") {
        hit.blocked = true;
      }
      if (hit.window_document.empty()) {
        std::string document;
        if (AccessibilityURLPath(current, kAXDocumentAttribute, &document)) {
          hit.window_document = std::move(document);
        }
        // Some Finder releases publish the folder on the window's AXURL
        // instead of AXDocument. Treat it as the window background, never as
        // an item under the pointer (the pointer may be in the titlebar).
        if (hit.window_document.empty()) {
          AccessibilityURLPath(current, kAXURLAttribute, &hit.window_document);
        }
        if (hit.window_document.empty()) {
          AccessibilityProxyPath(current, &hit.window_document);
        }
        if (hit.window_document.empty()) {
          hit.window_document = ResolveFinderWindowDirectoryFromAX(current);
        }
      }
    }

    if (!hit.item_path_present && role != "AXWindow" && role != "AXApplication") {
      std::string item;
      if (AccessibilityURLPath(current, kAXURLAttribute, &item)) {
        hit.item_path = item;
        hit.item_path_present = true;
        hit.item = InspectPath(item);
      } else if ((role == "AXRow" || role == "AXCell" || role == "AXGroup") &&
                 AccessibilityString(current, kAXDescriptionAttribute) != "边栏" &&
                 FindDescendantURLPath(current, 0, &item)) {
        hit.item_path = item;
        hit.item_path_present = true;
        hit.item = InspectPath(item);
      }
    }

    if (hit.filename.empty()) hit.filename = AccessibilityString(current, kAXFilenameAttribute);
    if (!hit.item_selected) hit.item_selected = AccessibilityBool(current, kAXSelectedAttribute);
    if (hit.selected_paths.empty()) {
      hit.selected_paths =
          AccessibilityChildPaths(current, kAXSelectedChildrenAttribute);
    }

    CFAuto next(CopyAccessibilityAttribute(current, kAXParentAttribute));
    if (!next || CFGetTypeID(next.get()) != AXUIElementGetTypeID()) break;
    current = static_cast<AXUIElementRef>(const_cast<void*>(next.get()));
    parent = std::move(next);
  }

  // Finder's desktop has no standard window in its accessibility tree on every
  // OS release. Its Core Graphics window has a negative layer; that is enough
  // to treat the pointer as being on the Desktop folder, but only after the
  // Finder/topmost checks above.
  if (hit.desktop && hit.window_document.empty()) {
    hit.window_document = crossdesk::shell_drag::UserFolderPath(
        crossdesk::shell_drag::UserFolder::Desktop);
  }
  if (hit.window_document.empty() && hit.item_path_present && !hit.desktop) {
    const std::string parent_dir = ParentDirectoryPath(hit.item_path);
    if (!parent_dir.empty() && IsDirectory(InspectPath(parent_dir))) {
      hit.window_document = parent_dir;
    }
  }
  if (resolve_directory && hit.window_document.empty() && !hit.blocked && !hit.desktop) {
    hit.window_document = FinderWindowDirectory(top.id, top.bounds, allow_prompt);
  }
  if (!hit.window_document.empty()) {
    hit.window_document_info = InspectPath(hit.window_document);
  }
  if (hit.desktop) {
    // Desktop icons may be exposed as buttons on some releases; they are still
    // genuine Finder objects because the frontmost window belongs to Finder.
    hit.blocked = false;
  }
  return hit;
}

std::vector<std::string> FilesAtPoint(ShellPoint point) {
  ShellHit hit = ResolveShellHit(point, false);
  if (!hit.valid || hit.blocked) return {};

  auto append_existing = [](std::vector<std::string>* paths, const std::string& path) {
    PathInfo info = InspectPath(path);
    if (!info.exists) return;
    if (std::find(paths->begin(), paths->end(), path) == paths->end()) {
      paths->push_back(path);
    }
  };

  bool use_selection = hit.item_selected;
  if (!use_selection && !hit.item_path.empty()) {
    use_selection =
        std::find(hit.selected_paths.begin(), hit.selected_paths.end(), hit.item_path) !=
        hit.selected_paths.end();
  }
  if (use_selection && !hit.selected_paths.empty()) {
    std::vector<std::string> selected;
    for (const auto& path : hit.selected_paths) append_existing(&selected, path);
    if (!selected.empty()) return selected;
  }

  if (hit.item_path_present) {
    std::vector<std::string> result;
    append_existing(&result, hit.item_path);
    return result;
  }

  if (!hit.filename.empty() && (hit.desktop || hit.content_reached)) {
    const std::string joined = JoinChildPath(hit.window_document, hit.filename);
    std::vector<std::string> result;
    if (!joined.empty()) append_existing(&result, joined);
    if (!result.empty()) return result;
  }

  // AX hit-testing can land on the Finder window/background or Desktop right
  // after a drag begins before item-level AXURL resolves. Finder's current
  // selection covers both Finder windows and Desktop icons.
  {
    std::vector<std::string> selected;
    for (const auto& path : hit.selected_paths) append_existing(&selected, path);
    if (selected.empty()) {
      for (const auto& path : FinderSelectionPaths(false)) append_existing(&selected, path);
    }
    if (!selected.empty()) return selected;
  }

  return {};
}

std::string DirectoryAtPoint(ShellPoint point, bool allow_prompt) {
  ShellHit hit = ResolveShellHit(point, true, allow_prompt);
  if (!hit.valid || hit.blocked) return {};

  if (hit.item_path_present && IsDirectory(hit.item)) return hit.item_path;
  if (!hit.filename.empty() && (hit.desktop || hit.content_reached)) {
    const std::string joined = JoinChildPath(hit.window_document, hit.filename);
    if (!joined.empty() && IsDirectory(InspectPath(joined))) return joined;
  }
  // Dropping on a file or on Finder window chrome still targets the window's
  // current folder rather than letting the controller fall back to Desktop.
  return IsDirectory(hit.window_document_info) ? hit.window_document : std::string();
}

ShellPoint DesktopPointFromScreenPoint(NSPoint screen_point) {
  const CGRect primary_frame = CGDisplayBounds(CGMainDisplayID());
  return crossdesk::shell_drag::DesktopPointFromAppKit(
      screen_point.x, screen_point.y, primary_frame.size.height);
}

bool IsRemoteInjectedEvent(NSEvent* event) {
  CGEventRef cg = event.CGEvent;
  return cg && CGEventGetIntegerValueField(cg, kCGEventSourceUserData) == crossdesk::kCrossDeskInjectedEvent;
}

NSPoint ScreenPositionForEvent(NSEvent* event) {
  return event.window ? [event.window convertPointToScreen:event.locationInWindow] : event.locationInWindow;
}

bool LogicalPointForWindowLocation(NSView* view, NSPoint window_point, float* x, float* y) {
  if (!view || !view.window || !view.window.contentView) return false;
  const NSRect bounds = view.bounds;
  if (NSIsEmptyRect(bounds)) return false;
  const NSPoint point = [view convertPoint:window_point fromView:nil];
  if (!NSPointInRect(point, bounds)) return false;
  const CGFloat local_x = point.x - NSMinX(bounds);
  const CGFloat local_y =
      view.isFlipped ? point.y - NSMinY(bounds) : NSMaxY(bounds) - point.y;
  if (!std::isfinite(local_x) || !std::isfinite(local_y)) return false;
  *x = static_cast<float>(local_x);
  *y = static_cast<float>(local_y);
  return true;
}

void AppendAbsolutePath(NSString* path, std::vector<std::string>* paths) {
  if (![path isKindOfClass:NSString.class] || !path.isAbsolutePath) return;
  NSData* data = [path dataUsingEncoding:NSUTF8StringEncoding allowLossyConversion:NO];
  if (!data || data.length == 0) return;
  std::string value(static_cast<const char*>(data.bytes), static_cast<size_t>(data.length));
  if (value.find('\0') != std::string::npos) return;
  if (std::find(paths->begin(), paths->end(), value) == paths->end()) {
    paths->push_back(std::move(value));
  }
}

bool CurrentDragHasSecondaryButton() {
  return (NSEvent.pressedMouseButtons & 2u) != 0 ||
         (NSEvent.modifierFlags & NSEventModifierFlagControl) != 0;
}

// Inbound drags are confined to native file URLs. A plain string (or any other
// text type) is never interpreted as a path, even if its contents look like one.
std::vector<std::string> FilePathsFromPasteboard(NSPasteboard* pasteboard) {
  std::vector<std::string> paths;
  if (!pasteboard) return paths;
  NSArray<NSString*>* types = pasteboard.types;
  const bool has_file_url = [types containsObject:NSPasteboardTypeFileURL];
  const bool has_legacy_filenames = [types containsObject:@"NSFilenamesPboardType"];
  if (!has_file_url && !has_legacy_filenames) return paths;

  if (has_file_url) {
    NSArray<NSURL*>* urls =
        [pasteboard readObjectsForClasses:@[ NSURL.class ]
                                  options:@{NSPasteboardURLReadingFileURLsOnlyKey : @YES}];
    for (NSURL* url in urls) {
      if (![url isKindOfClass:NSURL.class] || !url.isFileURL) continue;
      AppendAbsolutePath(url.path, &paths);
    }
  }
  if (paths.empty() && has_legacy_filenames) {
    id property_list = [pasteboard propertyListForType:@"NSFilenamesPboardType"];
    if ([property_list isKindOfClass:NSArray.class]) {
      NSArray* filenames = property_list;
      for (id item in filenames) {
        if ([item isKindOfClass:NSString.class]) AppendAbsolutePath(item, &paths);
      }
    }
  }
  return paths;
}

void InvokeLeftStream(const std::function<void()>& callback) {
  if (!callback) return;
  try {
    callback();
  } catch (...) {
    LOG_WARN("Shell drag left-stream callback failed");
  }
}

bool CanChooseMove(const DropCallbacks& callbacks) {
  if (!callbacks.can_choose_move) return true;
  try {
    return callbacks.can_choose_move();
  } catch (...) {
    return false;
  }
}

void InvokeFinished(const std::function<void(std::string, Operation)>& callback,
                    const std::string& directory, Operation operation) {
  if (!callback) return;
  try {
    callback(directory, operation);
  } catch (...) {
    LOG_WARN("Shell drag completion callback failed");
  }
}

}  // namespace

// Associated-object key. Declared before the interfaces because invalidation
// runs from an Objective-C method implementation.
static char kDropDelegateKey;
static char kViewDropTargetKey;

@class CrossDeskShellDropTarget;
@class CrossDeskShellDropDelegate;

@interface CrossDeskShellMenuTarget : NSObject
@property(nonatomic) NSInteger operation;
- (void)chooseOperation:(NSMenuItem*)item;
@end

@implementation CrossDeskShellMenuTarget
- (void)chooseOperation:(NSMenuItem*)item {
  self.operation = item.tag;
}
@end

static Operation ShowOperationMenu(bool chinese, ShellPoint point) {
  NSScreen* primary = NSScreen.screens.firstObject;
  if (!primary) return Operation::Cancel;
  const NSPoint location =
      NSMakePoint(point.x, NSMaxY(primary.frame) - point.y);
  CrossDeskShellMenuTarget* target = [[CrossDeskShellMenuTarget alloc] init];
  target.operation = static_cast<NSInteger>(Operation::Cancel);

  NSMenu* menu = [[NSMenu alloc] initWithTitle:@""];
  menu.autoenablesItems = NO;
  NSMenuItem* copy = [[NSMenuItem alloc]
      initWithTitle:(chinese ? @"复制到此处" : @"Copy Here")
             action:@selector(chooseOperation:)
      keyEquivalent:@""];
  copy.target = target;
  copy.tag = static_cast<NSInteger>(Operation::Copy);
  copy.enabled = YES;
  [menu addItem:copy];

  NSMenuItem* move = [[NSMenuItem alloc]
      initWithTitle:(chinese ? @"移动到此处" : @"Move Here")
             action:@selector(chooseOperation:)
      keyEquivalent:@""];
  move.target = target;
  move.tag = static_cast<NSInteger>(Operation::Move);
  move.enabled = YES;
  [menu addItem:move];

  [menu addItem:[NSMenuItem separatorItem]];
  NSMenuItem* cancel = [[NSMenuItem alloc]
      initWithTitle:(chinese ? @"取消" : @"Cancel")
             action:@selector(chooseOperation:)
      keyEquivalent:@""];
  cancel.target = target;
  cancel.tag = static_cast<NSInteger>(Operation::Cancel);
  cancel.enabled = YES;
  [menu addItem:cancel];

  // A background application cannot own menu tracking reliably. The drop has
  // already happened; activating only while the user chooses the operation is
  // the same focus change a context menu would make.
  if (!NSApp.isActive) [NSApp activateIgnoringOtherApps:YES];
  [menu popUpMenuPositioningItem:nil atLocation:location inView:nil];
  return static_cast<Operation>(target.operation);
}

@interface CrossDeskShellDropTarget : NSObject {
 @private
  __weak NSView* _view;
  __weak NSWindow* _window;
  Class _drag_view_class;
  BOOL _added_file_type;
  crossdesk::shell_drag::DropCallbacks _callbacks;
  BOOL _invalidated;
  BOOL _inbound_handling;
  BOOL _inbound_secondary;
  std::vector<std::string> _inbound_paths;

  BOOL _passive_right_active;
  BOOL _passive_lookup_done;
  ShellPoint _passive_origin;
  std::vector<std::string> _passive_paths;
  id _passive_local_monitor;
  id _passive_global_monitor;
  id _lifecycle_close_observer;

  std::mutex _export_mutex;
  std::function<void()> _left_stream;
  std::function<void(std::string, Operation)> _finished;
  uint64_t _export_generation;
  BOOL _export_active;
  BOOL _export_left_called;
  BOOL _export_secondary;
  NSUInteger _export_button_mask;
  id _local_monitor;
  id _global_monitor;
  id _close_observer;
}
@property(nonatomic, weak) CrossDeskShellDropDelegate* delegate;
- (instancetype)initWithView:(NSView*)view callbacks:(DropCallbacks)callbacks;
- (BOOL)installViewReceiver;
- (void)invalidate;
- (BOOL)isHandlingDrag;
- (void)installPassiveMonitors;
- (void)stopPassiveMonitors;
- (void)handlePassiveEvent:(NSEvent*)event;
- (void)armExport:(BOOL)secondary
             left:(std::function<void()>)left
         finished:(std::function<void(std::string, Operation)>)finished;
- (void)cancelExport;
- (NSDragOperation)draggingEntered:(id<NSDraggingInfo>)sender;
- (NSDragOperation)draggingUpdated:(id<NSDraggingInfo>)sender;
- (BOOL)prepareForDragOperation:(id<NSDraggingInfo>)sender;
- (BOOL)performDragOperation:(id<NSDraggingInfo>)sender;
- (void)draggingExited:(id<NSDraggingInfo>)sender;
- (void)concludeDragOperation:(id<NSDraggingInfo>)sender;
- (void)draggingEnded:(id<NSDraggingInfo>)sender;
@end

@interface CrossDeskShellDropTarget ()
- (void)installExportWithSecondary:(BOOL)secondary
                              left:(std::function<void()>)left
                          finished:(std::function<void(std::string, Operation)>)finished;
- (void)handleExportEvent:(NSEvent*)event generation:(uint64_t)generation;
- (void)stopExportMonitorsAll;
- (void)stopExportMonitorsForGeneration:(uint64_t)generation;
- (void)finishExportWithGeneration:(uint64_t)generation
                         directory:(std::string)directory
                         operation:(Operation)operation;
@end

@interface CrossDeskShellDropDelegate : NSObject <NSWindowDelegate, NSDraggingDestination> {
 @private
  NSDragOperation _backend_operation;
}
@property(nonatomic, weak) id<NSWindowDelegate> backendDelegate;
@property(nonatomic, weak) CrossDeskShellDropTarget* target;
@end

// Install only the dragging selectors on this view instance. A hit-test overlay
// can steal mouse, focus and accessibility events from Flutter. Forward other
// pasteboard types to the original view implementation, including on teardown.
template <class Result>
static void AddViewDragMethod(Class subclass, SEL selector) {
  using MethodFn = Result (*)(id, SEL, id<NSDraggingInfo>);
  Method method = class_getInstanceMethod(CrossDeskShellDropTarget.class, selector);
  const auto invoke = reinterpret_cast<MethodFn>(method_getImplementation(method));
  Method original = class_getInstanceMethod(class_getSuperclass(subclass), selector);
  IMP receiver = imp_implementationWithBlock(^(NSView* view, id<NSDraggingInfo> sender) {
    CrossDeskShellDropTarget* target = objc_getAssociatedObject(view, &kViewDropTargetKey);
    if (target && target.isHandlingDrag && selector != @selector(draggingEntered:))
      return invoke(target, selector, sender);
    if constexpr (std::is_same_v<Result, NSDragOperation>) {
      if (target && selector == @selector(draggingEntered:)) {
        const auto operation = [target draggingEntered:sender];
        if (target.isHandlingDrag) return operation;
      }
    }
    if (original)
      return reinterpret_cast<MethodFn>(method_getImplementation(original))(view, selector, sender);
    return Result();
  });
  class_addMethod(subclass, selector, receiver, method_getTypeEncoding(method));
}

static Class DragViewClass(Class base) {
  // Installation and teardown run on AppKit's main thread. Reuse one subclass
  // per backend class across windows and viewport rebindings.
  const std::string name = std::string("FarlinkDrag_") + class_getName(base);
  if (Class existing = objc_lookUpClass(name.c_str())) return existing;
  Class subclass = objc_allocateClassPair(base, name.c_str(), 0);
  if (!subclass) return Nil;
  AddViewDragMethod<NSDragOperation>(subclass, @selector(draggingEntered:));
  AddViewDragMethod<NSDragOperation>(subclass, @selector(draggingUpdated:));
  AddViewDragMethod<BOOL>(subclass, @selector(prepareForDragOperation:));
  AddViewDragMethod<BOOL>(subclass, @selector(performDragOperation:));
  AddViewDragMethod<void>(subclass, @selector(draggingExited:));
  AddViewDragMethod<void>(subclass, @selector(concludeDragOperation:));
  AddViewDragMethod<void>(subclass, @selector(draggingEnded:));
  objc_registerClassPair(subclass);
  return subclass;
}

@implementation CrossDeskShellDropTarget

- (instancetype)initWithView:(NSView*)view callbacks:(DropCallbacks)callbacks {
  self = [super init];
  if (self) {
    _view = view;
    _window = view.window;
    _callbacks = std::move(callbacks);
    _invalidated = NO;
    _inbound_handling = NO;
    _inbound_secondary = NO;
    _export_generation = 0;
    _export_active = NO;
    _export_left_called = NO;
    _export_secondary = NO;
    _export_button_mask = 1;
    _passive_right_active = NO;
    _passive_lookup_done = NO;
    _passive_origin.x = 0;
    _passive_origin.y = 0;
    __weak CrossDeskShellDropTarget* weak_lifecycle_self = self;
    _lifecycle_close_observer = [NSNotificationCenter.defaultCenter
        addObserverForName:NSWindowWillCloseNotification
                    object:_window
                     queue:NSOperationQueue.mainQueue
                usingBlock:^(NSNotification* notification) {
                  (void)notification;
                  CrossDeskShellDropTarget* target = weak_lifecycle_self;
                  if (target) [target invalidate];
                }];
    if (_callbacks.passive_secondary_drags) [self installPassiveMonitors];
  }
  return self;
}

- (BOOL)installViewReceiver {
  NSView* view = _view;
  _drag_view_class = DragViewClass(object_getClass(view));
  if (!_drag_view_class) return NO;
  objc_setAssociatedObject(view, &kViewDropTargetKey, self, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
  object_setClass(view, _drag_view_class);
  _added_file_type = ![view.registeredDraggedTypes containsObject:NSPasteboardTypeFileURL];
  if (_added_file_type) [view registerForDraggedTypes:@[ NSPasteboardTypeFileURL ]];
  return YES;
}

- (BOOL)isHandlingDrag {
  return _inbound_handling;
}

- (NSDragOperation)draggingEntered:(id<NSDraggingInfo>)sender {
  __strong CrossDeskShellDropTarget* keep_alive = self;
  (void)keep_alive;
  // Ownership follows the pasteboard for the whole gesture. Entry through
  // window chrome or a letterbox must still get updates inside the video.
  _inbound_handling = NO;
  _inbound_paths.clear();
  _inbound_secondary = NO;
  if (_invalidated || !_callbacks.accepts || !_view.window) return NSDragOperationNone;
  _inbound_paths = FilePathsFromPasteboard(sender.draggingPasteboard);
  if (_inbound_paths.empty()) return NSDragOperationNone;

  // Finder uses the right button for a genuine secondary drag. Cache the
  // gesture at entry: performDragOperation may run after the button is up.
  // A drag that starts with the left button may acquire the secondary button
  // while already inside; draggingUpdated also refreshes this flag.
  _inbound_secondary = CurrentDragHasSecondaryButton();
  _inbound_handling = YES;
  // A real Finder drag wins over the best-effort right-button gesture tracker.
  _passive_right_active = NO;
  _passive_lookup_done = NO;
  _passive_paths.clear();
  return [self draggingUpdated:sender];
}

- (NSDragOperation)draggingUpdated:(id<NSDraggingInfo>)sender {
  if (_invalidated || !_inbound_handling) return NSDragOperationNone;
  NSView* view = _view;
  if (!view || !view.window) {
    _inbound_handling = NO;
    _inbound_paths.clear();
    return NSDragOperationNone;
  }
  float x = 0;
  float y = 0;
  if (!LogicalPointForWindowLocation(view, sender.draggingLocation, &x, &y)) {
    return NSDragOperationNone;
  }
  if (_inbound_paths.empty() || !_callbacks.accepts) return NSDragOperationNone;
  // File URLs are cached at drag entry. Re-reading and resolving the pasteboard
  // on every hover is both expensive and unnecessary for one drag gesture.
  if (CurrentDragHasSecondaryButton()) _inbound_secondary = YES;
  bool accepted = false;
  try {
    accepted = _callbacks.accepts(x, y);
  } catch (...) {
    accepted = false;
  }
  return accepted ? NSDragOperationCopy : NSDragOperationNone;
}

- (BOOL)prepareForDragOperation:(id<NSDraggingInfo>)sender {
  return [self draggingUpdated:sender] == NSDragOperationCopy;
}

- (BOOL)performDragOperation:(id<NSDraggingInfo>)sender {
  __strong CrossDeskShellDropTarget* keep_alive = self;
  (void)keep_alive;
  if (_invalidated || !_inbound_handling) return NO;
  NSView* view = _view;
  if (!view || !view.window) return NO;
  float x = 0;
  float y = 0;
  if (!LogicalPointForWindowLocation(view, sender.draggingLocation, &x, &y)) return NO;
  if (_inbound_paths.empty() || !_callbacks.accepts || !_callbacks.dropped) return NO;
  auto dropped = _callbacks.dropped;

  bool accepted = false;
  try {
    accepted = _callbacks.accepts(x, y);
  } catch (...) {
    accepted = false;
  }
  if (!accepted) return NO;

  // A secondary button may be pressed after the drag has entered. Drop-time
  // state is the final authority.
  if (CurrentDragHasSecondaryButton()) _inbound_secondary = YES;
  std::vector<std::string> drop_paths = std::move(_inbound_paths);
  _inbound_paths.clear();
  if (drop_paths.empty()) return NO;

  Operation operation = Operation::Copy;
  if (_inbound_secondary) {
    // A legacy peer cannot complete a verified move. The callback is absent in
    // some unit tests, in which case the full menu remains available.
    if (CanChooseMove(_callbacks)) {
      const ShellPoint menu_point = DesktopPointFromScreenPoint(NSEvent.mouseLocation);
      operation = ShowOperationMenu(_callbacks.chinese, menu_point);
      if (operation == Operation::Cancel) return NO;
      if (_invalidated) return NO;
    }
  }

  try {
    // Shell drags always advertise copy. The viewer may implement a verified
    // move after the transfer acknowledgement, but Finder must not be told to
    // remove the source item before that acknowledgement.
    return dropped(std::move(drop_paths), x, y, operation) ? YES : NO;
  } catch (...) {
    LOG_WARN("Shell drop callback failed");
    return NO;
  }
}

- (void)draggingExited:(id<NSDraggingInfo>)sender {
  (void)sender;
  _inbound_handling = NO;
  _inbound_secondary = NO;
  _inbound_paths.clear();
}

- (void)concludeDragOperation:(id<NSDraggingInfo>)sender {
  (void)sender;
  _inbound_handling = NO;
  _inbound_secondary = NO;
  _inbound_paths.clear();
}

- (void)draggingEnded:(id<NSDraggingInfo>)sender {
  (void)sender;
  _inbound_handling = NO;
  _inbound_secondary = NO;
  _inbound_paths.clear();
}

- (void)invalidate {
  if (!NSThread.isMainThread) {
    __weak CrossDeskShellDropTarget* weak_self = self;
    dispatch_async(dispatch_get_main_queue(), ^{
      [weak_self invalidate];
    });
    return;
  }
  if (_invalidated) return;
  _invalidated = YES;
  _inbound_handling = NO;
  _inbound_paths.clear();
  _passive_right_active = NO;
  _passive_lookup_done = NO;
  _passive_paths.clear();
  [self stopPassiveMonitors];
  if (_lifecycle_close_observer) {
    [NSNotificationCenter.defaultCenter removeObserver:_lifecycle_close_observer];
    _lifecycle_close_observer = nil;
  }
  [self cancelExport];
  _callbacks = {};

  NSView* view = _view;
  if (view && objc_getAssociatedObject(view, &kViewDropTargetKey) == self) {
    if (_added_file_type) {
      NSMutableArray* types = [view.registeredDraggedTypes mutableCopy];
      [types removeObject:NSPasteboardTypeFileURL];
      [view unregisterDraggedTypes];
      if (types.count) [view registerForDraggedTypes:types];
    }
    if (object_getClass(view) == _drag_view_class)
      object_setClass(view, class_getSuperclass(_drag_view_class));
    objc_setAssociatedObject(view, &kViewDropTargetKey, nil, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
  }
  CrossDeskShellDropDelegate* delegate = self.delegate;
  NSWindow* window = _window;
  if (window) {
    if (window.delegate == delegate) {
      // The delegate property is weak; the associated object below is what
      // keeps the proxy alive. Restore winit's delegate before dropping it.
      window.delegate = delegate.backendDelegate;
      objc_setAssociatedObject(window, &kDropDelegateKey, nil,
                               OBJC_ASSOCIATION_RETAIN_NONATOMIC);
    }
    // If another proxy has wrapped ours, the associated object must stay so
    // that the outer forwarding chain still reaches winit's delegate. The
    // proxy's target is cleared below and then only forwards.
  }
  delegate.target = nil;
  self.delegate = nil;
}

- (void)installPassiveMonitors {
  if (!NSThread.isMainThread || _invalidated) return;
  const NSEventMask mask =
      NSEventMaskRightMouseDown | NSEventMaskRightMouseDragged | NSEventMaskRightMouseUp;
  __weak CrossDeskShellDropTarget* weak_self = self;
  _passive_local_monitor = [NSEvent addLocalMonitorForEventsMatchingMask:mask
                                                                handler:^NSEvent*(NSEvent* event) {
    CrossDeskShellDropTarget* strong_self = weak_self;
    if (strong_self) [strong_self handlePassiveEvent:event];
    return event;
  }];
  // Finder usually owns the mouse sequence that started outside this process.
  // Observe it without consuming anything, and never suppress an ordinary
  // Finder click.
  _passive_global_monitor = [NSEvent addGlobalMonitorForEventsMatchingMask:mask
                                                                  handler:^(NSEvent* event) {
    CrossDeskShellDropTarget* strong_self = weak_self;
    if (strong_self) [strong_self handlePassiveEvent:event];
  }];
}

- (void)stopPassiveMonitors {
  if (!NSThread.isMainThread) {
    __weak CrossDeskShellDropTarget* weak_self = self;
    dispatch_async(dispatch_get_main_queue(), ^{
      [weak_self stopPassiveMonitors];
    });
    return;
  }
  if (_passive_local_monitor) {
    [NSEvent removeMonitor:_passive_local_monitor];
    _passive_local_monitor = nil;
  }
  if (_passive_global_monitor) {
    [NSEvent removeMonitor:_passive_global_monitor];
    _passive_global_monitor = nil;
  }
}

- (void)handlePassiveEvent:(NSEvent*)event {
  if (!NSThread.isMainThread || _invalidated || IsRemoteInjectedEvent(event)) return;
  const NSEventType type = event.type;

  if (type == NSEventTypeRightMouseDown) {
    _passive_right_active = NO;
    _passive_lookup_done = NO;
    _passive_paths.clear();
    if (_inbound_handling) return;
    {
      std::lock_guard<std::mutex> lock(_export_mutex);
      if (_export_active) return;
    }
    NSWindow* window = _window;
    const NSPoint mouse = ScreenPositionForEvent(event);
    if (!window || NSPointInRect(mouse, window.frame)) return;
    const ShellPoint origin = DesktopPointFromScreenPoint(mouse);
    if (!std::isfinite(origin.x) || !std::isfinite(origin.y)) return;
    // Only a real Finder origin can produce local source files through
    // FilesAt. All other right-clicks are left completely untouched.
    const TopWindow top = TopmostWindowAt(origin);
    if (!top.found || !IsFinderProcess(top.pid)) return;
    _passive_right_active = YES;
    _passive_origin = origin;
    return;
  }

  if (!_passive_right_active) return;
  if (type == NSEventTypeRightMouseDragged) {
    if (_inbound_handling) {
      _passive_right_active = NO;
      _passive_paths.clear();
      return;
    }
    if (!_passive_lookup_done) {
      _passive_lookup_done = YES;
      std::vector<std::string> paths = FilesAtPoint(_passive_origin);
      if (!paths.empty()) _passive_paths = std::move(paths);
    }
    return;
  }
  if (type != NSEventTypeRightMouseUp) return;

  _passive_right_active = NO;
  _passive_lookup_done = NO;
  std::vector<std::string> paths = std::move(_passive_paths);
  _passive_paths.clear();
  if (_inbound_handling) return;

  // The Finder context menu can cover the origin during the drag. Retry once
  // at release, after the gesture has dismissed it.
  if (paths.empty()) paths = FilesAtPoint(_passive_origin);
  if (paths.empty()) return;

  NSView* view = _view;
  NSWindow* window = _window;
  if (!view || !window) return;
  const NSPoint mouse = ScreenPositionForEvent(event);
  if (!NSPointInRect(mouse, window.frame)) return;
  const NSPoint window_point = [window convertPointFromScreen:mouse];
  float x = 0;
  float y = 0;
  if (!LogicalPointForWindowLocation(view, window_point, &x, &y)) return;
  if (!_callbacks.accepts || !_callbacks.dropped) return;
  bool accepted = false;
  try {
    accepted = _callbacks.accepts(x, y);
  } catch (...) {
    accepted = false;
  }
  if (!accepted) return;

  Operation operation = Operation::Copy;
  if (CanChooseMove(_callbacks)) {
    const ShellPoint drop_point = DesktopPointFromScreenPoint(mouse);
    operation = ShowOperationMenu(_callbacks.chinese, drop_point);
    if (operation == Operation::Cancel || _invalidated) return;
  }
  auto dropped = _callbacks.dropped;
  try {
    if (!dropped(std::move(paths), x, y, operation))
      LOG_WARN("Shell secondary drag was rejected");
  } catch (...) {
    LOG_WARN("Shell secondary drag callback failed");
  }
}

- (void)armExport:(BOOL)secondary
             left:(std::function<void()>)left
         finished:(std::function<void(std::string, Operation)>)finished {
  if (!NSThread.isMainThread) {
    __weak CrossDeskShellDropTarget* weak_self = self;
    dispatch_async(dispatch_get_main_queue(), ^{
      [weak_self installExportWithSecondary:secondary left:left finished:finished];
    });
    return;
  }
  [self installExportWithSecondary:secondary
                              left:std::move(left)
                          finished:std::move(finished)];
}

- (void)installExportWithSecondary:(BOOL)secondary
                              left:(std::function<void()>)left
                          finished:(std::function<void(std::string, Operation)>)finished {
  if (_invalidated) return;
  [self stopExportMonitorsAll];

  uint64_t generation = 0;
  {
    std::lock_guard<std::mutex> lock(_export_mutex);
    generation = ++_export_generation;
    _left_stream = std::move(left);
    _finished = std::move(finished);
    _export_secondary = secondary;
    _export_active = YES;
    _export_left_called = NO;
    // NSEvent.pressedMouseButtons is a bit mask with bit 0 for the left button
    // and bit 1 for the right button. A Control-left secondary click therefore
    // remains a left-button gesture but still uses the secondary completion.
    const NSUInteger pressed = NSEvent.pressedMouseButtons;
    if (secondary) {
      _export_button_mask = (pressed & 2u) ? 2u : ((pressed & 1u) ? 1u : 2u);
    } else {
      _export_button_mask = (pressed & 1u) ? 1u : ((pressed & 2u) ? 2u : 1u);
    }
  }

  NSWindow* window = _window;
  if (!window) {
    [self finishExportWithGeneration:generation directory:std::string() operation:Operation::Cancel];
    return;
  }

  const NSEventMask mask = NSEventMaskLeftMouseDragged | NSEventMaskLeftMouseUp |
                           NSEventMaskRightMouseDragged | NSEventMaskRightMouseUp |
                           NSEventMaskKeyDown;
  __weak CrossDeskShellDropTarget* weak_self = self;
  _local_monitor = [NSEvent addLocalMonitorForEventsMatchingMask:mask
                                                         handler:^NSEvent*(NSEvent* event) {
    CrossDeskShellDropTarget* strong_self = weak_self;
    if (strong_self) [strong_self handleExportEvent:event generation:generation];
    return event;
  }];
  // A local monitor stops seeing events once another application owns the
  // pointer. A global mouse monitor closes that gap without consuming events or
  // requiring a new permission; it is installed only for the active gesture.
  _global_monitor = [NSEvent addGlobalMonitorForEventsMatchingMask:mask
                                                           handler:^(NSEvent* event) {
    CrossDeskShellDropTarget* strong_self = weak_self;
    if (strong_self) [strong_self handleExportEvent:event generation:generation];
  }];
  _close_observer = [NSNotificationCenter.defaultCenter
      addObserverForName:NSWindowWillCloseNotification
                  object:window
                   queue:NSOperationQueue.mainQueue
              usingBlock:^(NSNotification* notification) {
                (void)notification;
                CrossDeskShellDropTarget* strong_self = weak_self;
                if (strong_self) [strong_self cancelExport];
              }];
}

- (void)stopExportMonitorsAll {
  if (!NSThread.isMainThread) {
    __weak CrossDeskShellDropTarget* weak_self = self;
    dispatch_async(dispatch_get_main_queue(), ^{
      [weak_self stopExportMonitorsAll];
    });
    return;
  }
  if (_local_monitor) {
    [NSEvent removeMonitor:_local_monitor];
    _local_monitor = nil;
  }
  if (_global_monitor) {
    [NSEvent removeMonitor:_global_monitor];
    _global_monitor = nil;
  }
  if (_close_observer) {
    [NSNotificationCenter.defaultCenter removeObserver:_close_observer];
    _close_observer = nil;
  }
}

- (void)stopExportMonitorsForGeneration:(uint64_t)generation {
  if (!NSThread.isMainThread) {
    __weak CrossDeskShellDropTarget* weak_self = self;
    dispatch_async(dispatch_get_main_queue(), ^{
      [weak_self stopExportMonitorsForGeneration:generation];
    });
    return;
  }
  {
    std::lock_guard<std::mutex> lock(_export_mutex);
    if (generation != _export_generation) return;
  }
  [self stopExportMonitorsAll];
}

- (void)cancelExport {
  uint64_t generation = 0;
  {
    std::lock_guard<std::mutex> lock(_export_mutex);
    generation = ++_export_generation;
    _export_active = NO;
    _export_left_called = NO;
    _left_stream = nullptr;
    _finished = nullptr;
  }
  if (NSThread.isMainThread) {
    [self stopExportMonitorsAll];
  } else {
    [self stopExportMonitorsForGeneration:generation];
  }
}

- (void)finishExportWithGeneration:(uint64_t)generation
                         directory:(std::string)directory
                         operation:(Operation)operation {
  std::function<void(std::string, Operation)> finished;
  {
    std::lock_guard<std::mutex> lock(_export_mutex);
    if (generation != _export_generation) return;
    finished = std::move(_finished);
    _finished = nullptr;
    _left_stream = nullptr;
    _export_active = NO;
    _export_left_called = NO;
  }
  InvokeFinished(finished, directory, operation);
}

- (void)handleExportEvent:(NSEvent*)event generation:(uint64_t)generation {
  if (!NSThread.isMainThread || IsRemoteInjectedEvent(event)) return;
  const NSEventType type = event.type;
  const bool is_key = type == NSEventTypeKeyDown;
  const bool is_drag = type == NSEventTypeLeftMouseDragged || type == NSEventTypeRightMouseDragged;
  const bool is_up = type == NSEventTypeLeftMouseUp || type == NSEventTypeRightMouseUp;
  if (!is_key && !is_drag && !is_up) return;

  std::function<void()> left;
  BOOL secondary = NO;
  BOOL take_left = NO;
  BOOL deliver_cancel = NO;

  {
    std::lock_guard<std::mutex> lock(_export_mutex);
    if (generation != _export_generation || !_export_active) return;

    if (is_key) {
      // Escape cancels the gesture without consuming the key; normal keyboard
      // handling still sees it.
      if (event.keyCode != 53) return;
      _export_active = NO;
      _left_stream = nullptr;
      deliver_cancel = YES;
    } else {
      const NSUInteger button =
          (type == NSEventTypeLeftMouseDragged || type == NSEventTypeLeftMouseUp) ? 1u : 2u;
      if ((_export_button_mask & button) == 0) return;

      if (is_up) {
        _export_active = NO;
        secondary = _export_secondary;
        if (!_export_left_called) {
          _export_left_called = YES;
          left = std::move(_left_stream);
          take_left = YES;
        }
        _left_stream = nullptr;
      }
    }
  }

  if (deliver_cancel) {
    [self stopExportMonitorsForGeneration:generation];
    [self finishExportWithGeneration:generation directory:std::string() operation:Operation::Cancel];
    return;
  }
  if (is_key) return;

  NSWindow* window = _window;
  const NSPoint mouse = ScreenPositionForEvent(event);
  const bool outside = window != nil && !NSPointInRect(mouse, window.frame);

  if (is_drag) {
    if (!outside) return;
    {
      std::lock_guard<std::mutex> lock(_export_mutex);
      if (generation != _export_generation) return;
      if (!_export_left_called) {
        _export_left_called = YES;
        left = std::move(_left_stream);
        take_left = YES;
      }
    }
    if (take_left) InvokeLeftStream(left);
    return;
  }

  // Release monitors before the callback can arm another gesture.
  [self stopExportMonitorsForGeneration:generation];

  if (outside && take_left) InvokeLeftStream(left);

  if (!outside || window == nil) {
    [self finishExportWithGeneration:generation directory:std::string()
                            operation:window ? Operation::ReleasedInside : Operation::Cancel];
    return;
  }

  {
    // The left-stream callback is allowed to cancel or supersede this gesture.
    std::lock_guard<std::mutex> lock(_export_mutex);
    if (generation != _export_generation) return;
  }
  const ShellPoint desktop_point = DesktopPointFromScreenPoint(mouse);
  const auto directory = crossdesk::shell_drag::ResolveDropDirectory(
      DirectoryAtPoint(desktop_point, true), crossdesk::shell_drag::UserFolderPath).string();

  if (directory.empty()) {
    [self finishExportWithGeneration:generation directory:std::string() operation:Operation::Cancel];
    return;
  }

  Operation operation = Operation::Copy;
  if (secondary && CanChooseMove(_callbacks)) {
    operation = ShowOperationMenu(_callbacks.chinese, desktop_point);
    {
      std::lock_guard<std::mutex> lock(_export_mutex);
      if (generation != _export_generation) return;
    }
    if (operation == Operation::Cancel) {
      [self finishExportWithGeneration:generation directory:std::string() operation:Operation::Cancel];
      return;
    }
  }
  [self finishExportWithGeneration:generation directory:directory operation:operation];
}

@end

@implementation CrossDeskShellDropDelegate

- (BOOL)respondsToSelector:(SEL)selector {
  return [super respondsToSelector:selector] ||
         [self.backendDelegate respondsToSelector:selector];
}

- (id)forwardingTargetForSelector:(SEL)selector {
  if ([self.backendDelegate respondsToSelector:selector]) return self.backendDelegate;
  return [super forwardingTargetForSelector:selector];
}

- (NSDragOperation)draggingEntered:(id<NSDraggingInfo>)sender {
  __strong CrossDeskShellDropDelegate* keep_alive = self;
  (void)keep_alive;
  _backend_operation = NSDragOperationNone;
  CrossDeskShellDropTarget* target = self.target;
  if (target) {
    const NSDragOperation operation = [target draggingEntered:sender];
    if (target.isHandlingDrag) return operation;
  }
  id<NSWindowDelegate> backend = self.backendDelegate;
  if ([backend respondsToSelector:@selector(draggingEntered:)]) {
    _backend_operation = [(id<NSDraggingDestination>)backend draggingEntered:sender];
  }
  return _backend_operation;
}

- (NSDragOperation)draggingUpdated:(id<NSDraggingInfo>)sender {
  __strong CrossDeskShellDropDelegate* keep_alive = self;
  (void)keep_alive;
  CrossDeskShellDropTarget* target = self.target;
  if (target && target.isHandlingDrag) return [target draggingUpdated:sender];
  id<NSWindowDelegate> backend = self.backendDelegate;
  if ([backend respondsToSelector:@selector(draggingUpdated:)]) {
    _backend_operation = [(id<NSDraggingDestination>)backend draggingUpdated:sender];
  }
  // AppKit would preserve the entered operation if we did not implement this
  // optional method. Mirror that default for winit's delegate, which may only
  // implement draggingEntered:/performDragOperation:.
  return _backend_operation;
}

- (BOOL)prepareForDragOperation:(id<NSDraggingInfo>)sender {
  __strong CrossDeskShellDropDelegate* keep_alive = self;
  (void)keep_alive;
  CrossDeskShellDropTarget* target = self.target;
  if (target && target.isHandlingDrag) return [target prepareForDragOperation:sender];
  id<NSWindowDelegate> backend = self.backendDelegate;
  if ([backend respondsToSelector:@selector(prepareForDragOperation:)]) {
    return [(id<NSDraggingDestination>)backend prepareForDragOperation:sender];
  }
  return NO;
}

- (BOOL)performDragOperation:(id<NSDraggingInfo>)sender {
  __strong CrossDeskShellDropDelegate* keep_alive = self;
  (void)keep_alive;
  CrossDeskShellDropTarget* target = self.target;
  if (target && target.isHandlingDrag) return [target performDragOperation:sender];
  id<NSWindowDelegate> backend = self.backendDelegate;
  if ([backend respondsToSelector:@selector(performDragOperation:)]) {
    return [(id<NSDraggingDestination>)backend performDragOperation:sender];
  }
  return NO;
}

- (void)draggingExited:(id<NSDraggingInfo>)sender {
  __strong CrossDeskShellDropDelegate* keep_alive = self;
  (void)keep_alive;
  CrossDeskShellDropTarget* target = self.target;
  _backend_operation = NSDragOperationNone;
  if (target && target.isHandlingDrag) {
    [target draggingExited:sender];
    return;
  }
  id<NSWindowDelegate> backend = self.backendDelegate;
  if ([backend respondsToSelector:@selector(draggingExited:)]) {
    [(id<NSDraggingDestination>)backend draggingExited:sender];
  }
}

- (void)concludeDragOperation:(id<NSDraggingInfo>)sender {
  __strong CrossDeskShellDropDelegate* keep_alive = self;
  (void)keep_alive;
  CrossDeskShellDropTarget* target = self.target;
  _backend_operation = NSDragOperationNone;
  if (target && target.isHandlingDrag) {
    [target concludeDragOperation:sender];
    return;
  }
  id<NSWindowDelegate> backend = self.backendDelegate;
  if ([backend respondsToSelector:@selector(concludeDragOperation:)]) {
    [(id<NSDraggingDestination>)backend concludeDragOperation:sender];
  }
}

- (void)draggingEnded:(id<NSDraggingInfo>)sender {
  __strong CrossDeskShellDropDelegate* keep_alive = self;
  (void)keep_alive;
  CrossDeskShellDropTarget* target = self.target;
  _backend_operation = NSDragOperationNone;
  if (target && target.isHandlingDrag) {
    [target draggingEnded:sender];
    return;
  }
  id<NSWindowDelegate> backend = self.backendDelegate;
  if ([backend respondsToSelector:@selector(draggingEnded:)]) {
    [(id<NSDraggingDestination>)backend draggingEnded:sender];
  }
}

@end

namespace crossdesk {
namespace shell_drag {
namespace {

class DropTargetImpl final : public crossdesk::shell_drag::DropTarget {
 public:
  explicit DropTargetImpl(CrossDeskShellDropTarget* target) : target_(target) {}
  ~DropTargetImpl() override {
    CrossDeskShellDropTarget* target = target_;
    target_ = nil;
    if (!target) return;
    // Supersede any pending completion before the main-thread teardown. If the
    // destructor runs on a worker, keep the target alive until the UI cleanup.
    [target cancelExport];
    if (NSThread.isMainThread) {
      [target invalidate];
    } else {
      dispatch_async(dispatch_get_main_queue(), ^{
        [target invalidate];
      });
    }
  }

  void ArmExport(bool secondary, std::function<void()> left_stream,
                 std::function<void(std::string, crossdesk::shell_drag::Operation)> finished) override {
    [target_ armExport:secondary left:std::move(left_stream) finished:std::move(finished)];
  }

  void CancelExport() override { [target_ cancelExport]; }

 private:
  __strong CrossDeskShellDropTarget* target_ = nil;
};

}  // namespace
}  // namespace shell_drag
}  // namespace crossdesk

namespace crossdesk {
namespace shell_drag {

std::unique_ptr<DropTarget> InstallDropTarget(void* native_view, DropCallbacks callbacks) {
  @autoreleasepool {
    if (!native_view || !callbacks.accepts || !callbacks.dropped) return nullptr;
    if (!NSThread.isMainThread) return nullptr;
    NSView* view = (__bridge NSView*)native_view;
    NSWindow* window = view.window;
    if (!window) return nullptr;

    CrossDeskShellDropDelegate* delegate =
        objc_getAssociatedObject(window, &kDropDelegateKey);
    if (delegate && delegate.target) {
      LOG_WARN("Shell drop target already installed for this window");
      return nullptr;
    }
    CrossDeskShellDropTarget* target =
        [[CrossDeskShellDropTarget alloc] initWithView:view callbacks:std::move(callbacks)];
    if (![target installViewReceiver]) {
      LOG_WARN("Cannot install native file drop receiver on the Flutter view");
      [target invalidate];
      return nullptr;
    }
    if (delegate) {
      // A prior target was invalidated while another window-delegate proxy had
      // wrapped ours. Reuse the retained proxy so that chain still reaches
      // winit instead of deallocating a weak backend link.
      delegate.target = target;
    } else {
      delegate = [[CrossDeskShellDropDelegate alloc] init];
      delegate.backendDelegate = window.delegate;
      delegate.target = target;
      window.delegate = delegate;
      objc_setAssociatedObject(window, &kDropDelegateKey, delegate,
                               OBJC_ASSOCIATION_RETAIN_NONATOMIC);
    }
    target.delegate = delegate;

    // Also accept drags entering through the window chrome.
    [window registerForDraggedTypes:@[ NSPasteboardTypeFileURL ]];
    return std::make_unique<DropTargetImpl>(target);
  }
}

std::vector<std::string> FilesAt(crossdesk::shell_drag::Point point) {
  @autoreleasepool {
    auto paths = FilesAtPoint(point);
    if (!paths.empty()) return paths;
    // Allow Finder a brief moment to process the concurrent remote mouse-down
    // and update its selection before reporting no file at the drag origin.
    [NSThread sleepForTimeInterval:0.045];
    paths = FilesAtPoint(point);
    if (!paths.empty()) return paths;
    const TopWindow top = TopmostWindowAt(point);
    if (top.found && (IsFinderProcess(top.pid) || top.layer < 0)) {
      return FinderSelectionPaths(false);
    }
    return {};
  }
}

std::string DirectoryAt(crossdesk::shell_drag::Point point) {
  @autoreleasepool {
    return DirectoryAtPoint(point, false);
  }
}

std::string UserFolderPath(UserFolder folder) {
  @autoreleasepool {
    const auto type = folder == UserFolder::Desktop ? NSDesktopDirectory : NSDownloadsDirectory;
    NSString* path = NSSearchPathForDirectoriesInDomains(type, NSUserDomainMask, YES).firstObject;
    const char* utf8 = path.isAbsolutePath ? path.UTF8String : nullptr;
    return utf8 ? utf8 : "";
  }
}

}  // namespace shell_drag
}  // namespace crossdesk
