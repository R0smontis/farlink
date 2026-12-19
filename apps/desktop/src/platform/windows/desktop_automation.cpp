#include "desktop_automation.h"

#include <Windows.h>
#include <UIAutomation.h>
#include <commctrl.h>
#include <commoncontrols.h>
#include <propkey.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <wincodec.h>
#include <wincrypt.h>
#include <wrl/client.h>
#include <algorithm>
#include <deque>
#include <filesystem>
#include <set>
#include <memory>
#include <stdexcept>

#ifdef _MSC_VER
#pragma comment(lib, "windowscodecs.lib")
#pragma comment(lib, "crypt32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "uuid.lib")
#endif

namespace crossdesk {
namespace {
using nlohmann::json;
using Microsoft::WRL::ComPtr;
using Bstr = std::unique_ptr<OLECHAR, decltype(&SysFreeString)>;
std::string Utf8(BSTR value) {
  if (!value) return {};
  const int length = std::min<int>(int(SysStringLen(value)), 256);
  const int size = WideCharToMultiByte(CP_UTF8, 0, value, length, nullptr, 0, nullptr, nullptr);
  std::string text(size > 0 ? size : 0, '\0');
  if (size) WideCharToMultiByte(CP_UTF8, 0, value, length, text.data(), size, nullptr, nullptr);
  SysFreeString(value);
  return DesktopText(std::move(text));
}
std::wstring Wide(const std::string& value) {
  const int size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(), int(value.size()), nullptr, 0);
  if (!size && !value.empty()) throw std::invalid_argument("INVALID_ARGUMENT");
  std::wstring text(size, L'\0');
  if (size) MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(), int(value.size()), text.data(), size);
  return text;
}
void InitializeApartment() {
  struct Apartment {
    HRESULT result = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    ~Apartment() { if (SUCCEEDED(result)) CoUninitialize(); }
  };
  static thread_local Apartment apartment;
  if (FAILED(apartment.result) && apartment.result != RPC_E_CHANGED_MODE)
    throw std::runtime_error("UI_AUTOMATION_UNAVAILABLE");
}
ComPtr<IUIAutomation> Automation() {
  InitializeApartment();
  ComPtr<IUIAutomation> automation;
  if (FAILED(CoCreateInstance(__uuidof(CUIAutomation8), nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&automation))) &&
      FAILED(CoCreateInstance(__uuidof(CUIAutomation), nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&automation))))
    throw std::runtime_error("UI_AUTOMATION_UNAVAILABLE");
  ComPtr<IUIAutomation2> timed;
  if (SUCCEEDED(automation.As(&timed))) {
    timed->put_ConnectionTimeout(200);
    timed->put_TransactionTimeout(200);
  }
  return automation;
}
json Perform(ComPtr<IUIAutomationElement> element, const std::string& operation, const std::string& value) {
  BOOL secure = TRUE;
  if (FAILED(element->get_CurrentIsPassword(&secure))) throw std::runtime_error("STALE_ELEMENT");
  if (secure) throw std::runtime_error("SECURE_ELEMENT");
  HRESULT result = E_NOTIMPL;
  if (operation == "focus" || operation == "activate") result = element->SetFocus();
  else if (operation == "press") {
    ComPtr<IUIAutomationInvokePattern> invoke;
    if (SUCCEEDED(element->GetCurrentPatternAs(UIA_InvokePatternId, IID_PPV_ARGS(&invoke)))) result = invoke->Invoke();
    else {
      ComPtr<IUIAutomationSelectionItemPattern> select;
      if (SUCCEEDED(element->GetCurrentPatternAs(UIA_SelectionItemPatternId, IID_PPV_ARGS(&select)))) result = select->Select();
      else {
        ComPtr<IUIAutomationTogglePattern> toggle;
        if (SUCCEEDED(element->GetCurrentPatternAs(UIA_TogglePatternId, IID_PPV_ARGS(&toggle)))) result = toggle->Toggle();
      }
    }
  } else if (operation == "set_value") {
    ComPtr<IUIAutomationValuePattern> pattern;
    if (SUCCEEDED(element->GetCurrentPatternAs(UIA_ValuePatternId, IID_PPV_ARGS(&pattern)))) {
      const auto text = Wide(value);
      Bstr automation_value(
          SysAllocStringLen(text.data(), static_cast<UINT>(text.size())),
          SysFreeString);
      if (!automation_value) throw std::runtime_error("UI_ACTION_FAILED");
      result = pattern->SetValue(automation_value.get());
    }
  }
  if (FAILED(result)) throw std::runtime_error(result == UIA_E_ELEMENTNOTAVAILABLE ? "STALE_ELEMENT" : "UI_ACTION_FAILED");
  return {{"accepted", true}};
}
DesktopSnapshot Tree(ComPtr<IUIAutomationElement> root, int limit, int depth) {
  auto automation = Automation();
  ComPtr<IUIAutomationTreeWalker> walker;
  if (FAILED(automation->get_ControlViewWalker(&walker))) throw std::runtime_error("UI_AUTOMATION_UNAVAILABLE");
  struct Entry { ComPtr<IUIAutomationElement> element; int depth, parent; };
  std::deque<Entry> queue{{root, 0, -1}};
  DesktopSnapshot result;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(1200);
  while (!queue.empty() && int(result.items.size()) < limit && std::chrono::steady_clock::now() < deadline) {
    auto entry = std::move(queue.front()); queue.pop_front();
    auto element = entry.element;
    BOOL secure = TRUE, enabled = FALSE;
    if (FAILED(element->get_CurrentIsPassword(&secure))) continue;
    element->get_CurrentIsEnabled(&enabled);
    BSTR name = nullptr, role = nullptr;
    element->get_CurrentName(&name);
    element->get_CurrentLocalizedControlType(&role);
    RECT bounds{};
    element->get_CurrentBoundingRectangle(&bounds);
    if (secure) { SysFreeString(name); name = nullptr; }
    json data{{"name", Utf8(name)}, {"role", Utf8(role)},
      {"secure", bool(secure)}, {"enabled", bool(enabled)}, {"parent", entry.parent},
      {"bounds", {{"x", bounds.left}, {"y", bounds.top}, {"width", bounds.right - bounds.left}, {"height", bounds.bottom - bounds.top}}}};
    if (!secure) {
      ComPtr<IUIAutomationValuePattern> pattern;
      if (SUCCEEDED(element->GetCurrentPatternAs(UIA_ValuePatternId, IID_PPV_ARGS(&pattern)))) {
        BSTR value = nullptr;
        if (SUCCEEDED(pattern->get_CurrentValue(&value))) data["value"] = Utf8(value);
      }
    }
    const int parent = int(result.items.size());
    result.items.push_back({data,
      [element](const auto& operation, const auto& value) { return Perform(element, operation, value); },
      [element](int max, int levels) { return Tree(element, max, levels); }});
    ComPtr<IUIAutomationElement> child;
    walker->GetFirstChildElement(element.Get(), &child);
    if (entry.depth >= depth) { result.truncated |= bool(child); continue; }
    while (child && int(queue.size() + result.items.size()) < limit && std::chrono::steady_clock::now() < deadline) {
      queue.push_back({child, entry.depth + 1, parent});
      ComPtr<IUIAutomationElement> next;
      walker->GetNextSiblingElement(child.Get(), &next);
      child = std::move(next);
    }
    result.truncated |= bool(child);
  }
  result.truncated |= !queue.empty();
  return result;
}
DesktopSnapshot WindowTree(HWND window, int limit, int depth) {
  ComPtr<IUIAutomationElement> root;
  if (!IsWindow(window) || FAILED(Automation()->ElementFromHandle(window, &root)) || !root)
    throw std::runtime_error("STALE_ELEMENT");
  return Tree(root, limit, depth);
}
namespace fs = std::filesystem;
constexpr wchar_t kAppsFolderPrefix[] = L"shell:AppsFolder\\";
std::string WideToUtf8(std::wstring_view value) {
  if (value.empty()) return {};
  const int size = WideCharToMultiByte(
      CP_UTF8, 0, value.data(), static_cast<int>(value.size()),
      nullptr, 0, nullptr, nullptr);
  std::string text(size > 0 ? size : 0, '\0');
  if (size > 0) {
    WideCharToMultiByte(CP_UTF8, 0, value.data(), static_cast<int>(value.size()),
                        text.data(), size, nullptr, nullptr);
  }
  return DesktopText(std::move(text));
}
std::string PathText(const fs::path& path) {
  const auto text = path.u8string();
  return {text.begin(), text.end()};
}
bool IsAppsFolderLaunchSpec(std::wstring_view spec) {
  constexpr size_t kPrefixLen = sizeof(kAppsFolderPrefix) / sizeof(wchar_t) - 1;
  return spec.size() > kPrefixLen &&
         _wcsnicmp(spec.data(), kAppsFolderPrefix, kPrefixLen) == 0 &&
         spec.find(L'\0') == std::wstring_view::npos;
}
std::string ShellLocalizedDisplayName(const fs::path& path) {
  ComPtr<IShellItem> item;
  if (SUCCEEDED(SHCreateItemFromParsingName(path.c_str(), nullptr,
                                            IID_PPV_ARGS(&item))) &&
      item) {
    PWSTR raw_name = nullptr;
    if (SUCCEEDED(item->GetDisplayName(SIGDN_NORMALDISPLAY, &raw_name)) &&
        raw_name) {
      std::wstring display(raw_name);
      CoTaskMemFree(raw_name);
      if (display.size() > 4) {
        const auto ext = display.substr(display.size() - 4);
        if (_wcsicmp(ext.c_str(), L".lnk") == 0 ||
            _wcsicmp(ext.c_str(), L".url") == 0 ||
            _wcsicmp(ext.c_str(), L".exe") == 0) {
          display.resize(display.size() - 4);
        }
      }
      auto utf8 = WideToUtf8(display);
      if (!utf8.empty()) return utf8;
    }
  }
  SHFILEINFOW sfi{};
  if (SHGetFileInfoW(path.c_str(), 0, &sfi, sizeof(sfi), SHGFI_DISPLAYNAME) &&
      sfi.szDisplayName[0] != L'\0') {
    std::wstring display(sfi.szDisplayName);
    if (display.size() > 4) {
      const auto ext = display.substr(display.size() - 4);
      if (_wcsicmp(ext.c_str(), L".lnk") == 0 ||
          _wcsicmp(ext.c_str(), L".url") == 0 ||
          _wcsicmp(ext.c_str(), L".exe") == 0) {
        display.resize(display.size() - 4);
      }
    }
    auto utf8 = WideToUtf8(display);
    if (!utf8.empty()) return utf8;
  }
  return PathText(path.stem());
}
HBITMAP ShellItemThumbnailBitmap(const std::wstring& parsing_name, UINT size) {
  ComPtr<IShellItemImageFactory> image_factory;
  if (FAILED(SHCreateItemFromParsingName(parsing_name.c_str(), nullptr,
                                         IID_PPV_ARGS(&image_factory))) ||
      !image_factory) {
    return nullptr;
  }
  HBITMAP hbmp = nullptr;
  const SIZE desired{static_cast<LONG>(size), static_cast<LONG>(size)};
  if (SUCCEEDED(image_factory->GetImage(
          desired, SIIGBF_BIGGERSIZEOK | SIIGBF_ICONONLY, &hbmp)) &&
      hbmp) {
    return hbmp;
  }
  if (SUCCEEDED(image_factory->GetImage(desired, SIIGBF_BIGGERSIZEOK, &hbmp)) &&
      hbmp) {
    return hbmp;
  }
  return nullptr;
}
bool LocalFile(const fs::path& path) {
  const auto& name = path.native();
  if (!path.is_absolute() || name.size() < 3 || name[1] != L':') return false;
  const DWORD attributes = GetFileAttributesW(path.c_str());
  return attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_DIRECTORY);
}
bool ShortcutTarget(const fs::path& path, fs::path& target, std::wstring& arguments) {
  ComPtr<IShellLinkW> link;
  ComPtr<IPersistFile> file;
  if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link))) ||
      FAILED(link.As(&file)) || FAILED(file->Load(path.c_str(), STGM_READ))) return false;
  // No interactive resolution or network search on the UI thread. Keep the
  // shortcut as the launch path so its arguments and working directory survive.
  wchar_t buffer[4096]{};
  if (link->GetPath(buffer, static_cast<int>(std::size(buffer)), nullptr, 0) != S_OK) return false;
  target = buffer;
  if (_wcsicmp(target.extension().c_str(), L".exe") || !LocalFile(target)) return false;
  if (SUCCEEDED(link->GetArguments(buffer, static_cast<int>(std::size(buffer))))) arguments = buffer;
  return true;
}
// A Steam or Epic game on the desktop is an Internet shortcut with the
// launcher's own URL scheme. A link to a web page is not an application.
bool ProtocolShortcut(const fs::path& path, std::wstring& url) {
  wchar_t buffer[2084]{};
  const DWORD length = GetPrivateProfileStringW(L"InternetShortcut", L"URL", L"", buffer,
                                                static_cast<DWORD>(std::size(buffer)), path.c_str());
  if (!length || length >= std::size(buffer) - 1) return false;
  url.assign(buffer, length);
  const auto scheme = url.find(L':');
  if (scheme == std::wstring::npos || scheme < 2) return false;
  for (const wchar_t* web : {L"http", L"https", L"ftp", L"file"}) {
    if (scheme == wcslen(web) && _wcsnicmp(url.c_str(), web, scheme) == 0) return false;
  }
  return true;
}
// The icon of what the shortcut starts. The shell adds its shortcut arrow to
// the icon of the .lnk file itself and offers that one at 32 pixels only.
HICON ApplicationIcon(const fs::path& path, UINT size) {
  std::wstring file = path.native();
  int index = 0;
  wchar_t buffer[4096]{};
  const auto extension = path.extension();
  if (_wcsicmp(extension.c_str(), L".lnk") == 0) {
    ComPtr<IShellLinkW> link;
    ComPtr<IPersistFile> persist;
    if (SUCCEEDED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link))) &&
        SUCCEEDED(link.As(&persist)) && SUCCEEDED(persist->Load(path.c_str(), STGM_READ))) {
      if (SUCCEEDED(link->GetIconLocation(buffer, static_cast<int>(std::size(buffer)), &index)) && buffer[0]) {
        wchar_t expanded[4096]{};
        const DWORD length = ExpandEnvironmentStringsW(buffer, expanded, static_cast<DWORD>(std::size(expanded)));
        file = length && length <= std::size(expanded) ? expanded : buffer;
      } else if (link->GetPath(buffer, static_cast<int>(std::size(buffer)), nullptr, 0) == S_OK) {
        file = buffer;
        index = 0;
      }
    }
  } else if (_wcsicmp(extension.c_str(), L".url") == 0 &&
             GetPrivateProfileStringW(L"InternetShortcut", L"IconFile", L"", buffer,
                                      static_cast<DWORD>(std::size(buffer)), path.c_str())) {
    file = buffer;
    index = static_cast<int>(GetPrivateProfileIntW(L"InternetShortcut", L"IconIndex", 0, path.c_str()));
  }
  HICON icon = nullptr;
  if (SHDefExtractIconW(file.c_str(), index, 0, &icon, nullptr, size) == S_OK && icon) return icon;
  // Not an icon resource, such as a script. The image list has its type icon
  // without any overlay.
  SHFILEINFOW info{};
  ComPtr<IImageList> icons;
  if (!SHGetFileInfoW(file.c_str(), 0, &info, static_cast<UINT>(sizeof(info)), SHGFI_SYSICONINDEX) ||
      FAILED(SHGetImageList(size > 32 ? SHIL_EXTRALARGE : SHIL_LARGE, IID_PPV_ARGS(&icons)))) return nullptr;
  icons->GetIcon(info.iIcon, ILD_TRANSPARENT, &icon);
  return icon;
}
} // namespace
nlohmann::json DesktopCapabilities() {
  return {{"available", true}, {"backend", "windows-uia"}, {"windows", true}, {"tree", true},
          {"launch", true}, {"list_installed_apps", true}, {"open_url", true}};
}
std::vector<DesktopApplication> DesktopInstalledApps() {
  InitializeApartment();
  std::vector<DesktopApplication> apps;
  std::set<std::pair<std::wstring, std::wstring>> seen;
  std::set<std::string> seen_names;
  auto norm_lower = [](std::wstring s) {
    if (!s.empty()) CharLowerBuffW(s.data(), static_cast<DWORD>(s.size()));
    return s;
  };
  for (const auto* folder : {&FOLDERID_Programs, &FOLDERID_CommonPrograms, &FOLDERID_Desktop, &FOLDERID_PublicDesktop}) {
    PWSTR raw = nullptr;
    if (FAILED(SHGetKnownFolderPath(*folder, KF_FLAG_DEFAULT, nullptr, &raw))) continue;
    const fs::path root(raw);
    CoTaskMemFree(raw);
    std::error_code ec;
    fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec), end;
    for (; it != end; it.increment(ec)) {
      if (it.depth() >= 3) it.disable_recursion_pending();
      const auto& path = it->path();
      const auto extension = path.extension();
      const bool shortcut = _wcsicmp(extension.c_str(), L".lnk") == 0;
      const bool protocol = _wcsicmp(extension.c_str(), L".url") == 0;
      if ((!shortcut && !protocol && _wcsicmp(extension.c_str(), L".exe") != 0) || !LocalFile(path)) continue;
      auto stem_name = PathText(path.stem());
      auto name = ShellLocalizedDisplayName(path);
      if (name.empty() || DesktopUninstaller(name) || DesktopUninstaller(stem_name)) continue;
      fs::path target = path;
      std::wstring arguments;
      if (protocol ? !ProtocolShortcut(path, arguments)
                   : shortcut && (!ShortcutTarget(path, target, arguments) ||
                                  DesktopUninstaller(PathText(target.stem())))) continue;
      auto text = PathText(path);
      if (text.size() > 4096) continue;
      // Two shortcuts to one URL are one application, whatever they are named.
      auto key = protocol ? std::wstring() : norm_lower(target.native());
      if (!seen.emplace(key, arguments).second) continue;
      if (arguments.empty() && !target.filename().empty()) {
        seen.emplace(norm_lower(target.filename().native()), std::wstring{});
      }
      seen_names.insert(name);
      apps.push_back({std::move(name), std::move(text), {}});
    }
  }

  // Enumerate FOLDERID_AppsFolder (shell:AppsFolder) to include UWP / MSIX /
  // Store / packaged system apps (Settings, Microsoft Store, ChatGPT, Snipping
  // Tool, Notepad, Calculator) and localized Chinese system tools (Registry
  // Editor, Resource Monitor, Task Manager) that have no .lnk->.exe target.
  ComPtr<IShellItem> apps_folder;
  ComPtr<IEnumShellItems> enum_items;
  if (SUCCEEDED(SHGetKnownFolderItem(FOLDERID_AppsFolder, KF_FLAG_DEFAULT,
                                     nullptr, IID_PPV_ARGS(&apps_folder))) &&
      apps_folder &&
      SUCCEEDED(apps_folder->BindToHandler(nullptr, BHID_EnumItems,
                                           IID_PPV_ARGS(&enum_items))) &&
      enum_items) {
    while (apps.size() < 512) {
      ComPtr<IShellItem> child;
      ULONG fetched = 0;
      if (enum_items->Next(1, &child, &fetched) != S_OK || !fetched || !child) {
        break;
      }
      PWSTR raw_disp = nullptr;
      if (FAILED(child->GetDisplayName(SIGDN_NORMALDISPLAY, &raw_disp)) || !raw_disp) {
        continue;
      }
      std::wstring wname(raw_disp);
      CoTaskMemFree(raw_disp);
      auto name = WideToUtf8(wname);
      if (name.empty() || DesktopUninstaller(name)) continue;

      std::wstring aumid;
      ComPtr<IShellItem2> item2;
      if (SUCCEEDED(child.As(&item2)) && item2) {
        PWSTR prop_aumid = nullptr;
        if (SUCCEEDED(item2->GetString(PKEY_AppUserModel_ID, &prop_aumid)) &&
            prop_aumid) {
          aumid = prop_aumid;
          CoTaskMemFree(prop_aumid);
        }
      }
      if (aumid.empty()) {
        PWSTR rel = nullptr;
        if (SUCCEEDED(child->GetDisplayName(SIGDN_PARENTRELATIVEPARSING, &rel)) &&
            rel) {
          aumid = rel;
          CoTaskMemFree(rel);
        }
      }
      if (aumid.empty() || aumid.size() > 1024) continue;
      // Filter out web/help/documentation links inside AppsFolder.
      if (_wcsnicmp(aumid.c_str(), L"http://", 7) == 0 ||
          _wcsnicmp(aumid.c_str(), L"https://", 8) == 0) {
        continue;
      }
      const auto lower_aumid = norm_lower(aumid);
      if (lower_aumid.size() > 4) {
        const auto tail4 = lower_aumid.substr(lower_aumid.size() - 4);
        if (tail4 == L".chm" || tail4 == L".url" || tail4 == L".txt" ||
            tail4 == L".htm" || tail4 == L".pdf") {
          continue;
        }
      }
      if (!seen.emplace(lower_aumid, std::wstring{}).second) continue;
      const auto slash = lower_aumid.find_last_of(L"\\/");
      const auto leaf = slash == std::wstring::npos
          ? lower_aumid
          : lower_aumid.substr(slash + 1);
      if (leaf.size() > 4 && leaf.substr(leaf.size() - 4) == L".exe" &&
          seen.count({leaf, std::wstring{}}) > 0 &&
          seen_names.count(name) > 0) {
        continue;
      }
      std::wstring launch_spec = std::wstring(kAppsFolderPrefix) + aumid;
      auto launch_utf8 = WideToUtf8(launch_spec);
      if (launch_utf8.empty() || launch_utf8.size() > 4096) continue;
      seen_names.insert(name);
      apps.push_back({std::move(name), std::move(launch_utf8), {}});
    }
  }
  return apps;
}
std::string DesktopApplicationIcon(const DesktopApplication& app, int size) {
  InitializeApartment();
  const int target = std::max(16, std::min(size, kDesktopIconEdge));
  const std::wstring wpath = Wide(app.path);
  ComPtr<IWICImagingFactory> factory;
  ComPtr<IWICBitmap> bitmap;
  const HRESULT created = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                            IID_PPV_ARGS(&factory));
  if (FAILED(created) || !factory) return {};
  if (IsAppsFolderLaunchSpec(wpath)) {
    if (HBITMAP hbmp = ShellItemThumbnailBitmap(wpath, static_cast<UINT>(target))) {
      factory->CreateBitmapFromHBITMAP(hbmp, nullptr, WICBitmapUsePremultipliedAlpha, &bitmap);
      DeleteObject(hbmp);
    }
  } else {
    if (const HICON icon = ApplicationIcon(fs::path(wpath), static_cast<UINT>(target))) {
      factory->CreateBitmapFromHICON(icon, &bitmap);
      DestroyIcon(icon);
    }
    if (!bitmap) {
      if (HBITMAP hbmp = ShellItemThumbnailBitmap(wpath, static_cast<UINT>(target))) {
        factory->CreateBitmapFromHBITMAP(hbmp, nullptr, WICBitmapUsePremultipliedAlpha, &bitmap);
        DeleteObject(hbmp);
      }
    }
  }
  if (!bitmap) return {};
  std::vector<BYTE> png(kDesktopIconBase64 / 4 * 3);
  // The stream ends where the base64 bound does. A detailed icon that does
  // not fit at the requested size is sent smaller.
  for (UINT edge = static_cast<UINT>(target); edge >= 16; edge /= 2) {
    ComPtr<IWICBitmapScaler> scaler;
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapEncoder> encoder;
    ComPtr<IWICBitmapFrameEncode> frame;
    auto format = GUID_WICPixelFormat32bppBGRA;
    ULARGE_INTEGER written{};
    if (FAILED(factory->CreateBitmapScaler(&scaler)) ||
        FAILED(scaler->Initialize(bitmap.Get(), edge, edge, WICBitmapInterpolationModeFant)) ||
        FAILED(factory->CreateStream(&stream)) ||
        FAILED(stream->InitializeFromMemory(png.data(), static_cast<DWORD>(png.size()))) ||
        FAILED(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder)) ||
        FAILED(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache)) ||
        FAILED(encoder->CreateNewFrame(&frame, nullptr)) || FAILED(frame->Initialize(nullptr)) ||
        FAILED(frame->SetSize(edge, edge)) || FAILED(frame->SetPixelFormat(&format)) ||
        FAILED(frame->WriteSource(scaler.Get(), nullptr)) || FAILED(frame->Commit()) ||
        FAILED(encoder->Commit()) || FAILED(stream->Seek({}, STREAM_SEEK_CUR, &written)) ||
        written.QuadPart > png.size()) continue;
    DWORD length = ((written.LowPart + 2) / 3) * 4 + 1;
    std::string result(length, '\0');
    if (!CryptBinaryToStringA(png.data(), written.LowPart, CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF,
                              result.data(), &length)) return {};
    result.resize(length);
    return result;
  }
  return {};
}
DesktopSnapshot DesktopWindows() {
  DesktopSnapshot result;
  EnumWindows([](HWND window, LPARAM context) -> BOOL {
    auto& result = *reinterpret_cast<DesktopSnapshot*>(context);
    if (!IsWindowVisible(window) || GetWindow(window, GW_OWNER)) return TRUE;
    wchar_t title[257]{};
    GetWindowTextW(window, title, 257);
    DWORD pid = 0;
    GetWindowThreadProcessId(window, &pid);
    const auto valid = [window, pid] {
      DWORD current = 0;
      GetWindowThreadProcessId(window, &current);
      if (!IsWindow(window) || current != pid) throw std::runtime_error("STALE_ELEMENT");
    };
    RECT bounds{}; GetWindowRect(window, &bounds);
    result.items.push_back({{{"name", Utf8(SysAllocString(title))}, {"role", "window"}, {"pid", pid},
        {"foreground", window == GetForegroundWindow()},
        {"bounds", {{"x", bounds.left}, {"y", bounds.top}, {"width", bounds.right - bounds.left}, {"height", bounds.bottom - bounds.top}}}},
      [window, valid](const std::string& operation, const std::string&) -> json {
        valid();
        if (operation != "activate" && operation != "focus") throw std::runtime_error("UNSUPPORTED_OPERATION");
        if (IsIconic(window)) ShowWindowAsync(window, SW_RESTORE);
        if (!SetForegroundWindow(window)) throw std::runtime_error("UI_ACTION_FAILED");
        return {{"accepted", true}};
      }, [window, valid](int limit, int depth) { valid(); return WindowTree(window, limit, depth); }});
    result.truncated = result.items.size() >= 128;
    return result.truncated ? FALSE : TRUE;
  }, reinterpret_cast<LPARAM>(&result));
  return result;
}
DesktopSnapshot DesktopTree(int pid, int limit, int depth) {
  HWND window = GetForegroundWindow();
  if (pid) {
    struct Search { DWORD pid; HWND window = nullptr; } search{DWORD(pid)};
    EnumWindows([](HWND candidate, LPARAM context) -> BOOL {
      auto& search = *reinterpret_cast<Search*>(context);
      DWORD current = 0; GetWindowThreadProcessId(candidate, &current);
      if (current == search.pid && IsWindowVisible(candidate) && !GetWindow(candidate, GW_OWNER)) {
        search.window = candidate; return FALSE;
      }
      return TRUE;
    }, reinterpret_cast<LPARAM>(&search));
    window = search.window;
  }
  return WindowTree(window, limit, depth);
}
nlohmann::json DesktopLaunch(const std::string& application) {
  InitializeApartment();
  const std::wstring wapp = Wide(application);
  if (IsAppsFolderLaunchSpec(wapp)) {
    SHELLEXECUTEINFOW info{};
    info.cbSize = static_cast<DWORD>(sizeof(info));
    info.fMask = SEE_MASK_FLAG_NO_UI | SEE_MASK_NOASYNC;
    info.lpVerb = L"open";
    info.lpFile = wapp.c_str();
    info.nShow = SW_SHOWNORMAL;
    if (!ShellExecuteExW(&info)) throw std::runtime_error("UI_ACTION_FAILED");
    return {{"ok", true}, {"accepted", true}};
  }
  const fs::path path(wapp);
  fs::path target;
  std::wstring arguments;
  const bool shortcut = _wcsicmp(path.extension().c_str(), L".lnk") == 0;
  const bool protocol = _wcsicmp(path.extension().c_str(), L".url") == 0;
  if (!LocalFile(path) || (shortcut ? !ShortcutTarget(path, target, arguments)
                           : protocol ? !ProtocolShortcut(path, arguments)
                           : _wcsicmp(path.extension().c_str(), L".exe") != 0))
    throw std::invalid_argument("APPLICATION_UNAVAILABLE");
  const auto directory = path.parent_path();
  SHELLEXECUTEINFOW info{};
  info.cbSize = static_cast<DWORD>(sizeof(info));
  info.fMask = SEE_MASK_FLAG_NO_UI | SEE_MASK_NOASYNC;
  info.lpVerb = L"open";
  info.lpFile = path.c_str();
  info.lpDirectory = shortcut || protocol ? nullptr : directory.c_str();
  info.nShow = SW_SHOWNORMAL;
  if (!ShellExecuteExW(&info)) throw std::runtime_error("UI_ACTION_FAILED");
  return {{"ok", true}, {"accepted", true}};
}
nlohmann::json DesktopOpenUrl(const std::string& url) {
  if (reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr, L"open", Wide(url).c_str(), nullptr, nullptr, SW_SHOWNORMAL)) <= 32)
    throw std::runtime_error("UI_ACTION_FAILED");
  return {{"ok", true}, {"accepted", true}};
}
} // namespace crossdesk
