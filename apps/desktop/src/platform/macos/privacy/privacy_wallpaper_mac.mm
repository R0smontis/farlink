/* Copyright (c) 2026 by DI JUNKUN, All Rights Reserved. */

#include "privacy_wallpaper_mac.h"

#include <ImageIO/ImageIO.h>
#include <algorithm>
#include <cmath>
#include <mutex>

#include "privacy_cover_style.h"
#include "../../common/desktop_wallpaper_preview.h"

namespace crossdesk {
namespace {

// One decoded desktop picture per display, invalidated automatically when the
// wallpaper URL changes (the key is the display id, the URL is remembered
// alongside). Bounded by the number of attached screens, so no eviction
// policy is needed beyond replacement.
std::mutex cache_mutex;

NSMutableDictionary<NSNumber*, NSDictionary*>* Cache() {
  static NSMutableDictionary<NSNumber*, NSDictionary*>* store = nil;
  static dispatch_once_t once;
  dispatch_once(&once, ^{ store = [NSMutableDictionary dictionary]; });
  return store;
}

NSImage* LoadWallpaperImage(NSURL* url) {
  if (!url) return nil;
  // filePromise/remote URLs never appear here, but a non-file URL cannot be
  // read synchronously anyway.
  if (!url.isFileURL) return nil;
  NSImage* image = [[NSImage alloc] initWithContentsOfURL:url];
  if (!image.valid) return nil;
  // Dynamic .heic wallpapers decode to a single still through NSImage. When
  // even that fails (sandbox, corrupted container) the reps are empty and
  // the caller falls back to the gradient.
  for (NSImageRep* rep in image.representations) {
    if (rep.pixelsWide > 0 && rep.pixelsHigh > 0) return image;
  }
  return nil;
}

}  // namespace

namespace wallpaper_preview {
namespace {
Image EncodeWallpaper(NSURL* url) {
  CGImageSourceRef source = CGImageSourceCreateWithURL((__bridge CFURLRef)url, nullptr);
  if (!source) return {};
  Image result;
  // ImageIO decodes the first still of dynamic HEIC wallpapers at thumbnail
  // resolution. Adjust the longer edge for tall and rotated pictures.
  int edge = kMaxWidth;
  while (edge > 0) {
    NSDictionary* options = @{
        (__bridge NSString*)kCGImageSourceCreateThumbnailFromImageAlways : @YES,
        (__bridge NSString*)kCGImageSourceCreateThumbnailWithTransform : @YES,
        (__bridge NSString*)kCGImageSourceThumbnailMaxPixelSize : @(edge)};
    CGImageRef pixels = CGImageSourceCreateThumbnailAtIndex(source, 0, (__bridge CFDictionaryRef)options);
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
    for (double quality : {0.78, 0.62, 0.45}) {
      NSData* jpeg = [rep representationUsingType:NSBitmapImageFileTypeJPEG
                                      properties:@{NSImageCompressionFactor : @(quality)}];
      if (!jpeg.length || jpeg.length > kMaxBytes) continue;
      result = {w, h, std::string(static_cast<const char*>(jpeg.bytes), jpeg.length)};
      break;
    }
    if (!result.jpeg.empty()) break;
    edge /= 2;
  }
  CFRelease(source);
  return result;
}
}  // namespace

void Request(Completion ready) {
  dispatch_async(dispatch_get_main_queue(), ^{
    NSScreen* screen = NSScreen.screens.firstObject;
    if (!screen) return;
    NSURL* url = [NSWorkspace.sharedWorkspace desktopImageURLForScreen:screen];
    if (!url.isFileURL) return;
    static dispatch_queue_t worker = dispatch_queue_create("cn.farlink.wallpaper", DISPATCH_QUEUE_SERIAL);
    dispatch_async(worker, ^{
      @autoreleasepool {
        static NSURL* cached_url = nil;
        static NSDate* cached_date = nil;
        static Image cached;
        NSDate* modified = nil;
        [url getResourceValue:&modified forKey:NSURLContentModificationDateKey error:nil];
        if (![url isEqual:cached_url] || ![modified isEqual:cached_date]) {
          cached = EncodeWallpaper(url);
          cached_url = url;
          cached_date = modified;
        }
        if (!cached.jpeg.empty()) ready(cached);
      }
    });
  });
}
}  // namespace wallpaper_preview

NSImage* MacPrivacyWallpaperImage(NSScreen* screen) {
  if (!screen) return nil;
  NSURL* url = [[NSWorkspace sharedWorkspace] desktopImageURLForScreen:screen];
  if (!url) return nil;
  NSNumber* key = screen.deviceDescription[@"NSScreenNumber"];
  if (!key) return nil;
  NSString* url_key = url.absoluteString;
  std::lock_guard lock(cache_mutex);
  NSMutableDictionary* store = Cache();
  NSDictionary* entry = store[key];
  if (entry && [entry[@"url"] isEqualToString:url_key]) {
    id image = entry[@"image"];
    return [image isKindOfClass:NSImage.class] ? (NSImage*)image : nil;
  }
  NSImage* image = LoadWallpaperImage(url);
  if (!image) {
    // Negative caching matters as much as positive caching: an unreadable
    // wallpaper must not be re-decoded on every frame of the cover redraw.
    store[key] = @{@"url": url_key, @"image": [NSNull null]};
    return nil;
  }
  store[key] = @{@"url": url_key, @"image": image};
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
