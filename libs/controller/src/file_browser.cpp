#include "file_browser.h"

#include <file_transfer_core.h>
#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <set>
#include <stdexcept>
#include <string_view>

#ifdef _WIN32
#include <windows.h>
#include <shlobj.h>
#include <shellapi.h>
#include <wincodec.h>
#include <wincrypt.h>
#include <wrl/client.h>
#ifdef _MSC_VER
#pragma comment(lib, "windowscodecs.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "crypt32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "uuid.lib")
#endif
#elif defined(__APPLE__)
#include <TargetConditionals.h>
#if TARGET_OS_OSX
#include <CoreFoundation/CoreFoundation.h>
#include <CoreGraphics/CoreGraphics.h>
#include <ImageIO/ImageIO.h>
#include <dlfcn.h>
#include <objc/message.h>
#include <objc/runtime.h>
#endif
#endif

namespace crossdesk {
namespace {
using Json = FileBrowser::Json;
namespace fs = std::filesystem;
constexpr size_t kPageEntries = 512;
// Keep every file_browser JSON frame safely below KCP's 127-fragment cap
// (~139 KiB at MAX_NALU_LEN=1150) so rich thumbnail pages never fail ikcp_send.
constexpr size_t kPageBytes = 88000;
constexpr size_t kThumbnailBatch = 32;
constexpr size_t kThumbnailBytes = 24 * 1024;  // 32 KiB after base64.
// The system's picture of a file or folder: a preview where the platform has
// one and its icon otherwise. An icon keeps its transparent background as
// PNG. A photo is far smaller as JPEG.
struct Preview {
  std::string data;  // base64
  const char* mime = "";
};

template <typename Map, typename Pred>
void EraseMatching(Map& map, Pred predicate) {
  for (auto it = map.begin(); it != map.end();) {
    if (predicate(*it)) it = map.erase(it);
    else ++it;
  }
}
fs::path PathFromUtf8(std::string_view value) {
#if defined(__cpp_char8_t)
  return fs::path(std::u8string(value.begin(), value.end()));
#else
  return fs::u8path(value.begin(), value.end());
#endif
}
std::string Utf8(const fs::path& path) {
  const auto value = path.u8string();
  return {value.begin(), value.end()};
}

// Relative directories are interpreted on the receiving platform. Leave
// absolute paths (which belong to one side only) in their native spelling.
std::string WireDirectory(const fs::path& path) {
  const auto value = path.generic_u8string();
  return {value.begin(), value.end()};
}
#ifdef _WIN32
using Microsoft::WRL::ComPtr;
struct ShellApartment {
  HRESULT status = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  ~ShellApartment() { if (SUCCEEDED(status)) CoUninitialize(); }
};
fs::path KnownFolder(REFKNOWNFOLDERID id) {
  PWSTR raw = nullptr;
  if (FAILED(SHGetKnownFolderPath(id, KF_FLAG_DONT_VERIFY, nullptr, &raw))) return {};
  fs::path path(raw);
  CoTaskMemFree(raw);
  return path;
}
#endif
fs::path Home() {
#ifdef _WIN32
  auto home = KnownFolder(FOLDERID_Profile);
  if (!home.empty()) return home;
#else
  if (const auto* home = std::getenv("HOME"); home && *home) return PathFromUtf8(home);
#endif
  return fs::current_path();
}
Json Failure(const std::string& reason) { return {{"ok", false}, {"error", reason}}; }
template <typename FileTime>
auto SystemTime(FileTime time, FileTime file_now, std::chrono::system_clock::time_point system_now) {
  return std::chrono::time_point_cast<std::chrono::system_clock::duration>(time - file_now + system_now);
}
Json QuickAccess(const std::function<bool()>& cancelled) {
  Json entries = Json::array();
  std::set<fs::path::string_type> seen;
  const auto add = [&](const fs::path& path, const char* kind) {
    if (!path.is_absolute()) return;
    auto key = path.lexically_normal().native();
#ifdef _WIN32
    CharLowerBuffW(key.data(), static_cast<DWORD>(key.size()));
#endif
    if (!seen.insert(std::move(key)).second) return;
    const auto text = Utf8(path);
    if (text.size() > 4096) return;
    entries.push_back({{"name", path.has_filename() ? Utf8(path.filename()) : text}, {"path", text},
                       {"kind", kind}, {"directory", true}, {"size", 0}, {"modified", ""}, {"link", false}});
  };
#ifdef _WIN32
  ShellApartment apartment;
  add(Home(), "home");
  add(KnownFolder(FOLDERID_Desktop), "desktop");
  add(KnownFolder(FOLDERID_Downloads), "downloads");
  add(KnownFolder(FOLDERID_Documents), "documents");
  add(KnownFolder(FOLDERID_Pictures), "pictures");
  add(KnownFolder(FOLDERID_Videos), "videos");
  add(KnownFolder(FOLDERID_Music), "music");
  ComPtr<IShellItem> quick;
  ComPtr<IEnumShellItems> items;
  if (SUCCEEDED(SHCreateItemFromParsingName(L"shell:::{679f85cb-0220-4080-b29b-5540cc05aab6}",
                                             nullptr, IID_PPV_ARGS(&quick))) &&
      SUCCEEDED(quick->BindToHandler(nullptr, BHID_EnumItems, IID_PPV_ARGS(&items)))) {
    ComPtr<IShellItem> item;
    while (items->Next(1, item.ReleaseAndGetAddressOf(), nullptr) == S_OK) {
      if (cancelled && cancelled()) return Failure("cancelled");
      SFGAOF attributes = 0;
      PWSTR raw = nullptr;
      if (item->GetAttributes(SFGAO_FOLDER | SFGAO_FILESYSTEM, &attributes) == S_OK &&
          SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &raw))) {
        add(fs::path(raw), "pinned");
        CoTaskMemFree(raw);
      }
    }
  }
  const DWORD drives = GetLogicalDrives();
  for (unsigned int index = 0; index < 26; ++index) {
    if (drives & (1UL << index)) add(std::wstring(1, static_cast<wchar_t>(L'A' + index)) + L":\\", "drive");
  }
#else
  const auto home = Home();
  add(home, "home");
  add(home / "Desktop", "desktop");
  add(home / "Downloads", "downloads");
  add(home / "Documents", "documents");
  add(home / "Pictures", "pictures");
#if defined(__APPLE__) && TARGET_OS_OSX
  add(home / "Movies", "videos");
  add(home / "Music", "music");
  add("/Applications", "applications");
  std::error_code ec;
  fs::directory_iterator it("/Volumes", fs::directory_options::skip_permission_denied, ec), end;
  for (; it != end; it.increment(ec)) {
    if (cancelled && cancelled()) return Failure("cancelled");
    if (it->path().filename().native().front() != '.' && it->is_directory(ec)) add(it->path(), "drive");
  }
#else
  add(home / "Videos", "videos");
  add(home / "Music", "music");
  add("/", "drive");
#endif
#endif
  if (cancelled && cancelled()) return Failure("cancelled");
  Json result{{"ok", true}, {"path", "@quick_access"}, {"parent", ""}, {"truncated", false}};
  result["entries"] = std::move(entries);
  return result;
}
#ifdef _WIN32
// The shell hands icons over with premultiplied alpha. A preview provider
// without an alpha channel leaves that byte zero in every pixel.
bool HasAlpha(HBITMAP handle) {
  DIBSECTION section{};
  if (GetObjectW(handle, static_cast<int>(sizeof(section)), &section) != static_cast<int>(sizeof(section)) ||
      section.dsBm.bmBitsPixel != 32 || !section.dsBm.bmBits) return false;
  const auto* pixels = static_cast<const BYTE*>(section.dsBm.bmBits);
  const size_t count = static_cast<size_t>(section.dsBm.bmWidth) *
                       static_cast<size_t>(std::abs(section.dsBm.bmHeight));
  bool transparent = false, opaque = false;
  for (size_t i = 0; i < count; ++i) {
    const BYTE alpha = pixels[i * 4 + 3];
    if (alpha != 0 && alpha != 255) return true;
    (alpha ? opaque : transparent) = true;
  }
  return transparent && opaque;
}
Preview Thumbnail(const fs::path& path, int size, bool computer = false) {
  ComPtr<IWICImagingFactory> factory;
  ComPtr<IWICBitmap> bitmap;
  bool alpha = false;
  HBITMAP handle = nullptr;
  ComPtr<IShellItemImageFactory> images;
  const auto hr = computer
      ? SHGetKnownFolderItem(FOLDERID_ComputerFolder, KF_FLAG_DEFAULT, nullptr, IID_PPV_ARGS(&images))
      : SHCreateItemFromParsingName(path.c_str(), nullptr, IID_PPV_ARGS(&images));
  if (SUCCEEDED(hr)) {
    if (FAILED(images->GetImage({size, size}, SIIGBF_RESIZETOFIT, &handle)) || !handle) {
      if (handle) { DeleteObject(handle); handle = nullptr; }
      if (FAILED(images->GetImage({size, size}, SIIGBF_ICONONLY, &handle)) || !handle) {
        if (handle) { DeleteObject(handle); handle = nullptr; }
      }
    }
  }
  if (handle) {
    alpha = HasAlpha(handle);
    if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                   IID_PPV_ARGS(&factory))))
      factory->CreateBitmapFromHBITMAP(handle, nullptr,
          alpha ? WICBitmapUsePremultipliedAlpha : WICBitmapIgnoreAlpha, &bitmap);
    DeleteObject(handle);
  }
  if (!bitmap) {
    if (!factory &&
        FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&factory))))
      return {};
    SHFILEINFOW info{};
    // Query the real shell item icon first so Windows drives (C:\) and Quick
    // Access folders (Desktop/Downloads/Pictures/OneDrive) return their native
    // shell icons instead of the generic yellow folder icon.
    if (computer) {
      SHSTOCKICONINFO stock{};
      stock.cbSize = sizeof(stock);
      if (FAILED(SHGetStockIconInfo(SIID_DESKTOPPC, SHGSI_ICON | SHGSI_LARGEICON, &stock))) return {};
      info.hIcon = stock.hIcon;
    } else if ((!SHGetFileInfoW(path.c_str(), 0, &info, static_cast<UINT>(sizeof(info)),
                         SHGFI_ICON | SHGFI_LARGEICON) ||
         !info.hIcon) &&
        (!SHGetFileInfoW(path.c_str(), FILE_ATTRIBUTE_DIRECTORY, &info,
                         static_cast<UINT>(sizeof(info)),
                         SHGFI_ICON | SHGFI_LARGEICON | SHGFI_USEFILEATTRIBUTES) ||
         !info.hIcon)) {
      return {};
    }
    if (SUCCEEDED(factory->CreateBitmapFromHICON(info.hIcon, &bitmap))) alpha = true;
    DestroyIcon(info.hIcon);
  }
  if (!bitmap || !factory) return {};
  UINT width = 0, height = 0;
  BYTE encoded[kThumbnailBytes];
  ComPtr<IWICStream> stream;
  ComPtr<IWICBitmapEncoder> encoder;
  ComPtr<IWICBitmapFrameEncode> frame;
  ComPtr<IWICBitmapSource> pixels;
  auto format = alpha ? GUID_WICPixelFormat32bppBGRA : GUID_WICPixelFormat24bppBGR;
  if (FAILED(bitmap->GetSize(&width, &height)) ||
      FAILED(WICConvertBitmapSource(format, bitmap.Get(), &pixels)) ||
      FAILED(factory->CreateStream(&stream)) ||
      FAILED(stream->InitializeFromMemory(encoded, static_cast<DWORD>(sizeof(encoded)))) ||
      FAILED(factory->CreateEncoder(alpha ? GUID_ContainerFormatPng : GUID_ContainerFormatJpeg,
                                    nullptr, &encoder)) ||
      FAILED(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache)) ||
      FAILED(encoder->CreateNewFrame(&frame, nullptr)) || FAILED(frame->Initialize(nullptr)) ||
      FAILED(frame->SetSize(width, height)) || FAILED(frame->SetPixelFormat(&format)) ||
      FAILED(frame->WriteSource(pixels.Get(), nullptr)) || FAILED(frame->Commit()) || FAILED(encoder->Commit())) return {};
  ULARGE_INTEGER written{};
  if (FAILED(stream->Seek({}, STREAM_SEEK_CUR, &written)) || written.QuadPart > sizeof(encoded)) return {};
  DWORD length = ((written.LowPart + 2) / 3) * 4 + 1;
  std::string result(length, '\0');
  if (!CryptBinaryToStringA(encoded, written.LowPart, CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF,
                            result.data(), &length)) return {};
  result.resize(length);
  return {std::move(result), alpha ? "image/png" : "image/jpeg"};
}
#elif defined(__APPLE__) && TARGET_OS_OSX
// This library is compiled as C++. Invoke the thread-safe NSWorkspace icon
// lookup through the runtime when Quick Look has no preview (e.g. an .app).
CGImageRef WorkspaceIcon(CFURLRef url, int size) {
  using Message = id (*)(id, SEL);
  auto send = reinterpret_cast<Message>(objc_msgSend);
  id pool = send(reinterpret_cast<id>(objc_getClass("NSAutoreleasePool")), sel_registerName("new"));
  id workspace = send(reinterpret_cast<id>(objc_getClass("NSWorkspace")), sel_registerName("sharedWorkspace"));
  CFStringRef path = CFURLCopyFileSystemPath(url, kCFURLPOSIXPathStyle);
  const auto icon = reinterpret_cast<id (*)(id, SEL, CFStringRef)>(objc_msgSend)(
      workspace, sel_registerName("iconForFile:"), path);
  CFRelease(path);
  CGRect rect = CGRectMake(0, 0, size, size);
  const auto image = reinterpret_cast<CGImageRef (*)(id, SEL, CGRect*, id, id)>(objc_msgSend)(
      icon, sel_registerName("CGImageForProposedRect:context:hints:"), &rect, nullptr, nullptr);
  if (image) CGImageRetain(image);
  reinterpret_cast<void (*)(id, SEL)>(objc_msgSend)(pool, sel_registerName("drain"));
  return image;
}
CGImageRef PreviewImage(CFURLRef url, int size, bool directory) {
  if (!directory) {
    auto source = CGImageSourceCreateWithURL(url, nullptr);
    if (source) {
      auto pixels = CFNumberCreate(nullptr, kCFNumberIntType, &size);
      const void* keys[] = {kCGImageSourceCreateThumbnailFromImageIfAbsent,
                            kCGImageSourceCreateThumbnailWithTransform, kCGImageSourceThumbnailMaxPixelSize};
      const void* values[] = {kCFBooleanTrue, kCFBooleanTrue, pixels};
      auto options = CFDictionaryCreate(nullptr, keys, values, 3, &kCFTypeDictionaryKeyCallBacks,
                                        &kCFTypeDictionaryValueCallBacks);
      auto image = CGImageSourceCreateThumbnailAtIndex(source, 0, options);
      CFRelease(options);
      CFRelease(pixels);
      CFRelease(source);
      if (image) return image;
    }
    using CreatePreview = CGImageRef (*)(CFAllocatorRef, CFURLRef, CGSize, CFDictionaryRef);
    static const auto create = [] {
      auto framework = dlopen("/System/Library/Frameworks/QuickLook.framework/QuickLook", RTLD_LAZY | RTLD_LOCAL);
      return framework ? reinterpret_cast<CreatePreview>(dlsym(framework, "QLThumbnailImageCreate")) : nullptr;
    }();
    if (create) {
      if (auto image = create(nullptr, url, CGSizeMake(size, size), nullptr)) return image;
    }
  }
  return WorkspaceIcon(url, size);
}
// Icons can be Retina representations. Constrain every source to the same
// pixel budget. JPEG has no alpha, so that form is composited onto white.
std::string EncodePreview(CGImageRef image, int size, bool transparent) {
  const auto width = CGImageGetWidth(image), height = CGImageGetHeight(image);
  auto space = CGColorSpaceCreateDeviceRGB();
  auto context = CGBitmapContextCreate(nullptr, size, size, 8, 0, space,
      transparent ? kCGImageAlphaPremultipliedLast : kCGImageAlphaNoneSkipLast);
  CGColorSpaceRelease(space);
  if (!context || !width || !height) {
    if (context) CGContextRelease(context);
    return {};
  }
  const auto scale = static_cast<CGFloat>(size) / static_cast<CGFloat>(std::max(width, height));
  const auto w = static_cast<CGFloat>(width) * scale, h = static_cast<CGFloat>(height) * scale;
  if (transparent) {
    CGContextClearRect(context, CGRectMake(0, 0, size, size));
  } else {
    CGContextSetRGBFillColor(context, 1, 1, 1, 1);
    CGContextFillRect(context, CGRectMake(0, 0, size, size));
  }
  CGContextDrawImage(context, CGRectMake((size - w) / 2, (size - h) / 2, w, h), image);
  auto preview = CGBitmapContextCreateImage(context);
  CGContextRelease(context);
  if (!preview) return {};
  auto data = CFDataCreateMutable(nullptr, 0);
  auto dest = CGImageDestinationCreateWithData(
      data, transparent ? CFSTR("public.png") : CFSTR("public.jpeg"), 1, nullptr);
  std::string result;
  if (dest) {
    CGImageDestinationAddImage(dest, preview, nullptr);
    if (CGImageDestinationFinalize(dest) && CFDataGetLength(data) <= static_cast<CFIndex>(kThumbnailBytes)) {
      // CFData is toll-free bridged to NSData. Copy the base64 string before
      // draining this worker thread's temporary Cocoa objects.
      using Message = id (*)(id, SEL);
      auto send = reinterpret_cast<Message>(objc_msgSend);
      id pool = send(reinterpret_cast<id>(objc_getClass("NSAutoreleasePool")), sel_registerName("new"));
      auto encoded = reinterpret_cast<id (*)(id, SEL, unsigned long)>(objc_msgSend)(
          reinterpret_cast<id>(data), sel_registerName("base64EncodedStringWithOptions:"), 0);
      if (encoded) result = reinterpret_cast<const char* (*)(id, SEL)>(objc_msgSend)(encoded, sel_registerName("UTF8String"));
      reinterpret_cast<void (*)(id, SEL)>(objc_msgSend)(pool, sel_registerName("drain"));
    }
    CFRelease(dest);
  }
  CFRelease(data);
  CGImageRelease(preview);
  return result;
}
Preview Thumbnail(const fs::path& path, int size) {
  std::error_code ec;
  const bool directory = fs::is_directory(path, ec);
  const auto& bytes = path.native();
  auto url = CFURLCreateFromFileSystemRepresentation(nullptr, reinterpret_cast<const UInt8*>(bytes.data()),
                                                     static_cast<CFIndex>(bytes.size()), directory);
  if (!url) return {};
  auto image = PreviewImage(url, size, directory);
  CFRelease(url);
  if (!image) return {};
  const auto info = CGImageGetAlphaInfo(image);
  Preview preview;
  if (info != kCGImageAlphaNone && info != kCGImageAlphaNoneSkipFirst && info != kCGImageAlphaNoneSkipLast) {
    preview = {EncodePreview(image, size, true), "image/png"};
  }
  // A detailed picture that only declares an alpha channel still fits as JPEG.
  if (preview.data.empty()) preview = {EncodePreview(image, size, false), "image/jpeg"};
  CGImageRelease(image);
  if (preview.data.empty()) return {};
  return preview;
}
#else
Preview Thumbnail(const fs::path&, int) { return {}; }
#endif

