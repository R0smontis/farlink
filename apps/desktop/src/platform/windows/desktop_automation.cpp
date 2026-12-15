#include "desktop_automation.h"

#include <Windows.h>
#include <UIAutomation.h>
#include <shellapi.h>
#include <shlobj.h>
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
std::string PathText(const fs::path& path) {
  const auto text = path.u8string();
  return {text.begin(), text.end()};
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
} // namespace
nlohmann::json DesktopCapabilities() {
  return {{"available", true}, {"backend", "windows-uia"}, {"windows", true}, {"tree", true},
          {"launch", true}, {"list_installed_apps", true}, {"open_url", true}};
}
std::vector<DesktopApplication> DesktopInstalledApps() {
  InitializeApartment();
  std::vector<DesktopApplication> apps;
  std::set<std::pair<std::wstring, std::wstring>> seen;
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
      if ((!shortcut && _wcsicmp(extension.c_str(), L".exe") != 0) || !LocalFile(path)) continue;
      auto name = PathText(path.stem());
      if (name.empty() || DesktopUninstaller(name)) continue;
      fs::path target = path;
      std::wstring arguments;
      if (shortcut && (!ShortcutTarget(path, target, arguments) || DesktopUninstaller(PathText(target.stem())))) continue;
      auto text = PathText(path);
      if (text.size() > 4096) continue;
      auto key = target.native();
      CharLowerBuffW(key.data(), static_cast<DWORD>(key.size()));
      if (!seen.emplace(std::move(key), std::move(arguments)).second) continue;
      apps.push_back({std::move(name), std::move(text), {}});
    }
  }
  return apps;
}
std::string DesktopApplicationIcon(const DesktopApplication& app) {
  InitializeApartment();
  SHFILEINFOW info{};
  if (!SHGetFileInfoW(Wide(app.path).c_str(), 0, &info, static_cast<UINT>(sizeof(info)),
                      SHGFI_ICON | SHGFI_LARGEICON) || !info.hIcon) return {};
  // WIC handles the icon mask and alpha channel, including high-DPI icons.
  ComPtr<IWICImagingFactory> factory;
  ComPtr<IWICBitmap> bitmap;
  const HRESULT created = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                            IID_PPV_ARGS(&factory));
  if (SUCCEEDED(created)) factory->CreateBitmapFromHICON(info.hIcon, &bitmap);
  DestroyIcon(info.hIcon);
  if (!bitmap) return {};
  ComPtr<IWICBitmapScaler> scaler;
  ComPtr<IWICStream> stream;
  ComPtr<IWICBitmapEncoder> encoder;
  ComPtr<IWICBitmapFrameEncode> frame;
  BYTE png[8192];
  auto format = GUID_WICPixelFormat32bppBGRA;
  if (FAILED(factory->CreateBitmapScaler(&scaler)) ||
      FAILED(scaler->Initialize(bitmap.Get(), 32, 32, WICBitmapInterpolationModeFant)) ||
      FAILED(factory->CreateStream(&stream)) ||
      FAILED(stream->InitializeFromMemory(png, static_cast<DWORD>(sizeof(png)))) ||
      FAILED(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder)) ||
      FAILED(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache)) ||
      FAILED(encoder->CreateNewFrame(&frame, nullptr)) || FAILED(frame->Initialize(nullptr)) ||
      FAILED(frame->SetSize(32, 32)) || FAILED(frame->SetPixelFormat(&format)) ||
      FAILED(frame->WriteSource(scaler.Get(), nullptr)) || FAILED(frame->Commit()) || FAILED(encoder->Commit())) return {};
  ULARGE_INTEGER written{};
  if (FAILED(stream->Seek({}, STREAM_SEEK_CUR, &written)) || written.QuadPart > sizeof(png)) return {};
  DWORD length = ((written.LowPart + 2) / 3) * 4 + 1;
  std::string result(length, '\0');
  if (!CryptBinaryToStringA(png, written.LowPart, CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF,
                            result.data(), &length)) return {};
  result.resize(length);
  return result;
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
  const fs::path path(Wide(application));
  fs::path target;
  std::wstring arguments;
  const bool shortcut = _wcsicmp(path.extension().c_str(), L".lnk") == 0;
  if (!LocalFile(path) || (shortcut ? !ShortcutTarget(path, target, arguments)
                                    : _wcsicmp(path.extension().c_str(), L".exe") != 0))
    throw std::invalid_argument("APPLICATION_UNAVAILABLE");
  const auto directory = path.parent_path();
  SHELLEXECUTEINFOW info{};
  info.cbSize = static_cast<DWORD>(sizeof(info));
  info.fMask = SEE_MASK_FLAG_NO_UI | SEE_MASK_NOASYNC;
  info.lpVerb = L"open";
  info.lpFile = path.c_str();
  info.lpDirectory = shortcut ? nullptr : directory.c_str();
  info.nShow = SW_SHOWNORMAL;
  if (!ShellExecuteExW(&info)) throw std::runtime_error("UI_ACTION_FAILED");
  return {{"accepted", true}};
}
nlohmann::json DesktopOpenUrl(const std::string& url) {
  if (reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr, L"open", Wide(url).c_str(), nullptr, nullptr, SW_SHOWNORMAL)) <= 32)
    throw std::runtime_error("UI_ACTION_FAILED");
  return {{"accepted", true}};
}
} // namespace crossdesk
