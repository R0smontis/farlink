#include "runtime/cursor_state_provider.h"
#include "cursor_image_codec.h"

#include <remote_action.h>

#if defined(__APPLE__)

#import <AppKit/AppKit.h>
#import <CoreGraphics/CGRemoteOperation.h>

#include <cstdint>
#include <algorithm>
#include <cmath>
#include <deque>
#include <dlfcn.h>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "runtime/cursor_position.h"
#include "../../privacy/privacy_cursor_mac.h"

namespace crossdesk {
namespace {

// Quartz reports the arrow cursor's event hotspot. The visible apex in the
// current macOS system artwork is about 1.6 logical points above that hotspot
// (NSCursor.arrowCursor has a (5, 5) hotspot). Send this as presentation-only
// metadata so controllers can align their glyph without changing input.
constexpr double kDefaultArrowVisualTipYOffset = -1.6;

struct CursorFingerprint {
  uint64_t pixel_hash = 0;
  size_t width = 0;
  size_t height = 0;
  size_t bytes_per_row = 0;
  CFIndex pixel_bytes = 0;
  NSPoint hot_spot = NSZeroPoint;
};

struct KnownCursor {
  CursorFingerprint fingerprint;
  RemoteCursorShape shape = RemoteCursorShape::default_cursor;
};

bool FingerprintCursor(NSCursor* cursor, CursorFingerprint* fingerprint) {
  if (!cursor || !fingerprint || !cursor.image) return false;

  NSRect proposed_rect = {NSZeroPoint, cursor.image.size};
  CGImageRef image =
      [cursor.image CGImageForProposedRect:&proposed_rect
                                   context:nil
                                     hints:nil];
  if (!image) return false;

  CGDataProviderRef provider = CGImageGetDataProvider(image);
  if (!provider) return false;

  CFDataRef data = CGDataProviderCopyData(provider);
  if (!data) return false;

  // NSCursor.currentSystemCursor returns a fresh NSCursor/NSImage wrapper on
  // each query. Hash the decoded CGImage pixels so it can still be matched to
  // AppKit's semantic cursor instances without encoding a large TIFF every
  // frame.
  constexpr uint64_t kFnvOffsetBasis = 1469598103934665603ULL;
  constexpr uint64_t kFnvPrime = 1099511628211ULL;
  uint64_t hash = kFnvOffsetBasis;
  const UInt8* bytes = CFDataGetBytePtr(data);
  const CFIndex length = CFDataGetLength(data);
  for (CFIndex index = 0; index < length; ++index) {
    hash ^= bytes[index];
    hash *= kFnvPrime;
  }

  fingerprint->pixel_hash = hash;
  fingerprint->width = CGImageGetWidth(image);
  fingerprint->height = CGImageGetHeight(image);
  fingerprint->bytes_per_row = CGImageGetBytesPerRow(image);
  fingerprint->pixel_bytes = length;
  fingerprint->hot_spot = cursor.hotSpot;
  CFRelease(data);
  return true;
}

bool SameCursor(const CursorFingerprint& left,
                const CursorFingerprint& right) {
  return left.pixel_hash == right.pixel_hash && left.width == right.width &&
         left.height == right.height &&
         left.bytes_per_row == right.bytes_per_row &&
         left.pixel_bytes == right.pixel_bytes &&
         NSEqualPoints(left.hot_spot, right.hot_spot);
}

void AddKnownCursor(std::vector<KnownCursor>* cursors, NSCursor* cursor,
                    RemoteCursorShape shape) {
  CursorFingerprint fingerprint;
  if (FingerprintCursor(cursor, &fingerprint)) {
    cursors->push_back({fingerprint, shape});
  }
}

std::vector<KnownCursor> BuildKnownCursors() {
  std::vector<KnownCursor> cursors;
  cursors.reserve(40);

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
  AddKnownCursor(&cursors, NSCursor.arrowCursor,
                 RemoteCursorShape::default_cursor);
  AddKnownCursor(&cursors, NSCursor.pointingHandCursor,
                 RemoteCursorShape::pointer);
  AddKnownCursor(&cursors, NSCursor.crosshairCursor,
                 RemoteCursorShape::crosshair);
  AddKnownCursor(&cursors, NSCursor.IBeamCursor, RemoteCursorShape::text);
  AddKnownCursor(&cursors, NSCursor.IBeamCursorForVerticalLayout,
                 RemoteCursorShape::text);
  AddKnownCursor(&cursors, NSCursor.operationNotAllowedCursor,
                 RemoteCursorShape::not_allowed);
  AddKnownCursor(&cursors, NSCursor.dragLinkCursor, RemoteCursorShape::alias);
  AddKnownCursor(&cursors, NSCursor.dragCopyCursor, RemoteCursorShape::copy);
  AddKnownCursor(&cursors, NSCursor.openHandCursor, RemoteCursorShape::grab);
  AddKnownCursor(&cursors, NSCursor.closedHandCursor,
                 RemoteCursorShape::grabbing);
  AddKnownCursor(&cursors, NSCursor.resizeLeftRightCursor,
                 RemoteCursorShape::ew_resize);
  AddKnownCursor(&cursors, NSCursor.resizeUpDownCursor,
                 RemoteCursorShape::ns_resize);
  AddKnownCursor(&cursors, NSCursor.resizeUpCursor,
                 RemoteCursorShape::n_resize);
  AddKnownCursor(&cursors, NSCursor.resizeRightCursor,
                 RemoteCursorShape::e_resize);
  AddKnownCursor(&cursors, NSCursor.resizeDownCursor,
                 RemoteCursorShape::s_resize);
  AddKnownCursor(&cursors, NSCursor.resizeLeftCursor,
                 RemoteCursorShape::w_resize);
#pragma clang diagnostic pop

#if __MAC_OS_X_VERSION_MAX_ALLOWED >= 150000
  if (@available(macOS 15.0, *)) {
    // Window-frame resize artwork differs from the legacy divider cursors
    // above. Include every edge/corner and both one-way variants. Inward
    // arrows point toward the frame's center; outward arrows point away.
    struct FrameResizeCursorMapping {
      NSCursorFrameResizePosition position;
      RemoteCursorShape bidirectional;
      RemoteCursorShape inward;
      RemoteCursorShape outward;
    };
    constexpr FrameResizeCursorMapping mappings[] = {
        {NSCursorFrameResizePositionTop, RemoteCursorShape::ns_resize,
         RemoteCursorShape::s_resize, RemoteCursorShape::n_resize},
        {NSCursorFrameResizePositionLeft, RemoteCursorShape::ew_resize,
         RemoteCursorShape::e_resize, RemoteCursorShape::w_resize},
        {NSCursorFrameResizePositionBottom, RemoteCursorShape::ns_resize,
         RemoteCursorShape::n_resize, RemoteCursorShape::s_resize},
        {NSCursorFrameResizePositionRight, RemoteCursorShape::ew_resize,
         RemoteCursorShape::w_resize, RemoteCursorShape::e_resize},
        {NSCursorFrameResizePositionTopLeft, RemoteCursorShape::nwse_resize,
         RemoteCursorShape::se_resize, RemoteCursorShape::nw_resize},
        {NSCursorFrameResizePositionTopRight, RemoteCursorShape::nesw_resize,
         RemoteCursorShape::sw_resize, RemoteCursorShape::ne_resize},
        {NSCursorFrameResizePositionBottomLeft, RemoteCursorShape::nesw_resize,
         RemoteCursorShape::ne_resize, RemoteCursorShape::sw_resize},
        {NSCursorFrameResizePositionBottomRight, RemoteCursorShape::nwse_resize,
         RemoteCursorShape::nw_resize, RemoteCursorShape::se_resize},
    };
    for (const FrameResizeCursorMapping& mapping : mappings) {
      AddKnownCursor(
          &cursors,
          [NSCursor frameResizeCursorFromPosition:mapping.position
                                    inDirections:NSCursorFrameResizeDirectionsAll],
          mapping.bidirectional);
      AddKnownCursor(
          &cursors,
          [NSCursor frameResizeCursorFromPosition:mapping.position
                                    inDirections:NSCursorFrameResizeDirectionsInward],
          mapping.inward);
      AddKnownCursor(
          &cursors,
          [NSCursor frameResizeCursorFromPosition:mapping.position
                                    inDirections:NSCursorFrameResizeDirectionsOutward],
          mapping.outward);
    }
  }
#endif

  return cursors;
}

std::optional<RemoteCursorShape> ShapeFromFingerprint(
    const CursorFingerprint& fingerprint) {
  // Sampling begins from the UI tick, after AppKit has initialized its cursor
  // catalog. Cache those fingerprints because only the current cursor needs
  // to be decoded on subsequent frames.
  static const std::vector<KnownCursor> known_cursors = BuildKnownCursors();
  for (const KnownCursor& known : known_cursors) {
    if (SameCursor(fingerprint, known.fingerprint)) return known.shape;
  }
  return std::nullopt;
}

bool TryGetMacCursorSeed(int* seed_out) {
  if (!seed_out) return false;
  using GetCursorSeedFn = int (*)();
  static const GetCursorSeedFn get_seed =
      reinterpret_cast<GetCursorSeedFn>(dlsym(RTLD_DEFAULT, "CGSGetCurrentCursorSeed"));
  if (!get_seed) return false;
  *seed_out = get_seed();
  return true;
}


struct CachedEncodedCursor {
  uint64_t hash = 0;
  uint16_t width = 0;
  uint16_t height = 0;
  int16_t hotspot_x = 0;
  int16_t hotspot_y = 0;
  float scale = 1.0f;
  std::string encoded_b64;
};

bool ExtractMacCursorImage(NSCursor* cursor, CachedEncodedCursor* out) {
  if (!cursor || !cursor.image || !out) return false;
  NSImage* ns_image = cursor.image;
  const NSSize logical_size = ns_image.size;
  if (logical_size.width <= 0.0 || logical_size.height <= 0.0) return false;

  NSRect proposed_rect = {NSZeroPoint, logical_size};
  CGImageRef cg_image = [ns_image CGImageForProposedRect:&proposed_rect
                                                 context:nil
                                                   hints:nil];
  if (!cg_image) return false;

  const size_t src_w = CGImageGetWidth(cg_image);
  const size_t src_h = CGImageGetHeight(cg_image);
  if (src_w == 0 || src_h == 0) return false;

  float scale = static_cast<float>(src_w / logical_size.width);
  if (!std::isfinite(scale) || scale < 0.5f) scale = 1.0f;
  scale = std::clamp(scale, 0.5f, 4.0f);

  size_t dst_w = src_w;
  size_t dst_h = src_h;
  float downscale = 1.0f;
  const size_t max_dim = std::max(dst_w, dst_h);
  if (max_dim > kMaxCursorImageDim) {
    downscale = static_cast<float>(kMaxCursorImageDim) / static_cast<float>(max_dim);
    dst_w = std::max<size_t>(1, static_cast<size_t>(std::lround(src_w * downscale)));
    dst_h = std::max<size_t>(1, static_cast<size_t>(std::lround(src_h * downscale)));
    scale = std::clamp(scale * downscale, 0.25f, 4.0f);
  }

  std::vector<uint8_t> rgba(dst_w * dst_h * 4, 0);
  CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
  if (!cs) return false;
  CGContextRef ctx = CGBitmapContextCreate(
      rgba.data(), dst_w, dst_h, 8, dst_w * 4, cs,
      static_cast<CGBitmapInfo>(kCGImageAlphaPremultipliedLast) | kCGBitmapByteOrder32Big);
  CGColorSpaceRelease(cs);
  if (!ctx) return false;
  CGContextSetInterpolationQuality(ctx, kCGInterpolationHigh);
  CGContextDrawImage(ctx, CGRectMake(0, 0, dst_w, dst_h), cg_image);
  CGContextRelease(ctx);

  // Un-premultiply to straight RGBA8 so all host platforms share one wire format.
  for (size_t i = 0; i < rgba.size(); i += 4) {
    const uint8_t a = rgba[i + 3];
    if (a > 0 && a < 255) {
      rgba[i + 0] = static_cast<uint8_t>(std::min<int>(255, (rgba[i + 0] * 255 + a / 2) / a));
      rgba[i + 1] = static_cast<uint8_t>(std::min<int>(255, (rgba[i + 1] * 255 + a / 2) / a));
      rgba[i + 2] = static_cast<uint8_t>(std::min<int>(255, (rgba[i + 2] * 255 + a / 2) / a));
    }
  }

  const NSPoint hot = cursor.hotSpot;
  const int16_t hot_x = static_cast<int16_t>(
      std::clamp<long>(std::lround(hot.x * scale), 0, static_cast<long>(dst_w)));
  const int16_t hot_y = static_cast<int16_t>(
      std::clamp<long>(std::lround(hot.y * scale), 0, static_cast<long>(dst_h)));
  const uint16_t w16 = static_cast<uint16_t>(dst_w);
  const uint16_t h16 = static_cast<uint16_t>(dst_h);
  const uint64_t hash = HashCursorImage(w16, h16, hot_x, hot_y, scale,
                                        rgba.data(), rgba.size());
  if (hash == 0) return false;
  std::string encoded = EncodeCursorRgbaRleBase64(rgba.data(), dst_w * dst_h);
  if (encoded.empty() || encoded.size() > kMaxCursorImageEncodedBytes) return false;

  out->hash = hash;
  out->width = w16;
  out->height = h16;
  out->hotspot_x = hot_x;
  out->hotspot_y = hot_y;
  out->scale = scale;
  out->encoded_b64 = std::move(encoded);
  return true;
}
}  // namespace

struct CursorStateProvider::Impl {
  static constexpr size_t kMaxCacheEntries = 64;
  std::unordered_map<uint64_t, CachedEncodedCursor> encoded_cache;
  std::deque<uint64_t> cache_order;
  bool has_last_seed = false;
  int last_seed = 0;
  bool last_privacy_hidden = false;
  bool last_visible = false;
  RemoteCursorShape last_shape = RemoteCursorShape::default_cursor;
  bool last_has_encoded = false;
  uint64_t last_fp_key = 0;
};

CursorStateProvider::CursorStateProvider() : impl_(std::make_unique<Impl>()) {}
CursorStateProvider::~CursorStateProvider() = default;

namespace {
bool LocateCursor(const std::vector<DisplayInfo>& displays, int preferred,
                  CursorState* state) {
  CGEventRef event = CGEventCreate(nullptr);
  if (!event) {
    ResetCursorPosition(state);
    return false;
  }
  const CGPoint location = CGEventGetLocation(event);
  CFRelease(event);
  NormalizeCursorPosition(location.x, location.y, displays, preferred, state);
  return true;
}

bool SeparateCursorVisible(bool privacy_hidden, bool session) {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
  return MacSeparateCursorVisible(CGCursorIsVisible(), privacy_hidden, session,
                                  session && CGCursorIsDrawnInFramebuffer());
#pragma clang diagnostic pop
}
}  // namespace

bool CursorStateProvider::SampleMotion(const std::vector<DisplayInfo>& displays, CursorState* state) {
  if (!state || !LocateCursor(displays, -1, state)) return false;
  state->visible = SeparateCursorVisible(IsMacPrivacyCursorHidden(),
                                         OnSessionDisplay(displays, *state));
  return true;
}

bool CursorStateProvider::Sample(const std::vector<DisplayInfo>& displays,
                                 int preferred_display, CursorState* state,
                                 std::string* encoded_image_b64) {
  if (!state) return false;
  if (encoded_image_b64) encoded_image_b64->clear();

  @autoreleasepool {
    const bool privacy_hidden = IsMacPrivacyCursorHidden();
    LocateCursor(displays, preferred_display, state);
    const bool session = OnSessionDisplay(displays, *state);
    const bool cg_visible = SeparateCursorVisible(privacy_hidden, session);

    state->seq = 0;
    state->image_hash = 0;
    state->image_width = 0;
    state->image_height = 0;
    state->hotspot_x = 0;
    state->hotspot_y = 0;
    state->image_scale = 1.0f;

    int seed = 0;
    const bool have_seed = TryGetMacCursorSeed(&seed);
    if (have_seed && impl_->has_last_seed && seed == impl_->last_seed &&
        privacy_hidden == impl_->last_privacy_hidden &&
        cg_visible == impl_->last_visible) {
      state->visible = impl_->last_visible;
      state->shape = impl_->last_shape;
      if (state->visible && impl_->last_has_encoded) {
        auto it = impl_->encoded_cache.find(impl_->last_fp_key);
        if (it != impl_->encoded_cache.end()) {
          state->image_hash = it->second.hash;
          state->image_width = it->second.width;
          state->image_height = it->second.height;
          state->hotspot_x = it->second.hotspot_x;
          state->hotspot_y = it->second.hotspot_y;
          state->image_scale = it->second.scale;
          if (encoded_image_b64) *encoded_image_b64 = it->second.encoded_b64;
        }
      }
    } else {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
      NSCursor* cursor = cg_visible ? NSCursor.currentSystemCursor : nil;
      if (!cursor && cg_visible && (privacy_hidden || session)) cursor = NSCursor.arrowCursor;
#pragma clang diagnostic pop

      // A failed AppKit lookup is an unavailable sample, not pointer lock.
      if (cg_visible && !cursor) return false;
      state->visible = cg_visible;
      state->shape = RemoteCursorShape::none;
      bool has_encoded = false;
      uint64_t fp_key = 0;
      if (state->visible && cursor != nil) {
        CursorFingerprint fp{};
        if (FingerprintCursor(cursor, &fp)) {
          const auto standard = ShapeFromFingerprint(fp);
          state->shape = standard.value_or(RemoteCursorShape::default_cursor);
          fp_key = fp.pixel_hash ^
              (static_cast<uint64_t>(std::lround(fp.hot_spot.x * 16.0)) << 16) ^
              (static_cast<uint64_t>(std::lround(fp.hot_spot.y * 16.0)) << 32);
          // Always extract & cache the real macOS cursor bitmap (even for
          // standard arrow/hand/I-beam shapes) so Windows controllers render
          // authentic macOS cursor styles rather than local Windows cursors.
          auto it = impl_->encoded_cache.find(fp_key);
          if (it == impl_->encoded_cache.end()) {
            CachedEncodedCursor entry{};
            if (ExtractMacCursorImage(cursor, &entry)) {

              while (impl_->cache_order.size() >= Impl::kMaxCacheEntries) {
                const uint64_t oldest = impl_->cache_order.front();
                impl_->cache_order.pop_front();
                impl_->encoded_cache.erase(oldest);
              }
              impl_->cache_order.push_back(fp_key);
              it = impl_->encoded_cache.emplace(fp_key, std::move(entry)).first;
            }
          }
          if (it != impl_->encoded_cache.end()) {
            has_encoded = true;
            state->image_hash = it->second.hash;
            state->image_width = it->second.width;
            state->image_height = it->second.height;
            state->hotspot_x = it->second.hotspot_x;
            state->hotspot_y = it->second.hotspot_y;
            state->image_scale = it->second.scale;
            if (encoded_image_b64) *encoded_image_b64 = it->second.encoded_b64;
          }
        } else {
          state->shape = RemoteCursorShape::default_cursor;
        }
      }
      if (have_seed) {
        impl_->has_last_seed = true;
        impl_->last_seed = seed;
        impl_->last_privacy_hidden = privacy_hidden;
        impl_->last_visible = state->visible;
        impl_->last_shape = state->shape;
        impl_->last_has_encoded = has_encoded;
        impl_->last_fp_key = fp_key;
      }
    }

    state->render_mode = state->visible ? CursorRenderMode::separate
                                        : CursorRenderMode::hidden;
    state->hidden_reason = state->visible ? CursorHiddenReason::unspecified
                                          : CursorHiddenReason::system_hidden;
    if (state->position_valid && state->visible &&
        state->shape == RemoteCursorShape::default_cursor && !state->image_hash &&
        state->display_id >= 0 &&
        state->display_id < static_cast<int>(displays.size())) {
      const double display_height =
          std::max(displays[state->display_id].height, 1);
      state->visual_offset_y = static_cast<float>(
          kDefaultArrowVisualTipYOffset / display_height);
    }
    return true;
  }
}

}  // namespace crossdesk

#endif