std::pair<std::string, size_t> ParseCursor(const std::string& cursor) {
  const auto split = cursor.find(':');
  if (cursor.size() > 64 || split == std::string::npos || !split)
    throw std::runtime_error("invalid_listing");
  size_t offset = 0;
  const auto end = cursor.data() + cursor.size();
  const auto parsed = std::from_chars(cursor.data() + split + 1, end, offset);
  if (parsed.ec != std::errc{} || parsed.ptr != end)
    throw std::runtime_error("invalid_listing");
  return {cursor.substr(0, split), offset};
}
Json Page(const Json& listing, size_t offset, const std::string& snapshot) {
  const auto& entries = listing.at("entries");
  if (offset > entries.size()) throw std::runtime_error("invalid_listing");
  Json page{{"ok", true}, {"path", listing.at("path")}, {"parent", listing.at("parent")},
      {"entries", Json::array()}, {"offset", offset}, {"total", entries.size()}};
  size_t next = offset, bytes = 0;
  while (next < entries.size() && next - offset < kPageEntries) {
    const auto entry_bytes = entries[next].dump(-1, ' ', false, Json::error_handler_t::replace).size() + 1;
    if (entry_bytes > kPageBytes) throw std::runtime_error("invalid_listing");
    if (bytes + entry_bytes > kPageBytes) break;
    page["entries"].push_back(entries[next++]);
    bytes += entry_bytes;
  }
  page["truncated"] = next < entries.size();
  page["next"] = next < entries.size() && !snapshot.empty()
      ? snapshot + ":" + std::to_string(next) : "";
  return page;
}
std::string Text(const Json& value, const char* key) {
  const auto& field = value.at(key);
  if (!field.is_string()) throw std::runtime_error("invalid_request");
  auto text = field.get<std::string>();
  if (text.size() > 4096 || text.find('\0') != std::string::npos)
    throw std::runtime_error("invalid_path");
  return text;
}
fs::path ExistingDirectory(const std::string& path) {
  if (path.empty()) throw std::runtime_error("invalid_path");
  auto input = PathFromUtf8(path);
  if (!input.is_absolute()) throw std::runtime_error("invalid_path");
  std::error_code ec;
  auto result = fs::canonical(input, ec);
  if (ec || !fs::is_directory(result, ec)) throw std::runtime_error("directory_unavailable");
  return result;
}
fs::path Destination(const fs::path& root, std::string relative,
                     bool windows_sender, const std::function<bool()>& allowed) {
  // A backslash is a legal filename character on POSIX. Interpret it as a
  // separator only for a known Windows peer, before validating components.
  if (windows_sender) {
    std::replace(relative.begin(), relative.end(), '\\', '/');
    if (relative.find(':') != std::string::npos) throw std::runtime_error("invalid_path");
  }
  const auto path = PathFromUtf8(relative);
  if (path.has_root_path()) throw std::runtime_error("invalid_path");
  for (const auto& component : path) {
    if (component == "." || component == ".." || component.has_root_path())
      throw std::runtime_error("invalid_path");
  }
  auto result = root;
  for (const auto& component : path) {
    result /= component;
    std::error_code ec;
    // Do not follow links within a transferred folder hierarchy.
    if (fs::is_symlink(fs::symlink_status(result, ec))) throw std::runtime_error("symbolic_link");
    if (!allowed()) throw std::runtime_error("disconnected");
    ec.clear();
    fs::create_directory(result, ec);
    if (ec && ec != std::errc::file_exists) throw std::runtime_error("directory_not_writable");
    if (!fs::is_directory(result)) throw std::runtime_error("directory_not_writable");
  }
  return result;
}
Json CreateFolder(const std::string& path, const std::string& name) {
  if (name.empty() || name == "." || name == ".." || name.size() > 255 ||
      name.find('/') != std::string::npos ||
      name.find('\\') != std::string::npos ||
      name.find('\0') != std::string::npos) {
    return Failure("invalid_name");
  }
  try {
    const auto root = path.empty() ? Home() : ExistingDirectory(path);
    const auto target = root / PathFromUtf8(name);
    std::error_code ec;
    if (fs::exists(fs::symlink_status(target, ec))) {
      return Failure("already_exists");
    }
    ec.clear();
    if (!fs::create_directory(target, ec) || ec) {
      return Failure("directory_not_writable");
    }
    return {{"ok", true}, {"op", "mkdir"}, {"path", Utf8(target)},
            {"parent", Utf8(root)}, {"name", name}};
  } catch (const std::exception& error) {
    return Failure(error.what());
  }
}
}

