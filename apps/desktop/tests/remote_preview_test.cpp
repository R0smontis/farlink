#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

#include "platform/common/desktop_wallpaper_preview.h"
#include "stb_image_write.h"
#include "thumbnail.h"

namespace {
namespace fs = std::filesystem;
namespace wallpaper = crossdesk::wallpaper_preview;
using crossdesk::RemotePreviewMode;
using crossdesk::Thumbnail;

void Check(bool ok, const char* message) {
  if (!ok) throw std::runtime_error(message);
}

struct Cache {
  fs::path path = fs::temp_directory_path() / ("farlink-preview-" +
      std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  Cache() { Check(fs::create_directory(path), "temporary directory"); }
  ~Cache() { std::error_code error; fs::remove_all(path, error); }
};

std::string Read(const fs::path& path) {
  std::ifstream input(path, std::ios::binary);
  Check(input.good(), "missing preview");
  return {std::istreambuf_iterator<char>(input), {}};
}

wallpaper::Image MakeWallpaper() {
  wallpaper::Image image{512, 512, {}};
  std::vector<unsigned char> pixels(image.width * image.height * 3);
  std::mt19937 random(983);
  for (auto& pixel : pixels) pixel = static_cast<unsigned char>(random());
  Check(stbi_write_jpg_to_func([](void* out, void* data, int length) {
    static_cast<std::string*>(out)->append(static_cast<const char*>(data), length);
  }, &image.jpeg, image.width, image.height, 3, pixels.data(), 90) != 0, "JPEG fixture");
  return image;
}

fs::path Visible(Thumbnail& cache) {
  std::vector<std::pair<std::string, Thumbnail::RecentConnection>> records;
  Check(cache.LoadThumbnail(records) == 0 && records.size() == 1, "history lost");
  return records[0].second.image_path;
}

void TestShortConnection() {
  Cache dir;
  const std::string id = "123456789";
  const auto jpg = dir.path / (id + ".jpg");
  const auto png = dir.path / (id + ".png");
  Thumbnail cache(dir.path.string());
  std::string nv12(8 * 8 * 3 / 2, 'a');
  const auto close = [&](const std::string* image = nullptr) {
    Check(cache.SaveToThumbnail(nv12.data(), 8, 8, id, "host", "",
        crossdesk::HostPlatform::Unknown, nullptr, {}, image) == 0, "save preview");
  };
  const auto wallpaper = MakeWallpaper();
  const auto chunks = crossdesk::wallpaper_preview::ChunkMessages(wallpaper);
  Check(chunks.size() > 1, "fixture must span multiple control messages");
  crossdesk::wallpaper_preview::ChunkAssembler assembler;
  // A decoder can produce frames before the final chunk arrives.
  for (size_t i = 0; i + 1 < chunks.size(); ++i) {
    Check(!assembler.Feed(chunks[i]), "incomplete wallpaper accepted");
  }
  close();
  Check(Visible(cache).empty() && !fs::exists(png), "first short session captured a frame");
  auto decoded = assembler.Feed(chunks.back());
  Check(decoded && *decoded == wallpaper.jpeg, "wallpaper not reassembled");
  close(decoded.get());
  Check(Visible(cache) == jpg && Read(jpg) == wallpaper.jpeg, "wallpaper was not stored");
  const auto original_time = fs::last_write_time(jpg);
  for (int i = 0; i < 3; ++i) {
    assembler.Reset();
    close(assembler.Feed(chunks.front()).get());
    Check(Visible(cache) == jpg && !fs::exists(png) && fs::last_write_time(jpg) == original_time,
          "late video frame replaced an existing wallpaper");
  }
  Check(cache.SetPreviewMode(RemotePreviewMode::Screenshot) == 0, "enable screenshot");
  Check(Visible(cache).empty(), "screenshot mode showed a wallpaper");
  close();
  Check(Visible(cache) == png && Read(png).substr(0, 4) == "\x89PNG", "explicit screenshot missing");
  const auto screenshot = Read(png);
  Check(cache.SetPreviewMode(RemotePreviewMode::Wallpaper) == 0, "restore wallpaper");
  nv12.assign(nv12.size(), 'b');
  close();  // A cleanup task queued in screenshot mode finishes after the switch.
  Check(Visible(cache) == jpg && Read(jpg) == wallpaper.jpeg && Read(png) == screenshot,
        "queued screenshot crossed the source change");
  Thumbnail restarted(dir.path.string());
  Check(Visible(restarted) == jpg, "restart selected the wrong cache");
  fs::remove(jpg);
  Check(Visible(restarted).empty(), "PNG-only cache was used as wallpaper");
  close(decoded.get());
  Check(cache.SetPreviewMode(RemotePreviewMode::Disabled) == 0, "disable preview");
  close(decoded.get());
  Check(Visible(cache).empty() && !fs::exists(png) && !fs::exists(jpg),
        "disabled previews were retained or recreated");
}

void TestLegacy() {
  Cache dir;
  Thumbnail cache(dir.path.string());
  std::ofstream(dir.path / "123456789Nold", std::ios::binary) << "legacy screenshot";
  Check(Visible(cache).empty(), "legacy migration exposed a screenshot");
  Check(cache.SetPreviewMode(RemotePreviewMode::Screenshot) == 0 &&
        Read(Visible(cache)) == "legacy screenshot", "legacy migration lost the screenshot");
}
}  // namespace

int main() {
  try {
    TestShortConnection();
    TestLegacy();
    std::cout << "Remote preview source isolation passed\n";
  } catch (const std::exception& error) {
    std::cerr << "FAIL: " << error.what() << '\n';
    return 1;
  }
}
