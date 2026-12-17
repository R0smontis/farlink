#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace crossdesk::wallpaper_preview {

inline constexpr int kMaxWidth = 2560;
inline constexpr int kMaxHeight = 1440;
inline constexpr std::size_t kMaxBytes = 1024 * 1024;
// Complete JSON envelope (base64 payload plus field names) accepted on the wire.
inline constexpr std::size_t kMaxWireBytes = (kMaxBytes + 2) / 3 * 4 + 4096;
// Each KCP reliable message must stay safely below KCP's 127-fragment cap
// (~139 KiB at 1150 B MTU) and below kMaxClipboardBytes (128 KiB).
inline constexpr std::size_t kMaxSingleFrameBytes = 96 * 1024;
inline constexpr std::size_t kChunkBase64Bytes = 64 * 1024;
inline constexpr std::size_t kMaxChunks = 32;
inline constexpr std::string_view kType = "desktop_wallpaper_preview";
inline constexpr std::string_view kChunkType = "desktop_wallpaper_preview_chunk";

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
// Splits a 2K wallpaper into KCP-safe frames (<= 96 KiB each). For small
// wallpapers, returns a single legacy `desktop_wallpaper_preview` frame.
std::vector<std::string> ChunkMessages(const Image& image);
// A matching envelope with a malformed JPEG produces no preview. Ordinary
// control messages must continue through their normal handlers.
std::shared_ptr<const std::string> Parse(std::string_view message, bool* matched = nullptr);

class ChunkAssembler {
 public:
  // Feeds a candidate control message. Returns the completed JPEG once the
  // final chunk arrives; sets *matched = true for any wallpaper chunk frame.
  std::shared_ptr<const std::string> Feed(std::string_view message,
                                          bool* matched = nullptr);
  void Reset() {
    id_ = 0;
    width_ = 0;
    height_ = 0;
    total_ = 0;
    received_ = 0;
    chunks_.clear();
  }

 private:
  uint64_t id_ = 0;
  int width_ = 0;
  int height_ = 0;
  size_t total_ = 0;
  size_t received_ = 0;
  std::vector<std::string> chunks_;
};


#if defined(_WIN32) || (defined(__linux__) && !defined(__OHOS__))
Image ReadFile(const std::filesystem::path& path);
#endif

}  // namespace crossdesk::wallpaper_preview