FileBrowser::FileBrowser(Send send, Enqueue enqueue, Reserve reserve, Cancel cancel,
                         Allow allow, Pause pause)
    : send_(std::move(send)), enqueue_(std::move(enqueue)), reserve_(std::move(reserve)),
      cancel_(std::move(cancel)), allow_(std::move(allow)), pause_(std::move(pause)), worker_([this] { Run(); }) {}
FileBrowser::~FileBrowser() { Stop(); }
void FileBrowser::Stop() {
  { std::lock_guard lock(mutex_); stopping_ = true; jobs_.clear(); previews_.clear();
    for (const auto& [_, listing] : listings_) listing->cancelled = true;
    listings_.clear();
  }
  wake_.notify_all();
  preview_wake_.notify_all();
  if (worker_.joinable()) worker_.join();
  for (auto& thread : preview_workers_) if (thread.joinable()) thread.join();
}
void FileBrowser::Post(const std::string& peer, std::function<void()> work) {
  std::lock_guard lock(mutex_);
  if (stopping_ || jobs_.size() >= 512) return;
  const auto generation = generations_[peer];
  jobs_.push_back([this, peer, generation, work = std::move(work)] {
    { std::lock_guard lock(mutex_);
      if (stopping_ || generations_[peer] != generation) return;
    }
    active_peer_ = peer; active_generation_ = generation;
    work();
  });
  wake_.notify_one();
}
void FileBrowser::Run() {
  for (;;) {
    std::function<void()> work;
    {
      std::unique_lock lock(mutex_);
      wake_.wait_for(lock, std::chrono::milliseconds(250), [this] { return stopping_ || !jobs_.empty(); });
      if (stopping_) return;
      if (!jobs_.empty()) { work = std::move(jobs_.front()); jobs_.pop_front(); }
    }
    try { if (work) work(); } catch (...) { /* Invalid peer data cannot kill the worker. */ }
    EraseMatching(directory_snapshots_, [](const auto& entry) {
      return Clock::now() >= entry.second.expires;
    });
    for (auto it = pending_.begin(); it != pending_.end();) {
      if (Clock::now() < it->second.deadline) { ++it; continue; }
      auto pending = std::move(it->second); it = pending_.erase(it);
      if (Current(pending.peer, pending.generation)) {
        active_peer_ = pending.peer; active_generation_ = pending.generation;
        pending.complete(Failure("timeout"));
      }
    }
  }
}
bool FileBrowser::Current(const std::string& peer, uint64_t generation) {
  std::lock_guard lock(mutex_);
  return !stopping_ && generations_[peer] == generation;
}
void FileBrowser::Report(const std::string& peer, Json result, bool notify_peer,
                         const std::string& transfer_id) {
  if (!transfer_id.empty()) result["transfer_id"] = transfer_id;
  if (!Current(peer, active_generation_)) return;
  Publish(peer, 0, result);
  if (notify_peer) {
    result["op"] = "notice"; result["id"] = next_id_++;
    SendFrame(peer, std::move(result));
  }
}
bool FileBrowser::SendFrame(const std::string& peer, Json message) {
  { std::lock_guard lock(mutex_);
    if (stopping_ || (peer == active_peer_ && generations_[peer] != active_generation_)) return false;
  }
  message["type"] = "file_browser"; message["version"] = 1;
  return send_(peer, message);
}
void FileBrowser::Publish(const std::string& peer, uint32_t id, Json result) {
  std::lock_guard lock(mutex_);
  if (stopping_ || active_peer_ != peer || generations_[peer] != active_generation_) return;
  auto& events = events_[peer];
  if (id) {
    for (auto& event : events) {
      if (event.id == id && event.result.is_object() && event.result.value("loading", Json{}) == true) {
        event.result = std::move(result);
        return;
      }
    }
  }
  if (events.size() < 512) events.push_back({id, std::move(result)});
}
std::vector<FileBrowser::Event> FileBrowser::TakeEvents(const std::string& peer, uint32_t exclude) {
  std::lock_guard lock(mutex_);
  std::vector<Event> result;
  auto& queue = events_[peer];
  result.swap(queue);
  if (exclude) {
    const auto item = std::find_if(result.begin(), result.end(),
        [exclude](const Event& event) { return event.id == exclude; });
    if (item != result.end()) {
      queue.push_back(std::move(*item));
      result.erase(item);
    }
  }
  return result;
}
FileBrowser::Json FileBrowser::TakeResult(const std::string& peer, uint32_t request) {
  std::lock_guard lock(mutex_);
  auto it = events_.find(peer);
  if (!request || it == events_.end()) return {};
  auto& queue = it->second;
  auto item = std::find_if(queue.begin(), queue.end(), [request](const Event& event) {
    return event.id == request && (!event.result.is_object() || event.result.value("loading", Json{}) != true);
  });
  if (item == queue.end()) return {};
  auto result = std::move(item->result);
  queue.erase(item);
  return result;
}
uint64_t FileBrowser::Generation(const std::string& peer) {
  std::lock_guard lock(mutex_);
  const auto found = generations_.find(peer);
  return found == generations_.end() ? 0 : found->second;
}
void FileBrowser::Disconnect(const std::string& peer) {
  {
    std::lock_guard lock(mutex_);
    ++generations_[peer]; events_.erase(peer);
    EraseMatching(listings_, [&](auto& entry) {
      if (entry.second->peer != peer) return false;
      entry.second->cancelled = true;
      return true;
    });
  }
  Post(peer, [this, peer] {
    EraseMatching(pending_, [&](const auto& entry) { return entry.second.peer == peer; });
    EraseMatching(directory_snapshots_, [&](const auto& entry) { return entry.first.first == peer; });
    Publish(peer, 0, Failure("disconnected"));
  });
}
void FileBrowser::Request(const std::string& peer, Json message,
                          std::function<void(const Json&)> complete) {
  if (pending_.size() >= 256) { complete(Failure("busy")); return; }
  const auto id = next_id_++;
  message["id"] = id;
  pending_.emplace(id, Pending{peer, active_generation_, Clock::now() + std::chrono::seconds(12), std::move(complete)});
  if (!SendFrame(peer, std::move(message))) {
    auto done = std::move(pending_.at(id).complete); pending_.erase(id);
    done(Failure("disconnected"));
  }
}
uint32_t FileBrowser::List(const std::string& peer, const std::string& path, bool local) {
  const auto id = next_id_++;
  auto listing = std::make_shared<Listing>();
  listing->id = id; listing->peer = peer; listing->path = path;
  {
    std::lock_guard lock(mutex_);
    listing->generation = generations_[peer];
    listings_[id] = listing;
  }
  Post(peer, [this, listing, local] {
    if (listing->cancelled) return;
    if (!local) {
      ListPage(listing);
      return;
    }
    auto result = Directory(listing->path, [listing] { return listing->cancelled.load(); });
    // Both navigation menus use the viewer's system icon. Keep this metadata
    // off the wire and resolve it on the existing filesystem worker.
    if (listing->path == "@roots" && !listing->cancelled && result.value("ok", false)) {
#ifdef _WIN32
      ShellApartment apartment;
      result["computer_icon_b64"] = Thumbnail({}, 48, true).data;
#elif defined(__APPLE__) && TARGET_OS_OSX
      // NSWorkspace resolves the startup volume even when the user renames it.
      result["computer_icon_b64"] = Thumbnail("/", 64).data;
#endif
    }
    FinishList(listing, std::move(result));
  });
  return id;
}
void FileBrowser::CancelList(const std::string& peer, uint32_t id) {
  std::lock_guard lock(mutex_);
  const auto found = listings_.find(id);
  if (found != listings_.end() && found->second->peer == peer) {
    found->second->cancelled = true;
    listings_.erase(found);
  }
  if (const auto events = events_.find(peer); events != events_.end()) {
    auto& queue = events->second;
    queue.erase(std::remove_if(queue.begin(), queue.end(),
        [id](const auto& event) { return event.id == id; }), queue.end());
  }
}
uint32_t FileBrowser::Thumbnails(const std::string& peer, const std::vector<std::string>& paths,
                                 int size, bool local) {
  const auto id = next_id_++;
  if (paths.empty() || paths.size() > kThumbnailBatch || size < 16 || size > 128 ||
      std::any_of(paths.begin(), paths.end(), [](const auto& path) {
        return path.empty() || path.size() > 4096 || path.find('\0') != std::string::npos;
      })) {
    Post(peer, [this, peer, id] { Publish(peer, id, Failure("invalid_request")); });
    return id;
  }
  Post(peer, [this, peer, id, paths, size, local] {
    Json request{{"op", "thumbnail"}, {"paths", paths}, {"size", size}};
    if (local) {
      QueueThumbnails(peer, id, std::move(request), true);
    } else {
      auto batch = std::make_shared<ThumbnailBatch>();
      batch->id = id;
      batch->peer = peer;
      batch->request = std::move(request);
      RequestThumbnails(batch);
    }
  });
  return id;
}
void FileBrowser::RequestThumbnails(const std::shared_ptr<ThumbnailBatch>& batch) {
  // The two filesystems may have different path syntax. Only the serving
  // side interprets absolute paths. Each round trip uses its own wire ID.
  if (batch->request.dump().size() > kPageBytes) {
    Publish(batch->peer, batch->id, Failure("invalid_request"));
    return;
  }
  Request(batch->peer, batch->request, [this, batch](const Json& reply) {
    if (!reply.value("ok", false)) {
      Publish(batch->peer, batch->id, reply);
      return;
    }
    auto& paths = batch->request.at("paths").get_ref<Json::array_t&>();
    const auto it = reply.find("items");
    if (it == reply.end() || !it->is_array() || it->empty() || it->size() > paths.size()) {
      Publish(batch->peer, batch->id, Failure("invalid_thumbnail"));
      return;
    }
    size_t index = 0;
    for (const auto& row : *it) {
      if (!row.is_object() || !row.contains("path") || row["path"] != paths[index++] ||
          !row.contains("data_b64") || !row["data_b64"].is_string() ||
          row["data_b64"].get_ref<const std::string&>().size() > kThumbnailBytes * 4 / 3 ||
          !row.contains("mime") || (row["mime"] != "image/jpeg" && row["mime"] != "image/png" && row["mime"] != "")) {
        Publish(batch->peer, batch->id, Failure("invalid_thumbnail"));
        return;
      }
      batch->items.push_back(row);
    }
    if (index == paths.size()) {
      Json result{{"ok", true}, {"op", "thumbnail"}, {"truncated", false}};
      result["items"] = std::move(batch->items);
      Publish(batch->peer, batch->id, std::move(result));
      return;
    }
    paths.erase(paths.begin(), paths.begin() + static_cast<Json::array_t::difference_type>(index));
    RequestThumbnails(batch);
  });
}
void FileBrowser::RunPreviews() {
  for (;;) {
    std::function<void()> work;
    {
      std::unique_lock lock(mutex_);
      preview_wake_.wait(lock, [this] { return stopping_ || !previews_.empty(); });
      if (stopping_) return;
      work = std::move(previews_.front());
      previews_.pop_front();
    }
    work();
  }
}

