/* Copyright (c) 2026 by DI JUNKUN, All Rights Reserved. */

#include "privacy_wallpaper_mac.h"

#include <ImageIO/ImageIO.h>
#include <dlfcn.h>

#include <algorithm>
#include <cmath>

#include "privacy_cover_style.h"
#include "../../common/desktop_wallpaper_preview.h"

namespace crossdesk {
namespace {

NSDictionary* Dictionary(id value) {
  return [value isKindOfClass:NSDictionary.class] ? value : nil;
}

NSArray* Array(id value) {
  return [value isKindOfClass:NSArray.class] ? value : nil;
}

NSString* String(id value) {
  return [value isKindOfClass:NSString.class] ? value : nil;
}

NSString* WallpaperDirectory() {
  static NSString* root = [NSHomeDirectory() stringByAppendingPathComponent:
      @"Library/Application Support/com.apple.wallpaper"];
  return root;
}

NSDate* Modified(NSURL* url) {
  NSDate* date = nil;
  [url getResourceValue:&date forKey:NSURLContentModificationDateKey error:nil];
  return date;
}

// Index.plist is replaced when the user changes wallpaper. Reuse its parsed
// contents during cover redraws, but select the current Space on each lookup.
NSDictionary* WallpaperIndex() {
  NSURL* url = [NSURL fileURLWithPath:[WallpaperDirectory()
      stringByAppendingPathComponent:@"Store/Index.plist"]];
  NSDate* date = Modified(url);
  if (!date) return nil;
  static NSDate* cached_date;
  static NSDictionary* index;
  if (![date isEqual:cached_date]) {
    index = [NSDictionary dictionaryWithContentsOfURL:url error:nil];
    cached_date = index ? date : nil;
  }
  return index;
}

NSDictionary* Choice(NSDictionary* settings) {
  if (!settings) return nil;
  for (NSString* section in @[@"Linked", @"Desktop"]) {
    NSDictionary* node = Dictionary(settings[section]);
    NSDictionary* content = Dictionary(node[@"Content"]) ?:
        Dictionary(Dictionary(node[@"Desktop"])[@"Content"]);
    NSDictionary* choice = Dictionary(Array(content[@"Choices"]).firstObject);
    if (choice) return choice;
  }
  return Dictionary(Array(Dictionary(settings[@"Content"])[@"Choices"]).firstObject);
}

NSString* CurrentSpace(NSString* uuid, bool primary) {
  NSDictionary* prefs = [NSUserDefaults.standardUserDefaults persistentDomainForName:@"com.apple.spaces"];
  NSDictionary* config = Dictionary(prefs[@"SpacesDisplayConfiguration"]);
  NSDictionary* management = Dictionary(config[@"Management Data"]);
  for (id value in Array(management[@"Monitors"])) {
    NSDictionary* monitor = Dictionary(value);
    NSString* display = String(monitor[@"Display Identifier"]);
    if ([display isEqual:uuid] || (primary && [display isEqual:@"Main"]))
      return String(Dictionary(monitor[@"Current Space"])[@"uuid"]);
  }
  return nil;
}

NSDictionary* WallpaperChoice(CGDirectDisplayID display) {
  NSDictionary* index = WallpaperIndex();
  NSDictionary* displays = Dictionary(index[@"Displays"]);
  NSDictionary* spaces = Dictionary(index[@"Spaces"]);
  if (displays.count || spaces.count) {
    CFUUIDRef id = CGDisplayCreateUUIDFromDisplayID(display);
    NSString* uuid = id ? CFBridgingRelease(CFUUIDCreateString(nullptr, id)) : nil;
    if (id) CFRelease(id);
    NSDictionary* choice = uuid ? Choice(Dictionary(displays[uuid])) : nil;
    if (choice) return choice;
    if (spaces.count) {
      NSString* key = CurrentSpace(uuid, display == CGMainDisplayID());
      NSDictionary* space = key ? Dictionary(spaces[key]) : nil;
      if (!space && !key.length && spaces.count == 1) space = Dictionary(spaces.allValues.firstObject);
      if (uuid) choice = Choice(Dictionary(Dictionary(space[@"Displays"])[uuid]));
      if (!choice) choice = Choice(Dictionary(space[@"Default"])) ?: Choice(space);
      if (choice) return choice;
    }
  }
  return Choice(Dictionary(index[@"AllSpacesAndDisplays"]));
}

NSURL* LocalWallpaperURL(id file) {
  NSString* value = String(Dictionary(file)[@"relative"]) ?: String(file);
  if (!value.length) return nil;
  NSURL* url = value.isAbsolutePath ? [NSURL fileURLWithPath:value] : [NSURL URLWithString:value];
  if (!url.isFileURL || (url.host.length && ![url.host isEqual:@"localhost"])) return nil;
  return url;
}

NSString* AerialName(NSString* directory, NSString* assetID) {
  NSData* data = [NSData dataWithContentsOfFile:[directory stringByAppendingPathComponent:@"entries.json"]];
  if (!data) return nil;
  NSDictionary* manifest = Dictionary([NSJSONSerialization JSONObjectWithData:data options:0 error:nil]);
  for (id value in Array(manifest[@"assets"])) {
    NSDictionary* entry = Dictionary(value);
    if (![entry[@"id"] isEqual:assetID]) continue;
    NSString* key = String(entry[@"localizedNameKey"]);
    if (!key) return nil;
    // Desktop Pictures uses English folder names even on a localized OS.
    NSString* resources = [directory stringByAppendingPathComponent:
        @"TVIdleScreenStrings.bundle/Contents/Resources"];
    for (NSString* path in @[@"Localizable.nocache.loctable", @"en.lproj/Localizable.nocache.strings",
                             @"en.lproj/Localizable.strings"]) {
      NSURL* url = [NSURL fileURLWithPath:[resources stringByAppendingPathComponent:path]];
      NSDictionary* table = [NSDictionary dictionaryWithContentsOfURL:url error:nil];
      NSString* name = String(Dictionary(table[@"en"])[key]) ?: String(table[key]);
      if (name.length && [name.lastPathComponent isEqual:name]) return name;
    }
    return nil;
  }
  return nil;
}

NSURL* StillAt(NSString* directory, NSString* stem) {
  NSString* path = [directory stringByAppendingPathComponent:stem];
  for (NSString* ext in @[@"heic", @"png", @"jpg", @"jpeg"]) {
    NSString* file = [path stringByAppendingPathExtension:ext];
    if ([NSFileManager.defaultManager isReadableFileAtPath:file]) return [NSURL fileURLWithPath:file];
  }
  return nil;
}

NSURL* AerialStillURL(NSString* assetID) {
  static NSString* const system = @"/System/Library/ExtensionKit/Extensions/WallpaperAerialsExtension.appex/Contents/Resources";
  static NSString* const pictures = @"/System/Library/Desktop Pictures/.wallpapers";
  static NSString* const idle = @"/Library/Application Support/com.apple.idleassetsd/Customer";
  NSString* aerials = [WallpaperDirectory() stringByAppendingPathComponent:@"aerials"];
  // The extension, idleassetsd (Sonoma) and the per-user store (newer macOS)
  // ship the same entries.json + TVIdleScreenStrings catalog format.
  for (NSString* directory in @[system, [aerials stringByAppendingPathComponent:@"manifest"], idle]) {
    NSString* name = AerialName(directory, assetID);
    if (!name) continue;
    NSURL* still = StillAt([pictures stringByAppendingPathComponent:name], name);
    if (still) return still;
    break;
  }
  for (NSString* directory in @[[aerials stringByAppendingPathComponent:@"thumbnails"],
                                [idle stringByAppendingPathComponent:@"thumbnails"], idle, system]) {
    NSURL* still = StillAt(directory, assetID);
    if (still) return still;
  }
  // Some idleassetsd releases use a resolution-specific subdirectory.
  for (NSString* path in [NSFileManager.defaultManager enumeratorAtPath:idle]) {
    if (![path.lastPathComponent.stringByDeletingPathExtension isEqual:assetID]) continue;
    if ([@[@"heic", @"png", @"jpg", @"jpeg"] containsObject:path.pathExtension.lowercaseString])
      return [NSURL fileURLWithPath:[idle stringByAppendingPathComponent:path]];
  }
  return nil;
}

NSURL* WorkspaceWallpaper(NSScreen* screen, NSDictionary* choice) {
  if (Array(choice[@"Files"]).count ||
      [choice[@"Provider"] isEqual:@"com.apple.wallpaper.choice.aerials"]) return nil;
  return [NSWorkspace.sharedWorkspace desktopImageURLForScreen:screen];
}

// The caller picks the display on the main thread. Catalog I/O and preview
// encoding can then run entirely on the preview worker.
NSURL* ResolveWallpaper(NSDictionary* choice, NSURL* workspaceURL) {
  for (id file in Array(choice[@"Files"])) {
    NSURL* url = LocalWallpaperURL(file);
    if (url && ![url.pathExtension.lowercaseString isEqual:@"mov"] &&
        [NSFileManager.defaultManager isReadableFileAtPath:url.path]) return url;
  }
  if ([choice[@"Provider"] isEqual:@"com.apple.wallpaper.choice.aerials"]) {
    id config = choice[@"Configuration"];
    if ([config isKindOfClass:NSData.class])
      config = [NSPropertyListSerialization propertyListWithData:config
          options:NSPropertyListImmutable format:nil error:nil];
    NSString* value = String(Dictionary(config)[@"assetID"]);
    NSString* assetID = value ? [[NSUUID alloc] initWithUUIDString:value].UUIDString : nil;
    // NSWorkspace may report the OS default for an aerial. Never use it as
    // a fallback for a missing or animated asset.
    return assetID ? AerialStillURL(assetID) : nil;
  }
  if (Array(choice[@"Files"]).count) return nil;
  return workspaceURL.isFileURL ? workspaceURL : nil;
}

CGImageRef CopyWallpaperWindow(CGDirectDisplayID display) {
  // This entry point is obsolete in the macOS 15 SDK but remains available
  // on systems that support single-window snapshots. Never request access or
  // fall back to a display capture, which would include private app windows.
  using CopyImage = CGImageRef (*)(CGRect, CGWindowListOption, CGWindowID, CGWindowImageOption);
  static const auto copy = reinterpret_cast<CopyImage>(dlsym(RTLD_DEFAULT, "CGWindowListCreateImage"));
  if (!copy || !CGPreflightScreenCaptureAccess()) return nullptr;
  const CGRect bounds = CGDisplayBounds(display);
  const int desktop = CGWindowLevelForKey(kCGDesktopWindowLevelKey);
  NSArray* windows = CFBridgingRelease(CGWindowListCopyWindowInfo(
      kCGWindowListOptionOnScreenOnly, kCGNullWindowID));
  for (NSDictionary* window in windows) {
    const int layer = [window[(__bridge NSString*)kCGWindowLayer] intValue];
    // WallpaperAgent uses desktop - 2 on recent releases. Its owner name
    // is localized (e.g. 墙纸), so match the owning bundle as well.
    if (layer < desktop - 2 || layer > desktop) continue;
    CGRect frame;
    if (!CGRectMakeWithDictionaryRepresentation((__bridge CFDictionaryRef)
            window[(__bridge NSString*)kCGWindowBounds], &frame) ||
        !CGRectContainsRect(frame, bounds)) continue;
    const pid_t pid = [window[(__bridge NSString*)kCGWindowOwnerPID] intValue];
    NSString* bundle = [NSRunningApplication runningApplicationWithProcessIdentifier:pid].bundleIdentifier;
    if (![bundle isEqual:@"com.apple.wallpaper.agent"] && ![bundle isEqual:@"com.apple.dock"] &&
        ![bundle isEqual:@"com.apple.wallpaper"]) continue;
    CGWindowID id = [window[(__bridge NSString*)kCGWindowNumber] unsignedIntValue];
    if (id) return copy(bounds, kCGWindowListOptionIncludingWindow, id,
                        kCGWindowImageBoundsIgnoreFraming | kCGWindowImageNominalResolution);
  }
  return nullptr;
}

}  // namespace

namespace wallpaper_preview {
namespace {

CGImageRef CopyScaled(CGImageRef image, int edge) {
  const auto width = CGImageGetWidth(image), height = CGImageGetHeight(image);
  if (!width || !height) return nullptr;
  const double scale = std::min({1.0, double(edge) / width, double(kMaxHeight) / height});
  const size_t w = std::max(1L, std::lround(width * scale));
  const size_t h = std::max(1L, std::lround(height * scale));
  CGColorSpaceRef space = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
  CGContextRef context = CGBitmapContextCreate(nullptr, w, h, 8, 0, space, kCGImageAlphaNoneSkipLast);
  CGColorSpaceRelease(space);
  if (!context) return nullptr;
  CGContextSetInterpolationQuality(context, kCGInterpolationHigh);
  CGContextDrawImage(context, CGRectMake(0, 0, w, h), image);
  CGImageRef pixels = CGBitmapContextCreateImage(context);
  CGContextRelease(context);
  return pixels;
}

Image EncodeWallpaper(CGImageSourceRef source, CGImageRef captured) {
  int edge = kMaxWidth;
  if (source) {
    CFDictionaryRef properties = CGImageSourceCopyPropertiesAtIndex(source, 0, nullptr);
    if (properties) {
      int source_w = 0, source_h = 0;
      const auto width = static_cast<CFNumberRef>(CFDictionaryGetValue(properties, kCGImagePropertyPixelWidth));
      const auto height = static_cast<CFNumberRef>(CFDictionaryGetValue(properties, kCGImagePropertyPixelHeight));
      if (width && height &&
          CFGetTypeID(width) == CFNumberGetTypeID() &&
          CFGetTypeID(height) == CFNumberGetTypeID() &&
          CFNumberGetValue(width, kCFNumberIntType, &source_w) &&
          CFNumberGetValue(height, kCFNumberIntType, &source_h) &&
          source_w > 0 && source_h > 0) {
        const double scale = std::min({1.0, double(kMaxWidth) / source_w,
                                       double(kMaxHeight) / source_h});
        edge = std::max(1, static_cast<int>(std::lround(
            std::max(source_w, source_h) * scale)));
      }
      CFRelease(properties);
    }
  }
  while (edge > 0) {
    CGImageRef pixels;
    if (captured) {
      pixels = CopyScaled(captured, edge);
    } else {
      NSDictionary* options = @{
          (__bridge NSString*)kCGImageSourceCreateThumbnailFromImageAlways : @YES,
          (__bridge NSString*)kCGImageSourceCreateThumbnailWithTransform : @YES,
          (__bridge NSString*)kCGImageSourceThumbnailMaxPixelSize : @(edge)};
      pixels = CGImageSourceCreateThumbnailAtIndex(source, 0, (__bridge CFDictionaryRef)options);
    }
    if (!pixels) break;
    const int w = static_cast<int>(CGImageGetWidth(pixels));
    const int h = static_cast<int>(CGImageGetHeight(pixels));
    if (w > kMaxWidth || h > kMaxHeight) {
      edge = static_cast<int>(std::floor(edge * std::min(double(kMaxWidth) / w, double(kMaxHeight) / h)));
      CGImageRelease(pixels);
      continue;
    }
    NSBitmapImageRep* rep = [[NSBitmapImageRep alloc] initWithCGImage:pixels];
    CGImageRelease(pixels);
    for (double quality : {0.86, 0.84, 0.80, 0.74, 0.66, 0.58}) {
      NSData* jpeg = [rep representationUsingType:NSBitmapImageFileTypeJPEG
                                      properties:@{NSImageCompressionFactor : @(quality)}];
      if (jpeg.length && jpeg.length <= kMaxBytes)
        return {w, h, std::string(static_cast<const char*>(jpeg.bytes), jpeg.length)};
    }
    edge /= 2;
  }
  return {};
}

Image Preview(CGDirectDisplayID display, NSURL* url) {
  if (url) {
    CGImageSourceRef source = CGImageSourceCreateWithURL((__bridge CFURLRef)url, nullptr);
    if (source) {
      Image result = EncodeWallpaper(source, nullptr);
      CFRelease(source);
      if (!result.jpeg.empty()) return result;
    }
  }
  CGImageRef capture = CopyWallpaperWindow(display);
  if (!capture) return {};
  Image result = EncodeWallpaper(nullptr, capture);
  CGImageRelease(capture);
  return result;
}
}  // namespace

void Request(Completion ready) {
  dispatch_async(dispatch_get_main_queue(), ^{
    NSScreen* screen = NSScreen.screens.firstObject;
    if (!screen) return;
    CGDirectDisplayID display = [screen.deviceDescription[@"NSScreenNumber"] unsignedIntValue];
    NSDictionary* choice = WallpaperChoice(display);
    NSURL* workspace = WorkspaceWallpaper(screen, choice);
    static dispatch_queue_t worker = dispatch_queue_create("cn.farlink.wallpaper", DISPATCH_QUEUE_SERIAL);
    dispatch_async(worker, ^{
      @autoreleasepool {
        static NSDictionary* cached_choice;
        static NSURL* cached_url;
        static NSDate* cached_date;
        static Image cached;
        // The local aerial catalog is much larger than the encoded preview.
        // Avoid parsing it again on every incoming connection.
        NSURL* url = [choice isEqual:cached_choice] ? cached_url : ResolveWallpaper(choice, workspace);
        NSDate* modified = Modified(url);
        if (!url || ![url isEqual:cached_url] || ![modified isEqual:cached_date]) {
          cached = Preview(display, url);
          cached_url = url;
          cached_date = modified;
        }
        cached_choice = url && !workspace && !cached.jpeg.empty() ? choice : nil;
        if (!cached.jpeg.empty()) ready(cached);
      }
    });
  });
}
}  // namespace wallpaper_preview

NSImage* MacPrivacyWallpaperImage(NSScreen* screen) {
  NSNumber* key = screen.deviceDescription[@"NSScreenNumber"];
  if (!key) return nil;
  NSDictionary* choice = WallpaperChoice(key.unsignedIntValue);
  NSURL* workspace = WorkspaceWallpaper(screen, choice);
  id identity = workspace ?: (id)choice ?: NSNull.null;
  static NSMutableDictionary<NSNumber*, NSDictionary*>* cache = [NSMutableDictionary dictionary];
  NSDictionary* entry = cache[key];
  if ([entry[@"identity"] isEqual:identity]) {
    id image = entry[@"image"];
    return [image isKindOfClass:NSImage.class] ? image : nil;
  }
  NSURL* url = ResolveWallpaper(choice, workspace);
  NSImage* image = url ? [[NSImage alloc] initWithContentsOfURL:url] : nil;
  if (!image.valid) {
    CGImageRef capture = CopyWallpaperWindow(key.unsignedIntValue);
    image = capture ? [[NSImage alloc] initWithCGImage:capture size:NSZeroSize] : nil;
    if (capture) CGImageRelease(capture);
  }
  // Cache failures too so a blocked file does not stall every cover redraw.
  cache[key] = @{@"identity": identity, @"image": image ?: (id)NSNull.null};
  return image;
}

bool DrawMacPrivacyAspectFillImage(NSImage* image, NSRect bounds) {
  if (!image || bounds.size.width <= 0 || bounds.size.height <= 0) return false;
  CGImageRef cgimage = [image CGImageForProposedRect:nullptr context:nil hints:nil];
  if (!cgimage) return false;
  const double src_w = CGImageGetWidth(cgimage);
  const double src_h = CGImageGetHeight(cgimage);
  const AspectFillRect crop =
      ComputeAspectFillRect(src_w, src_h, bounds.size.width, bounds.size.height);
  if (crop.w <= 0 || crop.h <= 0) return false;
  CGImageRef cropped = CGImageCreateWithImageInRect(
      cgimage, CGRectMake(crop.x, crop.y, crop.w, crop.h));
  if (!cropped) return false;
  CGContextRef context = NSGraphicsContext.currentContext.CGContext;
  if (!context) { CGImageRelease(cropped); return false; }
  // Quartz places the image's top row at the rect's maximum user-space y.
  // That is correct in a bottom-up context but mirrors the image wherever
  // the y axis points down. NSGraphicsContext.isFlipped only reflects how
  // the context was created, so detect the axis direction from the CTM
  // itself: rectilinear AppKit transforms always have b == c == 0.
  const CGAffineTransform ctm = CGContextGetCTM(context);
  const bool y_down = ctm.b == 0 && ctm.c == 0 && ctm.d < 0;
  CGRect target = bounds;
  CGContextSaveGState(context);
  CGContextSetInterpolationQuality(context, kCGInterpolationHigh);
  if (y_down) {
    CGContextTranslateCTM(context, bounds.origin.x,
                          bounds.origin.y + bounds.size.height);
    CGContextScaleCTM(context, 1, -1);
    target = CGRectMake(0, 0, bounds.size.width, bounds.size.height);
  }
  CGContextDrawImage(context, target, cropped);
  CGContextRestoreGState(context);
  CGImageRelease(cropped);
  return true;
}

void DrawMacPrivacyFallbackWallpaper(NSRect bounds) {
  // A muted slate gradient echoing the default macOS desktop tones: calm,
  // dark and free of any branding.
  NSColor* top = [NSColor colorWithSRGBRed:38.0 / 255 green:44.0 / 255
                                      blue:56.0 / 255 alpha:1];
  NSColor* bottom = [NSColor colorWithSRGBRed:16.0 / 255 green:20.0 / 255
                                         blue:28.0 / 255 alpha:1];
  NSGradient* gradient = [[NSGradient alloc] initWithStartingColor:bottom
                                                       endingColor:top];
  [gradient drawInRect:bounds angle:90];
}

}  // namespace crossdesk
