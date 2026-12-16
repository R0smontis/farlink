#pragma once

#include <cstddef>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

namespace crossdesk::wallpaper_preview {

inline constexpr int kMaxWidth = 2560;
inline constexpr int kMaxHeight = 1440;
inline constexpr std::size_t kMaxBytes = 1536 * 1024;
// Complete JSON envelope (base64 payload plus field names) accepted on the wire.
inline constexpr std::size_t kMaxWireBytes = (kMaxBytes + 2) / 3 * 4 + 4096;
inline constexpr std::string_view kType = "desktop_wallpaper_preview";

struct Image {
  int width = 0;
  int height = 0;
  std::string jpeg;
};

// Only called for a readable wallpaper. No fallback desktop capture on the
// host: a controller can take its own snapshot of the authorized video stream.
using Completion = std::function<void(const Image&)>;
#ifdef __APPLE__
void Request(Completion ready);
#endif
std::string Message(const Image& image);
// A matching envelope with a malformed JPEG produces no preview. Ordinary
// control messages must continue through their normal handlers.
std::shared_ptr<const std::string> Parse(std::string_view message, bool* matched = nullptr);

#if defined(_WIN32) || (defined(__linux__) && !defined(__OHOS__))
Image ReadFile(const std::filesystem::path& path);
#endif

}  // namespace crossdesk::wallpaper_preview