void FileBrowser::QueueThumbnails(const std::string& peer, uint32_t id, Json message, bool local) {
  // Only the browser thread issues replies or changes protocol state. Check
  // the original generation both while rendering and when handing back work.
  const auto generation = active_generation_;
  auto finish = [this, peer, generation, id, local](Json result) {
    if (generation != active_generation_ || !Current(peer, generation)) return;
    if (local) {
      result["op"] = "thumbnail";
      Publish(peer, id, std::move(result));
    } else if (!allow_ || allow_(peer, generation)) {
      result["op"] = "reply";
      result["id"] = id;
      SendFrame(peer, std::move(result));
    }
  };
  std::unique_lock lock(mutex_);
  if (stopping_ || generations_[peer] != generation) return;
  if (previews_.size() >= 32) {
    lock.unlock();
    finish(Failure("busy"));
    return;
  }
  if (preview_workers_.size() < 2)
    preview_workers_.emplace_back([this] { RunPreviews(); });
  previews_.push_back([this, peer, generation, message = std::move(message), local, finish] {
    if (!Current(peer, generation)) return;
    Json result;
    try {
      result = RenderThumbnails(peer, message, local, generation);
    } catch (...) {
      result = Failure("invalid_thumbnail");
    }
    Post(peer, [finish, result = std::move(result)]() mutable { finish(std::move(result)); });
  });
  preview_wake_.notify_one();
}

