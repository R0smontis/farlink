/* Copyright (c) 2026 by DI JUNKUN, All Rights Reserved. */
#ifndef _PRIVACY_COVER_STYLE_H_
#define _PRIVACY_COVER_STYLE_H_

#include <cstdint>
#include <cstring>
#include <optional>
#include <string>
#include <string_view>

namespace crossdesk {

// Cross-platform privacy cover appearance. kBranded keeps the historical
// logo plus unlock-instructions cover, kBlack is a plain black screen and
// kWallpaper imitates the host desktop wallpaper so bystanders see nothing
// unusual. kCustomColor and kCustomImage are local-only overrides: their
// payloads are read by the native cover renderer and never enter the wire
// protocol. Values are persisted in config.ini; never renumber them.
enum class PrivacyCoverStyle : int {
  kBranded = 0,
  kBlack = 1,
  kWallpaper = 2,
  kCustomColor = 3,
  kCustomImage = 4,
};

inline const char* PrivacyCoverStyleToString(PrivacyCoverStyle style) {
  switch (style) {
    case PrivacyCoverStyle::kBlack:
      return "black";
    case PrivacyCoverStyle::kWallpaper:
      return "wallpaper";
    case PrivacyCoverStyle::kCustomColor:
      return "custom-color";
    case PrivacyCoverStyle::kCustomImage:
      return "custom-image";
    case PrivacyCoverStyle::kBranded:
    default:
      return "branded";
  }
}

// Accepts the persisted spellings plus a few forgiving aliases. Anything
// unknown yields kBranded, the historical default cover.
inline PrivacyCoverStyle PrivacyCoverStyleFromString(const std::string& value) {
  if (value == "black") return PrivacyCoverStyle::kBlack;
  if (value == "wallpaper" || value == "desktop" || value == "fake-desktop")
    return PrivacyCoverStyle::kWallpaper;
  if (value == "custom-color" || value == "color" || value == "solid-color")
    return PrivacyCoverStyle::kCustomColor;
  if (value == "custom-image" || value == "image")
    return PrivacyCoverStyle::kCustomImage;
  return PrivacyCoverStyle::kBranded;
}

inline bool PrivacyCoverStyleValid(int style) {
  return style >= static_cast<int>(PrivacyCoverStyle::kBranded) &&
         style <= static_cast<int>(PrivacyCoverStyle::kCustomImage);
}

// A custom image is selected locally and is deliberately kept as a path, not
// as image bytes. Reject values that could be interpreted as a URI or contain
// control characters before they reach a native renderer or config file.
inline bool PrivacyCoverImagePathValid(const std::string& path) {
  const std::size_t scheme = path.find("://");
  const std::size_t separator = path.find_first_of("/\\");
  if (path.empty() || path.size() > 32 * 1024 || path.find('\0') != std::string::npos ||
      (scheme != std::string::npos &&
       (separator == std::string::npos || scheme < separator)))
    return false;
  // The Windows broker stores the UTF-16 path in image_path[2048], including
  // its terminating NUL. Check UTF-16 units rather than UTF-8 bytes so valid
  // non-ASCII local paths that fit the IPC field remain usable.
  std::size_t windows_path_units = 0;
  for (std::size_t i = 0; i < path.size();) {
    const auto lead = static_cast<unsigned char>(path[i]);
    std::uint32_t code_point = 0;
    std::size_t length = 0;
    std::uint32_t minimum = 0;
    if (lead < 0x80) {
      code_point = lead;
      length = 1;
    } else if (lead >= 0xc2 && lead <= 0xdf) {
      code_point = lead & 0x1f;
      length = 2;
      minimum = 0x80;
    } else if (lead >= 0xe0 && lead <= 0xef) {
      code_point = lead & 0x0f;
      length = 3;
      minimum = 0x800;
    } else if (lead >= 0xf0 && lead <= 0xf4) {
      code_point = lead & 0x07;
      length = 4;
      minimum = 0x10000;
    } else {
      return false;
    }
    if (i + length > path.size()) return false;
    for (std::size_t j = 1; j < length; ++j) {
      const auto continuation = static_cast<unsigned char>(path[i + j]);
      if ((continuation & 0xc0) != 0x80) return false;
      code_point = (code_point << 6) | (continuation & 0x3f);
    }
    if (code_point < minimum || code_point > 0x10ffff ||
        (code_point >= 0xd800 && code_point <= 0xdfff) ||
        code_point <= 0x1f || (code_point >= 0x7f && code_point <= 0x9f))
      return false;
    windows_path_units += code_point > 0xffff ? 2 : 1;
    if (windows_path_units > 2047) return false;
    i += length;
  }
  return true;
}

inline std::uint32_t PrivacyCoverColorRgb(std::uint32_t rgb) {
  return rgb & 0x00ffffffu;
}

inline std::optional<std::uint32_t> ParsePrivacyCoverColorRgb(
    std::string_view value) {
  if (value.size() != 6) return std::nullopt;
  std::uint32_t rgb = 0;
  for (const unsigned char c : value) {
    std::uint32_t digit = 0;
    if (c >= '0' && c <= '9') digit = c - '0';
    else if (c >= 'a' && c <= 'f') digit = c - 'a' + 10;
    else if (c >= 'A' && c <= 'F') digit = c - 'A' + 10;
    else return std::nullopt;
    rgb = (rgb << 4) | digit;
  }
  return rgb;
}

inline bool PrivacyCoverImageDimensionsValid(std::uint64_t width,
                                              std::uint64_t height) {
  constexpr std::uint64_t kMaxDimension = 32768;
  constexpr std::uint64_t kMaxPixels = 64ull * 1024 * 1024;
  return width > 0 && height > 0 && width <= kMaxDimension &&
         height <= kMaxDimension && width <= kMaxPixels / height;
}

// Legacy profiles predate the style enum and only carry the black_screen
// boolean. The enum field is authoritative once set to a non-default style;
// otherwise the boolean still selects the black cover, so old callers that
// only know black_screen keep working and old config files migrate exactly.
inline PrivacyCoverStyle ResolvePrivacyCoverStyle(int cover_style,
                                                  bool legacy_black_screen) {
  if (PrivacyCoverStyleValid(cover_style) &&
      cover_style != static_cast<int>(PrivacyCoverStyle::kBranded))
    return static_cast<PrivacyCoverStyle>(cover_style);
  if (legacy_black_screen) return PrivacyCoverStyle::kBlack;
  return PrivacyCoverStyle::kBranded;
}

// One-shot persisted-profile resolution: the stored style string is
// authoritative once recognized; missing, empty or unknown strings fall back
// to the legacy black_screen boolean so pre-style profiles migrate exactly.
// ConfigCenter::Load() is a thin INI read over this helper.
inline PrivacyCoverStyle MigratePrivacyCoverStyle(const char* persisted_style,
                                                  bool legacy_black_screen) {
  if (persisted_style && persisted_style[0]) {
    const PrivacyCoverStyle parsed = PrivacyCoverStyleFromString(persisted_style);
    const bool recognized = parsed != PrivacyCoverStyle::kBranded ||
                            std::string(persisted_style) == "branded";
    if (recognized) return parsed;
  }
  return legacy_black_screen ? PrivacyCoverStyle::kBlack
                             : PrivacyCoverStyle::kBranded;
}

struct AspectFillRect {
  double x = 0;
  double y = 0;
  double w = 0;
  double h = 0;
};

// Center-crop rectangle in source-pixel coordinates for aspect-fill scaling,
// matching how macOS draws its desktop picture in "Fill Screen" mode: scale
// the source until both destination dimensions are covered, then crop the
// overflow symmetrically. Degenerate input yields a zero rect.
inline AspectFillRect ComputeAspectFillRect(double src_w, double src_h,
                                            double dst_w, double dst_h) {
  AspectFillRect rect;
  if (src_w <= 0 || src_h <= 0 || dst_w <= 0 || dst_h <= 0) return rect;
  const double scale_x = dst_w / src_w;
  const double scale_y = dst_h / src_h;
  const double scale = scale_x > scale_y ? scale_x : scale_y;
  rect.w = dst_w / scale;
  rect.h = dst_h / scale;
  // Clamp fp noise: an exact aspect match must reproduce the full source.
  if (rect.w > src_w) rect.w = src_w;
  if (rect.h > src_h) rect.h = src_h;
  rect.x = (src_w - rect.w) / 2;
  rect.y = (src_h - rect.h) / 2;
  return rect;
}

}  // namespace crossdesk

#endif  // _PRIVACY_COVER_STYLE_H_