FileBrowser::Json FileBrowser::RenderThumbnails(const std::string& peer, const Json& message,
                                                bool local, uint64_t generation) {
  const auto& paths = message.at("paths");
  const auto requested_size = message.value("size", Json(96));
  if (!paths.is_array() || paths.empty() || paths.size() > kThumbnailBatch ||
      !requested_size.is_number_integer() || requested_size < 16 || requested_size > 128)
    return Failure("invalid_request");
  const int size = requested_size.get<int>();
#ifdef _WIN32
  ShellApartment apartment;
#endif
  Json items = Json::array();
  size_t bytes = 0;
  for (const auto& value : paths) {
    if (!Current(peer, generation) || (!local && allow_ && !allow_(peer, generation))) return Failure("disconnected");
    if (!value.is_string()) return Failure("invalid_path");
    const auto& text = value.get_ref<const std::string&>();
    if (text.empty() || text.size() > 4096 || text.find('\0') != std::string::npos) return Failure("invalid_path");
    const auto path = PathFromUtf8(text);
    if (!path.is_absolute()) return Failure("invalid_path");
    std::error_code ec;
    const auto status = fs::symlink_status(path, ec);
    bool previewable =
        !ec && (fs::is_regular_file(status) || fs::is_directory(status));
    if (!previewable) {
      // MSVC STL reports Windows NTFS junctions and some known/drive folders
      // as file_type::junction rather than symlink/directory. Fall back to
      // fs::status (and absolute drive roots) so their shell icons still load.
      ec.clear();
      const auto target = fs::status(path, ec);
      previewable =
          !ec && (fs::is_regular_file(target) || fs::is_directory(target));
    }
    Preview preview;
    if (previewable) preview = Thumbnail(path, size);
    auto& data = preview.data;
    Json row{{"path", text}, {"data_b64", ""}, {"mime", preview.mime}};
    if (!local) {
      const auto encoded = row.dump().size() + 1 + data.size();
      if (bytes + encoded > kPageBytes) {
        if (items.empty()) return Failure("invalid_path");
        break;
      }
      bytes += encoded;
    }
    row["data_b64"] = std::move(data);
    items.push_back(std::move(row));
  }
  Json result{{"ok", true}, {"truncated", items.size() < paths.size()}};
  result["items"] = std::move(items);
  return result;
}
uint32_t FileBrowser::MakeDirectory(const std::string& peer, const std::string& path,
                                    const std::string& name, bool local) {
  const auto id = next_id_++;
  Post(peer, [this, peer, path, name, local, id] {
    if (local) {
      Publish(peer, id, CreateFolder(path, name));
      return;
    }
    Request(peer, {{"op", "mkdir"}, {"path", path}, {"name", name}},
            [this, peer, id](Json result) {
              if (!result.contains("op")) result["op"] = "mkdir";
              Publish(peer, id, std::move(result));
            });
  });
  return id;
}
void FileBrowser::FinishList(const std::shared_ptr<Listing>& listing, Json result) {
  std::lock_guard lock(mutex_);
  if (listing->cancelled || stopping_ || generations_[listing->peer] != listing->generation) return;
  listings_.erase(listing->id);
  auto& events = events_[listing->peer];
  events.erase(std::remove_if(events.begin(), events.end(),
      [&](const auto& event) { return event.id == listing->id; }), events.end());
  if (events.size() < 512) events.push_back({listing->id, std::move(result)});
}
void FileBrowser::ReleaseList(const std::string& peer, const std::string& cursor) {
  if (!cursor.empty()) Request(peer, {{"op", "list_cancel"}, {"cursor", cursor}}, [](const Json&) {});
}
void FileBrowser::ListPage(const std::shared_ptr<Listing>& listing) {
  if (listing->cancelled) { ReleaseList(listing->peer, listing->cursor); return; }
  Json request{{"op", "list"}, {"path", listing->path}, {"pagination", 1}};
  if (!listing->cursor.empty()) request["cursor"] = listing->cursor;
  Request(listing->peer, std::move(request), [this, listing](const Json& page) {
    std::string next;
    try {
      next = page.value("next", std::string{});
      if (listing->cancelled) { ReleaseList(listing->peer, next.empty() ? listing->cursor : next); return; }
      if (!page.value("ok", false)) {
        ReleaseList(listing->peer, listing->cursor);
        FinishList(listing, page); return;
      }
      const auto& entries = page.at("entries");
      if (!entries.is_array() || entries.size() > 2000 || next.size() > 64)
        throw std::runtime_error("invalid_listing");
      if ((page.contains("offset") && !page["offset"].is_number_unsigned()) ||
          (page.contains("total") && !page["total"].is_number_unsigned()) ||
          (!next.empty() && !page.value("truncated", false)))
        throw std::runtime_error("invalid_listing");
      if (page.value("truncated", false) && next.empty())
        throw std::runtime_error("pagination_unsupported");
      const bool first = listing->result.is_null();
      const size_t offset = first ? 0 : listing->result.at("entries").size();
      if (page.value("offset", offset) != offset ||
          (!first && (page.at("path") != listing->result.at("path") ||
                      page.at("parent") != listing->result.at("parent") ||
                      page.at("total") != listing->result.at("total"))))
        throw std::runtime_error("invalid_listing");
      const size_t total = page.value("total", entries.size());
      if (total < offset || entries.size() > total - offset ||
          (next.empty() ? offset + entries.size() != total : entries.empty() || offset + entries.size() >= total))
        throw std::runtime_error("invalid_listing");
      if (!next.empty() && ParseCursor(next).second != offset + entries.size())
        throw std::runtime_error("invalid_listing");
      if (first) {
        listing->result = {{"ok", true}, {"path", page.at("path")}, {"parent", page.at("parent")},
            {"entries", Json::array()}, {"total", total}, {"truncated", false}};
      }
      auto& all = listing->result["entries"].get_ref<Json::array_t&>();
      all.insert(all.end(), entries.begin(), entries.end());
      if (next.empty()) { FinishList(listing, std::move(listing->result)); return; }
      listing->cursor = next;
      // Send a bounded first screen while subsequent pages are in flight.
      // The final validated snapshot replaces it atomically.
      if (first) Publish(listing->peer, listing->id, {{"ok", true}, {"loading", true},
          {"path", page.at("path")}, {"parent", page.at("parent")}, {"entries", entries},
          {"loaded", all.size()}, {"total", total}});
      // Yield between pages so newer navigation and transfer work can run.
      Post(listing->peer, [this, listing] { ListPage(listing); });
    } catch (const std::exception& error) {
      ReleaseList(listing->peer, next.empty() ? listing->cursor : next);
      FinishList(listing, Failure(std::string(error.what()) == "pagination_unsupported"
          ? "pagination_unsupported" : "invalid_listing"));
    }
  });
}
void FileBrowser::Copy(const std::string& peer, const std::vector<std::string>& paths,
                       const std::string& destination, bool download) {
  Post(peer, [this, peer, paths, destination, download] {
    if (download) Request(peer, {{"op", "copy"}, {"paths", paths}, {"destination", destination}},
        [this, peer](const Json& result) { Publish(peer, 0, result); });
    else Upload(peer, paths, destination);
  });
}
void FileBrowser::PauseTransfer(const std::string& peer, uint32_t id, bool paused,
                                std::function<void()> accepted) {
  Post(peer, [this, peer, id, paused, accepted = std::move(accepted)] {
    Request(peer, {{"op", paused ? "pause" : "resume"}, {"file_id", id}},
        [this, peer, accepted](const Json& result) {
          if (result.value("ok", false)) accepted();
          else Publish(peer, 0, result);
        });
  });
}
void FileBrowser::CancelTransfer(const std::string& peer, uint32_t id, uint32_t local_id) {
  Post(peer, [this, peer, id, local_id] {
    Request(peer, {{"op", "cancel"}, {"file_id", id}}, [this, peer, local_id](Json result) {
      result["cancel_id"] = local_id;
      Publish(peer, 0, std::move(result));
    });
  });
}
void FileBrowser::Handle(const std::string& peer, Json message, bool windows_sender) {
  Post(peer, [this, peer, windows_sender, message = std::move(message)] {
    if (allow_ && !allow_(peer, active_generation_)) return;
    try {
      if (message.at("version") != 1 || !message.at("id").is_number_unsigned()) return;
      const auto wide_id = message.at("id").get<uint64_t>();
      if (!wide_id || wide_id > UINT32_MAX) return;
      const auto id = static_cast<uint32_t>(wide_id);
      if (message.value("op", "") == "notice") {
        if (message.at("ok").is_boolean()) Publish(peer, 0, message);
        return;
      }
      if (message.value("op", "") == "reply") {
        const auto it = pending_.find(id);
        if (it == pending_.end() || it->second.peer != peer || !message.at("ok").is_boolean()) return;
        const auto generation = it->second.generation;
        auto done = std::move(it->second.complete); pending_.erase(it);
        if (!Current(peer, generation)) return;
        active_generation_ = generation;
        done(message);
      } else Serve(peer, message, windows_sender);
    } catch (...) { }
  });
}

FileBrowser::Json FileBrowser::Directory(const std::string& value, const std::function<bool()>& cancelled) {
  try {
    if (value == "@quick_access") return QuickAccess(cancelled);
    Json entries = Json::array();
    if (value == "@roots") {
#ifdef _WIN32
      // Stat'ing every drive can block on disconnected network shares.
      const DWORD drives = GetLogicalDrives();
      for (char drive = 'A'; drive <= 'Z'; ++drive) {
        if (!(drives & (1u << (drive - 'A')))) continue;
        const std::string root = std::string(1, drive) + ":\\";
        entries.push_back({{"name", root}, {"path", root}, {"directory", true}, {"size", 0}, {"modified", ""}, {"link", false}});
      }
#else
      entries.push_back({{"name", "/"}, {"path", "/"}, {"directory", true}, {"size", 0}, {"modified", ""}, {"link", false}});
#endif
      return {{"ok", true}, {"path", value}, {"parent", ""}, {"entries", entries}, {"truncated", false}};
    }
    auto path = ExistingDirectory(value.empty() ? Utf8(Home()) : value);
    std::error_code ec;
    fs::directory_iterator it(path, ec), end;
    if (ec) return Failure("directory_unavailable");
    struct Row { bool directory; std::string folded; Json entry; };
    std::vector<Row> rows;
    // Reuse one clock offset for every entry so equal timestamps stay equal.
    const auto file_now = fs::file_time_type::clock::now();
    const auto system_now = std::chrono::system_clock::now();
    for (; it != end; it.increment(ec)) {
      if (cancelled && cancelled()) return Failure("cancelled");
      if (ec) return Failure("directory_unavailable");
      const auto name = Utf8(it->path().filename());
      if (name.rfind(".crossdesk-", 0) == 0) continue;
      std::error_code error;
      const auto status = it->symlink_status(error);
      if (error) continue;
      const bool link = fs::is_symlink(status);
      const bool directory = it->is_directory(error);
      if (!directory && !link && !fs::is_regular_file(status)) continue;
      uint64_t size = 0;
      if (!directory && !link) { size = it->file_size(error); if (error) size = 0; }
      std::string modified;
      Json modified_ms = nullptr;
      const auto time = it->last_write_time(error);
      if (!error) {
        const auto system_time = SystemTime(time, file_now, system_now);
        modified_ms = std::chrono::duration_cast<std::chrono::milliseconds>(system_time.time_since_epoch()).count();
        const auto stamp = std::chrono::system_clock::to_time_t(system_time);
        std::tm tm{};
#ifdef _WIN32
        localtime_s(&tm, &stamp);
#else
        localtime_r(&stamp, &tm);
#endif
        char buffer[32]; std::strftime(buffer, sizeof(buffer), "%Y-%m-%d %H:%M:%S", &tm);
        modified = buffer;
      }
      Json entry{{"name", name}, {"directory", directory}, {"size", size}, {"modified", modified},
          {"modified_ms", modified_ms}, {"link", link}};
      auto folded = name;
      std::transform(folded.begin(), folded.end(), folded.begin(),
                     [](unsigned char c) { return std::tolower(c); });
      rows.push_back({directory, std::move(folded), std::move(entry)});
    }
    if (ec) return Failure("directory_unavailable");
    std::sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) {
      if (a.directory != b.directory) return a.directory;
      return a.folded == b.folded ? a.entry.at("name") < b.entry.at("name") : a.folded < b.folded;
    });
    auto& out = entries.get_ref<Json::array_t&>();
    out.reserve(rows.size());
    for (auto& row : rows) out.push_back(std::move(row.entry));
    return {{"ok", true}, {"path", Utf8(path)}, {"parent", Utf8(path.parent_path())},
            {"entries", std::move(entries)}, {"truncated", false}};
  } catch (...) { return Failure("directory_unavailable"); }
}

FileBrowser::Json FileBrowser::DirectoryPage(const std::string& peer, const Json& message) {
  const auto now = Clock::now();
  const auto cursor = message.value("cursor", std::string{});
  if (!cursor.empty()) {
    const auto [token, offset] = ParseCursor(cursor);
    const auto found = directory_snapshots_.find({peer, token});
    if (found == directory_snapshots_.end() || found->second.generation != active_generation_ ||
        now >= found->second.expires) return Failure("listing_expired");
    auto page = Page(found->second.listing, offset, token);
    if (page.at("next") == "") directory_snapshots_.erase(found);
    else found->second.expires = now + std::chrono::seconds(30);
    return page;
  }
  const auto generation = active_generation_;
  // Checking a host grant can query the active Windows desktop. Bound
  // revocation latency without doing a desktop query for every file.
  size_t visited = 0;
  auto listing = Directory(Text(message, "path"), [this, &peer, generation, &visited] {
    return !Current(peer, generation) ||
           (visited++ % 64 == 0 && allow_ && !allow_(peer, generation));
  });
  if (allow_ && !allow_(peer, generation)) return Failure("disconnected");
  if (!listing.value("ok", false)) return listing;
  const bool paginated = message.value("pagination", Json{}) == 1;
  const auto token = paginated ? std::to_string(next_snapshot_++) : "";
  auto page = Page(listing, 0, token);
  if (paginated && page.at("next") != "") {
    const auto snapshots = std::count_if(directory_snapshots_.begin(), directory_snapshots_.end(),
        [&](const auto& entry) { return entry.first.first == peer; });
    if (snapshots >= 16) return Failure("busy");
    directory_snapshots_.emplace(std::make_pair(peer, token),
        DirectorySnapshot{std::move(listing), active_generation_, Clock::now() + std::chrono::seconds(30)});
  }
  return page;
}

void FileBrowser::Serve(const std::string& peer, const Json& message, bool windows_sender) {
  Json result;
  try {
    const auto op = Text(message, "op");
    if (op == "list") result = DirectoryPage(peer, message);
    else if (op == "thumbnail") {
      QueueThumbnails(peer, message.at("id").get<uint32_t>(), message, false);
      return;
    }
    else if (op == "mkdir") result = CreateFolder(Text(message, "path"), Text(message, "name"));
    else if (op == "list_cancel") {
      const auto [token, _] = ParseCursor(Text(message, "cursor"));
      directory_snapshots_.erase({peer, token});
      result = {{"ok", true}};
    }
    else if (op == "prepare") {
      auto root = ExistingDirectory(Text(message, "destination"));
      const auto& items = message.at("items");
      const auto allowed = [this, &peer] {
        return Current(peer, active_generation_) && (!allow_ || allow_(peer, active_generation_));
      };
      if (!items.is_array() || items.empty() || items.size() > 64) throw std::runtime_error("invalid_request");
      for (const auto& item : items) {
        if (!allowed()) return;
        if (!item.at("file_id").is_number_unsigned()) throw std::runtime_error("invalid_request");
        const auto id = item.at("file_id").get<uint64_t>();
        if (id > UINT32_MAX) throw std::runtime_error("invalid_request");
        auto dir = Destination(root, Text(item, "directory"), windows_sender, allowed);
        if (id && !reserve_(peer, static_cast<uint32_t>(id), dir)) throw std::runtime_error("directory_not_writable");
      }
      result = {{"ok", true}};
    } else if (op == "cancel" || op == "pause" || op == "resume") {
      const auto& id = message.at("file_id");
      if (!id.is_number_unsigned() || id.get<uint64_t>() > UINT32_MAX || !id.get<uint32_t>())
        throw std::runtime_error("invalid_request");
      if (op == "cancel") {
        if (!cancel_ || !cancel_(peer, id.get<uint32_t>())) throw std::runtime_error("already_finished");
        result = {{"ok", true}, {"message", "cancelling"}};
      } else {
        if (!pause_ || !pause_(peer, id.get<uint32_t>(), op == "pause"))
          throw std::runtime_error("already_finished");
        result = {{"ok", true}};
      }
    } else if (op == "copy") {
      const auto& paths = message.at("paths");
      if (!paths.is_array() || paths.empty() || paths.size() > 256) throw std::runtime_error("invalid_request");
      std::vector<std::string> sources;
      for (const auto& path : paths) sources.push_back(Text(Json{{"path", path}}, "path"));
      Upload(peer, sources, Text(message, "destination"), true,
             message.contains("transfer_id") ? Text(message, "transfer_id") : "");
      result = {{"ok", true}, {"message", "queued"}};
    } else throw std::runtime_error("unsupported");
  } catch (const std::exception& error) { result = Failure(error.what()); }
  if (message.contains("transfer_id") && message.value("op", "") != "thumbnail")
    result["transfer_id"] = Text(message, "transfer_id");
  result["op"] = "reply"; result["id"] = message.at("id");
  SendFrame(peer, std::move(result));
}

void FileBrowser::Upload(const std::string& peer, const std::vector<std::string>& paths,
                         const std::string& destination, bool notify_peer, const std::string& transfer_id) {
  std::vector<UploadItem> files;
  try {
    if (paths.empty() || paths.size() > 256 || destination.empty()) throw std::runtime_error("invalid_request");
    std::set<fs::path> visited;
    const auto add = [&](const fs::path& path, const fs::path& relative) {
      if (!visited.insert(path).second) return;
      if (files.size() >= 4096) throw std::runtime_error("too_many_files");
      const auto status = fs::symlink_status(path);
      if (fs::is_symlink(status)) throw std::runtime_error("symbolic_link");
      if (fs::is_directory(status)) files.push_back({0, "", WireDirectory(relative)});
      else if (fs::is_regular_file(status)) {
        std::ifstream input(path, std::ios::binary);
        if (!input) throw std::runtime_error("file_unreadable");
        files.push_back({file_transfer::Session::NextFileId(), Utf8(path), WireDirectory(relative.parent_path())});
      } else throw std::runtime_error("unsupported_file");
    };
    // Validate the entire selection before creating remote folders or sending.
    for (const auto& source : paths) {
      if (!Current(peer, active_generation_) || (allow_ && !allow_(peer, active_generation_))) return;
      auto path = PathFromUtf8(source);
      if (!path.is_absolute() || path.filename().empty()) throw std::runtime_error("invalid_path");
      add(path, path.filename());
      if (fs::is_directory(fs::symlink_status(path))) {
        for (const auto& entry : fs::recursive_directory_iterator(path)) {
          if (!Current(peer, active_generation_) || (allow_ && !allow_(peer, active_generation_))) return;
          add(entry.path(), entry.path().lexically_relative(path.parent_path()));
        }
      }
    }
    auto job = std::make_shared<UploadJob>();
    job->files = std::move(files); job->destination = destination; job->notify_peer = notify_peer;
    job->transfer_id = transfer_id;
    UploadNext(peer, job);
  } catch (const std::exception& error) {
    Publish(peer, 0, Failure(error.what()));
    throw;
  }
}

void FileBrowser::UploadNext(const std::string& peer, const std::shared_ptr<UploadJob>& job) {
  if (!Current(peer, active_generation_)) return;
  if (job->next == job->files.size()) {
    Report(peer, {{"ok", true}, {"message", "queued"}}, job->notify_peer, job->transfer_id);
    return;
  }
  const auto start = job->next;
  Json items = Json::array();
  size_t bytes = job->destination.size();
  while (job->next < job->files.size() && items.size() < 32) {
    const auto& file = job->files[job->next];
    Json item{{"file_id", file.id}, {"directory", file.directory}};
    const auto size = item.dump().size();
    if (!items.empty() && bytes + size > 44000) break;
    bytes += size; items.push_back(std::move(item)); ++job->next;
  }
  const auto end = job->next;
  // Only one preparation batch per operation is in flight. Large folder
  // copies do not exhaust pending requests or reserve thousands of paths.
  Request(peer, {{"op", "prepare"}, {"destination", job->destination}, {"items", items},
                 {"transfer_id", job->transfer_id}},
      [this, peer, job, start, end](const Json& reply) {
        if (!reply.value("ok", false)) { Report(peer, reply, job->notify_peer, job->transfer_id); return; }
        for (auto index = start; index < end; ++index) {
          if (!Current(peer, active_generation_)) return;
          const auto& file = job->files[index];
          if (file.id && !enqueue_(peer, file.path, file.id)) {
            Report(peer, Failure("file_unreadable"), job->notify_peer, job->transfer_id); return;
          }
        }
        UploadNext(peer, job);
      });
}

}  // namespace crossdesk
