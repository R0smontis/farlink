/*
 * Copyright (c) 2026 by Farlink contributors.
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * Windows shell file drag bridging.
 *
 * Inbound: RegisterDragDrop on the stream window's HWND. Only CF_HDROP is
 * accepted, so the payload is always a real shell file list (never plain
 * text). Every drop reports DROPEFFECT_COPY to the source; a requested move
 * is instead carried out by Farlink after the remote side acknowledges the
 * final write.
 *
 * Outbound: the viewer arms a gesture on a press in the video. We never
 * capture or hook the mouse. A private message-only window polls the physical
 * button and cursor; the first sample outside the stream window releases the
 * remote button once, and the release over an Explorer/desktop folder is
 * resolved through the shell namespace. A right-button drag offers a native
 * Copy/Move/Cancel menu, a left-button drag copies.
 *
 * OLE ownership: Slint's winit backend installs its own drop target for the
 * window. Replacing it would silently remove native file targets that belong
 * to another window/subwindow, so registration is chained: the previous
 * target is kept alive and receives hover notifications, while this bridge
 * exclusively consumes a drop it accepts; it is put back when this target is
 * destroyed. No other HWND is touched.
 *
 * Thread contract: InstallDropTarget, every DropTarget method, and destruction
 * run on the Slint UI thread, which is the OLE apartment that owns the HWND.
 * FilesAt/DirectoryAt are independent, initialize COM per call, and may be
 * called from a worker thread.
 */

#include "platform/shell_file_drag.h"

#include <windows.h>

#include <objbase.h>
#include <ole2.h>
#include <oleauto.h>
#include <rpc.h>
#include <servprov.h>
#include <exdisp.h>
#include <shldisp.h>
#include <shlguid.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <shlwapi.h>
#include <uiautomation.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <climits>
#include <cmath>
#include <cstdint>
#include <cwchar>
#include <functional>
#include <iterator>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "gui/features/file_transfer/shell_drag_controller.h"
#include "rd_log.h"

namespace crossdesk::shell_drag {
namespace {

using Microsoft::WRL::ComPtr;

constexpr UINT_PTR kExportTimerId = 0x464C4452;  // "FLDR"
constexpr UINT kDestroyHelperMessage = WM_APP + 0x4C44;
constexpr UINT kExportPollMs = 10;
constexpr UINT kMaxDropPaths = 64;
constexpr wchar_t kHelperClass[] = L"CrossDeskShellFileDropHelper";
constexpr wchar_t kOleDropTargetProperty[] = L"OleDropTargetInterface";
constexpr int kMaxElementWalk = 16;
constexpr int kMaxItemScanMilliseconds = 150;

std::string Utf8FromWide(const std::wstring& value) {
  if (value.empty() || value.size() > 0x7fffffff) return {};
  const int size = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(),
                                       static_cast<int>(value.size()), nullptr, 0, nullptr,
                                       nullptr);
  if (size <= 0) return {};
  std::string result(static_cast<size_t>(size), '\0');
  if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(),
                          static_cast<int>(value.size()), result.data(), size, nullptr,
                          nullptr) != size) {
    return {};
  }
  return result;
}

bool PointOnDesktop(const Point& point, POINT* screen) {
  if (!screen || !std::isfinite(point.x) || !std::isfinite(point.y) || point.x < -1.0e7 ||
      point.x > 1.0e7 || point.y < -1.0e7 || point.y > 1.0e7) {
    return false;
  }
  screen->x = static_cast<LONG>(std::lround(point.x));
  screen->y = static_cast<LONG>(std::lround(point.y));
  return true;
}

UINT DpiForWindow(HWND window) {
  using GetDpiForWindowFn = UINT(WINAPI*)(HWND);
  using GetDpiForSystemFn = UINT(WINAPI*)();
  static const auto get_dpi = reinterpret_cast<GetDpiForWindowFn>(
      GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetDpiForWindow"));
  static const auto get_system_dpi = reinterpret_cast<GetDpiForSystemFn>(
      GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetDpiForSystem"));
  UINT dpi = (window && get_dpi) ? get_dpi(window) : 0;
  if (dpi < 48 || dpi > 768) dpi = get_system_dpi ? get_system_dpi() : 0;
  if (dpi < 48 || dpi > 768) dpi = USER_DEFAULT_SCREEN_DPI;
  return dpi;
}

bool ToViewLogical(HWND window, POINTL screen, float* x, float* y) {
  if (!window || !x || !y) return false;
  // OLE drag notifications report physical screen pixels. Convert against the
  // window's current per-monitor DPI for every event so crossing a monitor
  // boundary during a drag never reuses stale scaling.
  POINT point{static_cast<LONG>(screen.x), static_cast<LONG>(screen.y)};
  if (!ScreenToClient(window, &point)) return false;
  const float scale = static_cast<float>(DpiForWindow(window)) / 96.0f;
  if (!std::isfinite(scale) || scale <= 0.0f) return false;
  *x = static_cast<float>(point.x) / scale;
  *y = static_cast<float>(point.y) / scale;
  return std::isfinite(*x) && std::isfinite(*y);
}

bool IsPointInsideWindow(HWND window, POINT point) {
  RECT bounds{};
  if (!window || !IsWindow(window) || !GetWindowRect(window, &bounds)) return false;
  return PtInRect(&bounds, point) != FALSE;
}

bool IsDescendantOrSelf(HWND ancestor, HWND child, int* distance) {
  int depth = 0;
  for (HWND window = child; window; window = GetParent(window), ++depth) {
    if (window == ancestor) {
      if (distance) *distance = depth;
      return true;
    }
  }
  return false;
}

DWORD FileAttributes(const std::wstring& path) {
  if (path.empty() || path.size() >= 32767) return INVALID_FILE_ATTRIBUTES;
  const wchar_t* text = path.c_str();
  if (PathIsRelativeW(text)) return INVALID_FILE_ATTRIBUTES;
  DWORD attributes = GetFileAttributesW(text);
  if (attributes != INVALID_FILE_ATTRIBUTES || path.size() < MAX_PATH) return attributes;

  // The application manifest is not long-path aware. Shell parsing names can
  // exceed MAX_PATH; try the extended form once without changing the stored
  // path handed back to callers.
  std::wstring extended;
  if (path.rfind(L"\\\\?\\", 0) == 0) {
    extended = path;
  } else if (path.rfind(L"\\\\", 0) == 0) {
    extended = L"\\\\?\\UNC\\" + path.substr(2);
  } else {
    extended = L"\\\\?\\" + path;
  }
  return GetFileAttributesW(extended.c_str());
}

bool IsRealDirectory(const std::wstring& path) {
  const DWORD attributes = FileAttributes(path);
  return attributes != INVALID_FILE_ATTRIBUTES &&
         (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0 &&
         (attributes & FILE_ATTRIBUTE_DEVICE) == 0;
}

bool IsExistingPath(const std::wstring& path) {
  return FileAttributes(path) != INVALID_FILE_ATTRIBUTES;
}

bool EqualsName(const std::wstring& left, const std::wstring& right) {
  if (left.empty() || right.empty()) return false;
  return CompareStringOrdinal(left.data(), static_cast<int>(left.size()), right.data(),
                              static_cast<int>(right.size()), TRUE) == CSTR_EQUAL;
}

std::wstring DisplayName(IShellFolder* folder, PCUITEMID_CHILD item, SHGDNF flags) {
  if (!folder || !item) return {};
  STRRET text{};
  if (FAILED(folder->GetDisplayNameOf(item, flags, &text))) return {};
  std::wstring buffer(32768, L'\0');
  if (FAILED(StrRetToBufW(&text, item, buffer.data(),
                          static_cast<UINT>(buffer.size())))) {
    return {};
  }
  buffer.resize(wcslen(buffer.c_str()));
  return buffer;
}

bool PathForItem(IShellFolder* folder, PCUITEMID_CHILD item, bool require_directory,
                 std::string* path) {
  if (!folder || !item || !path) return false;
  const std::wstring parsing = DisplayName(folder, item, SHGDN_FORPARSING);
  if (parsing.empty()) return false;
  if (require_directory ? !IsRealDirectory(parsing) : !IsExistingPath(parsing)) {
    return false;
  }
  std::string utf8 = Utf8FromWide(parsing);
  if (utf8.empty()) return false;
  *path = std::move(utf8);
  return true;
}

bool HasHDrop(IDataObject* data) {
  if (!data) return false;
  FORMATETC format{CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
  if (SUCCEEDED(data->QueryGetData(&format))) return true;
  // A few shell data objects only render CF_HDROP on GetData; probing once
  // avoids silently dropping an otherwise valid file drag.
  STGMEDIUM medium{};
  if (FAILED(data->GetData(&format, &medium))) return false;
  ReleaseStgMedium(&medium);
  return true;
}

bool ReadHDropPaths(IDataObject* data, std::vector<std::string>* paths) {
  if (!data || !paths) return false;
  paths->clear();
  FORMATETC format{CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
  STGMEDIUM medium{};
  if (FAILED(data->GetData(&format, &medium))) return false;

  bool ok = false;
  if (medium.tymed == TYMED_HGLOBAL && medium.hGlobal) {
    const HDROP drop = reinterpret_cast<HDROP>(medium.hGlobal);
    const UINT count = DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0);
    if (count > 0 && count <= kMaxDropPaths) {
      ok = true;
      paths->reserve(count);
      for (UINT index = 0; index < count; ++index) {
        const UINT length = DragQueryFileW(drop, index, nullptr, 0);
        if (!length || length >= 32767) {
          ok = false;
          break;
        }
        std::wstring name(length + 1, L'\0');
        if (DragQueryFileW(drop, index, name.data(), length + 1) != length) {
          ok = false;
          break;
        }
        name.resize(length);
        // A shell item without a real filesystem path (virtual namespace,
        // search result without a file, ...) must not be sent as a fake path.
        if (!IsExistingPath(name)) {
          ok = false;
          break;
        }
        std::string utf8 = Utf8FromWide(name);
        if (utf8.empty()) {
          ok = false;
          break;
        }
        paths->push_back(std::move(utf8));
      }
    }
  }
  ReleaseStgMedium(&medium);
  if (!ok) paths->clear();
  return ok;
}

ComPtr<IDropTarget> ExistingDropTarget(HWND window) {
  // On the owning HWND thread this is the IDropTarget passed to RegisterDragDrop.
  // Retain it before revoking: winit 0.30.13 aborts in its QueryInterface.
  return ComPtr<IDropTarget>(
      reinterpret_cast<IDropTarget*>(GetPropW(window, kOleDropTargetProperty)));
}

// ---------------------------------------------------------------- shell views

struct ShellHit {
  ComPtr<IWebBrowser2> web;
  ComPtr<IShellView> view;
  HWND view_window = nullptr;
  HWND top_window = nullptr;
  DWORD process_id = 0;
  bool desktop = false;
};

ComPtr<IShellBrowser> ShellBrowserFor(IWebBrowser2* web) {
  if (!web) return nullptr;
  ComPtr<IServiceProvider> provider;
  if (SUCCEEDED(web->QueryInterface(IID_PPV_ARGS(&provider))) && provider) {
    ComPtr<IShellBrowser> browser;
    if (SUCCEEDED(provider->QueryService(SID_STopLevelBrowser,
                                         IID_PPV_ARGS(&browser))) &&
        browser) {
      return browser;
    }
  }
  ComPtr<IShellBrowser> browser;
  if (SUCCEEDED(web->QueryInterface(IID_PPV_ARGS(&browser)))) return browser;
  return nullptr;
}

ComPtr<IShellBrowser> BrowserForDispatch(IDispatch* dispatch,
                                        ComPtr<IWebBrowser2>* web_out) {
  if (web_out) web_out->Reset();
  if (!dispatch) return nullptr;
  ComPtr<IWebBrowser2> web;
  if (SUCCEEDED(dispatch->QueryInterface(IID_PPV_ARGS(&web))) && web) {
    if (web_out) *web_out = web;
    if (ComPtr<IShellBrowser> browser = ShellBrowserFor(web.Get())) {
      return browser;
    }
  }
  // The desktop browser dispatch does not consistently expose IWebBrowser2,
  // but it does provide the top-level shell browser service.
  ComPtr<IServiceProvider> provider;
  if (SUCCEEDED(dispatch->QueryInterface(IID_PPV_ARGS(&provider))) && provider) {
    ComPtr<IShellBrowser> browser;
    if (SUCCEEDED(provider->QueryService(SID_STopLevelBrowser,
                                         IID_PPV_ARGS(&browser))) &&
        browser) {
      return browser;
    }
  }
  ComPtr<IShellBrowser> browser;
  if (SUCCEEDED(dispatch->QueryInterface(IID_PPV_ARGS(&browser))) && browser) {
    return browser;
  }
  return nullptr;
}

bool IsDesktopClass(HWND window) {
  if (!window) return false;
  wchar_t class_name[64]{};
  if (!GetClassNameW(window, class_name,
                     static_cast<int>(std::size(class_name)))) {
    return false;
  }
  return _wcsicmp(class_name, L"Progman") == 0 ||
         _wcsicmp(class_name, L"WorkerW") == 0;
}

bool ConsiderShellWindow(IDispatch* dispatch, POINT point, HWND under, ShellHit* best,
                         int* best_distance) {
  if (!dispatch || !best || !best_distance) return false;
  ComPtr<IWebBrowser2> web;
  ComPtr<IShellBrowser> browser = BrowserForDispatch(dispatch, &web);
  if (!browser) return false;
  ComPtr<IShellView> view;
  if (FAILED(browser->QueryActiveShellView(&view)) || !view) return false;
  HWND view_window = nullptr;
  if (FAILED(view->GetWindow(&view_window)) || !view_window ||
      !IsWindow(view_window) || !IsWindowVisible(view_window)) {
    return false;
  }
  RECT bounds{};
  if (!GetWindowRect(view_window, &bounds) || IsRectEmpty(&bounds)) return false;
  const bool inside = PtInRect(&bounds, point) != FALSE;

  HWND top = GetAncestor(view_window, GA_ROOT);
  if (!top) return false;
  const bool desktop = IsDesktopClass(top);
  HWND under_top = GetAncestor(under, GA_ROOT);
  const bool under_desktop = IsDesktopClass(under_top);

  int distance = 0;
  if (IsDescendantOrSelf(view_window, under, &distance)) {
    if (!desktop && !inside) return false;
    if (desktop && inside) distance = 0;
    else if (desktop) distance = 1;
  } else if (desktop && under_desktop) {
    // WindowFromPoint may return a wallpaper WorkerW on another monitor, or
    // the desktop list window may live on the primary monitor while the drop
    // happens on a secondary one. The desktop namespace is shared, so the
    // desktop browser remains the right shell source/target.
    distance = inside ? 2 : 3;
  } else if (!desktop && top == under_top && inside) {
    // Windows 11 tabbed Explorer hosts XAML/DirectUI overlay HWNDs as siblings
    // of SHELLDLL_DefView inside the same CabinetWClass top-level window.
    distance = 2;
  } else {
    return false;
  }
  if (distance >= *best_distance) return false;

  DWORD process_id = 0;
  GetWindowThreadProcessId(top, &process_id);
  if (!process_id) return false;

  ShellHit candidate;
  candidate.view = std::move(view);
  candidate.view_window = view_window;
  candidate.top_window = top;
  candidate.process_id = process_id;
  candidate.desktop = desktop;
  *best = std::move(candidate);
  *best_distance = distance;
  return true;
}

bool ShellWindowAt(POINT point, ShellHit* hit) {
  if (!hit) return false;
  HWND under = WindowFromPoint(point);
  if (!under) return false;

  ComPtr<IShellWindows> windows;
  if (FAILED(CoCreateInstance(CLSID_ShellWindows, nullptr, CLSCTX_ALL,
                              IID_PPV_ARGS(&windows))) ||
      !windows) {
    return false;
  }

  ShellHit best;
  int best_distance = INT_MAX;
  long count = 0;
  if (SUCCEEDED(windows->get_Count(&count))) {
    for (long index = 0; index < count; ++index) {
      VARIANT item_index;
      VariantInit(&item_index);
      item_index.vt = VT_I4;
      item_index.lVal = index;
      ComPtr<IDispatch> dispatch;
      if (SUCCEEDED(windows->Item(item_index, dispatch.GetAddressOf())) &&
          dispatch) {
        ConsiderShellWindow(dispatch.Get(), point, under, &best, &best_distance);
      }
    }
  }

  // Some shells do not enumerate the desktop through Item(). FindWindowSW is
  // the documented desktop entry point and also works on Windows 11.
  VARIANT location;
  VariantInit(&location);
  location.vt = VT_I4;
  location.lVal = CSIDL_DESKTOP;
  VARIANT root;
  VariantInit(&root);
  long desktop_window = 0;
  ComPtr<IDispatch> desktop;
  if (SUCCEEDED(windows->FindWindowSW(&location, &root, SWC_DESKTOP,
                                      &desktop_window, SWFO_NEEDDISPATCH,
                                      desktop.GetAddressOf())) &&
      desktop) {
    ConsiderShellWindow(desktop.Get(), point, under, &best, &best_distance);
  }

  if (!best.view || best_distance == INT_MAX) return false;
  *hit = std::move(best);
  return true;
}

bool CurrentFolderPath(const ShellHit& hit, std::string* path) {
  if (!path) return false;
  ComPtr<IFolderView2> folder_view;
  if (hit.view && SUCCEEDED(hit.view.As(&folder_view)) && folder_view) {
    ComPtr<IShellFolder> folder;
    if (SUCCEEDED(folder_view->GetFolder(IID_PPV_ARGS(&folder))) && folder) {
      ComPtr<IPersistFolder2> persist;
      if (SUCCEEDED(folder.As(&persist)) && persist) {
        PIDLIST_ABSOLUTE folder_id = nullptr;
        if (SUCCEEDED(persist->GetCurFolder(&folder_id)) && folder_id) {
          wchar_t buffer[32768]{};
          bool resolved = SHGetPathFromIDListW(folder_id, buffer) != FALSE;
          if (!resolved || buffer[0] == L'\0') {
            PWSTR name = nullptr;
            if (SUCCEEDED(SHGetNameFromIDList(folder_id, SIGDN_FILESYSPATH,
                                              &name)) &&
                name) {
              const size_t length = wcslen(name);
              if (length < std::size(buffer)) {
                wmemcpy(buffer, name, length + 1);
                resolved = length > 0;
              }
              CoTaskMemFree(name);
            }
          }
          CoTaskMemFree(folder_id);
          if (resolved && IsRealDirectory(buffer)) {
            std::string utf8 = Utf8FromWide(buffer);
            if (!utf8.empty()) {
              *path = std::move(utf8);
              return true;
            }
          }
        }
      }
    }
  }

  if (hit.desktop) {
    *path = UserFolderPath(UserFolder::Desktop);
    return !path->empty();
  }
  return false;
}

std::vector<std::string> SelectedPathsAt(const ShellHit& hit) {
  if (!hit.view) return {};
  ComPtr<IFolderView2> folder_view;
  if (SUCCEEDED(hit.view.As(&folder_view)) && folder_view) {
    ComPtr<IShellItemArray> selection;
    if (SUCCEEDED(folder_view->GetSelection(FALSE, selection.GetAddressOf())) &&
        selection) {
      DWORD count = 0;
      if (SUCCEEDED(selection->GetCount(&count)) && count > 0) {
        if (count > static_cast<DWORD>(kMaxDropPaths)) return {};
        std::vector<std::string> paths;
        paths.reserve(static_cast<size_t>(count));
        for (DWORD index = 0; index < count; ++index) {
          ComPtr<IShellItem> item;
          if (FAILED(selection->GetItemAt(index, item.GetAddressOf())) || !item)
            return {};
          PWSTR raw = nullptr;
          if (FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &raw)) || !raw) {
            if (raw) CoTaskMemFree(raw);
            return {};
          }
          const std::wstring name(raw);
          CoTaskMemFree(raw);
          if (!IsExistingPath(name)) return {};
          std::string utf8 = Utf8FromWide(name);
          if (utf8.empty()) return {};
          paths.push_back(std::move(utf8));
        }
        if (!paths.empty()) return paths;
      }
    }
  }
  ComPtr<IDataObject> selection;
  if (SUCCEEDED(hit.view->GetItemObject(SVGIO_SELECTION, IID_PPV_ARGS(&selection))) &&
      selection && HasHDrop(selection.Get())) {
    std::vector<std::string> paths;
    if (ReadHDropPaths(selection.Get(), &paths)) return paths;
  }
  return {};
}

bool PointHitsAnyItem(const ShellHit& hit, POINT point) {
  ComPtr<IFolderView2> folder_view;
  // UIA already identified a background hit. Only a positive item hit can
  // override it: virtualized Explorer views may provide no positions at all.
  if (!hit.view || FAILED(hit.view.As(&folder_view)) || !folder_view) return false;
  int count = 0;
  if (FAILED(folder_view->ItemCount(SVGIO_ALLVIEW, &count)) || count <= 0) return false;

  FOLDERVIEWMODE mode = FVM_AUTO;
  int icon_size = 0;
  if (FAILED(folder_view->GetViewModeAndIconSize(&mode, &icon_size))) {
    mode = FVM_AUTO;
  }
  if (icon_size <= 0) icon_size = 16;
  POINT spacing{};
  if (FAILED(folder_view->GetSpacing(&spacing))) spacing = {};
  const int cell_width = (std::max)(icon_size, static_cast<int>(spacing.x));
  const int cell_height = (std::max)(icon_size, static_cast<int>(spacing.y));
  const int row_height = (std::max)(cell_height, icon_size + 8);
  RECT view_bounds{};
  if (!GetWindowRect(hit.view_window, &view_bounds)) return false;

  const auto deadline =
      std::chrono::steady_clock::now() +
      std::chrono::milliseconds(kMaxItemScanMilliseconds);
  for (int index = 0; index < count; ++index) {
    if ((index & 31) == 0 && std::chrono::steady_clock::now() > deadline) break;
    PITEMID_CHILD item = nullptr;
    if (FAILED(folder_view->Item(index, &item)) || !item) continue;
    POINT position{-1, -1};
    const HRESULT result = folder_view->GetItemPosition(item, &position);
    CoTaskMemFree(item);
    if (FAILED(result) || position.x < 0 || position.y < 0) continue;
    POINT screen = position;
    if (!ClientToScreen(hit.view_window, &screen)) continue;

    RECT cell{};
    if (mode == FVM_DETAILS || mode == FVM_CONTENT) {
      // Details/content rows are clickable across the whole view width.
      cell = {view_bounds.left, screen.y, view_bounds.right, screen.y + row_height};
    } else if (mode == FVM_LIST) {
      cell = {screen.x, screen.y,
              screen.x + (std::max)(cell_width, icon_size + 40),
              screen.y + row_height};
    } else {
      // Icon, thumbnail, tile and auto layouts include a label below the icon.
      cell = {screen.x, screen.y,
              screen.x + (std::max)(cell_width, icon_size + 16),
              screen.y + (std::max)(row_height, icon_size + 24)};
    }
    if (PtInRect(&cell, point)) return true;
  }
  return false;
}

// ------------------------------------------------------------------- UIA hit

struct ElementInfo {
  CONTROLTYPEID type = 0;
  std::wstring name;
  RECT bounds{};
  int process_id = 0;
};

ComPtr<IUIAutomation> CreateAutomation() {
  ComPtr<IUIAutomation> automation;
  HRESULT result = CoCreateInstance(__uuidof(CUIAutomation8), nullptr,
                                    CLSCTX_INPROC_SERVER,
                                    IID_PPV_ARGS(&automation));
  if (FAILED(result) || !automation) {
    result = CoCreateInstance(__uuidof(CUIAutomation), nullptr,
                              CLSCTX_INPROC_SERVER,
                              IID_PPV_ARGS(&automation));
  }
  if (FAILED(result) || !automation) return nullptr;
  ComPtr<IUIAutomation2> timed;
  if (SUCCEEDED(automation.As(&timed)) && timed) {
    timed->put_ConnectionTimeout(500);
    timed->put_TransactionTimeout(500);
  }
  return automation;
}

bool ReadElement(IUIAutomationElement* element, ElementInfo* info) {
  if (!element || !info) return false;
  CONTROLTYPEID type = 0;
  if (FAILED(element->get_CurrentControlType(&type))) return false;
  info->type = type;
  info->name.clear();
  BSTR name = nullptr;
  if (SUCCEEDED(element->get_CurrentName(&name)) && name) {
    info->name.assign(name, SysStringLen(name));
    SysFreeString(name);
  }
  info->bounds = {};
  element->get_CurrentBoundingRectangle(&info->bounds);
  info->process_id = 0;
  element->get_CurrentProcessId(&info->process_id);
  return true;
}

bool IsItemType(CONTROLTYPEID type) {
  return type == UIA_ListItemControlTypeId || type == UIA_DataItemControlTypeId;
}

bool IsListContainerType(CONTROLTYPEID type) {
  return type == UIA_ListControlTypeId || type == UIA_DataGridControlTypeId ||
         type == UIA_TableControlTypeId || type == UIA_DocumentControlTypeId;
}

bool IsBackgroundType(CONTROLTYPEID type) {
  return IsListContainerType(type) || type == UIA_PaneControlTypeId ||
         type == UIA_GroupControlTypeId || type == UIA_CustomControlTypeId;
}

enum class PointTarget { None, Item, Background };

PointTarget ClassifyPoint(IUIAutomation* automation, POINT point, int shell_process,
                          ElementInfo* item) {
  if (!automation || !item) return PointTarget::None;
  ComPtr<IUIAutomationElement> element;
  if (FAILED(automation->ElementFromPoint(point, element.GetAddressOf())) ||
      !element) {
    return PointTarget::None;
  }
  ElementInfo first;
  if (!ReadElement(element.Get(), &first) || first.process_id != shell_process) {
    return PointTarget::None;
  }

  const auto hit_type = first.type;
  bool saw_list = false;
  ComPtr<IUIAutomationTreeWalker> walker;
  for (int depth = 0; depth < kMaxElementWalk; ++depth) {
    if (IsItemType(first.type)) {
      *item = std::move(first);
      return PointTarget::Item;
    }
    // A tree item in the navigation pane has no trustworthy filesystem path.
    if (first.type == UIA_TreeItemControlTypeId) return PointTarget::None;
    if (IsListContainerType(first.type)) {
      saw_list = true;
      break;
    }
    if (!walker) automation->get_ControlViewWalker(walker.GetAddressOf());
    ComPtr<IUIAutomationElement> parent;
    if (!walker || FAILED(walker->GetParentElement(element.Get(), parent.GetAddressOf())) ||
        !parent) break;
    // UIA's desktop root may belong to a different process. Stop at that
    // boundary without discarding the verified Explorer hit below it.
    if (!ReadElement(parent.Get(), &first) || first.process_id != shell_process) break;
    element = std::move(parent);
  }

  if (IsBackgroundType(hit_type)) return PointTarget::Background;
  if (saw_list && (hit_type == UIA_TextControlTypeId ||
                   hit_type == UIA_ImageControlTypeId)) {
    // Empty-folder text and decorative images are part of the list background.
    return PointTarget::Background;
  }
  // Buttons, headers, scrollbars, edit boxes and overlays are not drop targets.
  return PointTarget::None;
}

PITEMID_CHILD FindChildByName(IShellFolder* folder, const std::wstring& wanted) {
  if (!folder || wanted.empty()) return nullptr;
  DWORD flags = SHCONTF_FOLDERS | SHCONTF_NONFOLDERS | SHCONTF_INCLUDEHIDDEN;
#ifdef SHCONTF_INCLUDESUPERHIDDEN
  flags |= SHCONTF_INCLUDESUPERHIDDEN;
#endif
  ComPtr<IEnumIDList> items;
  if (FAILED(folder->EnumObjects(nullptr, static_cast<SHCONTF>(flags), &items)) ||
      !items) {
    return nullptr;
  }

  const bool wanted_has_dot = wanted.find(L'.') != std::wstring::npos;
  PITEMID_CHILD exact = nullptr;
  PITEMID_CHILD stem_match = nullptr;
  const auto deadline =
      std::chrono::steady_clock::now() +
      std::chrono::milliseconds(kMaxItemScanMilliseconds);
  int visited = 0;
  for (;;) {
    LPITEMIDLIST raw = nullptr;
    ULONG fetched = 0;
    const HRESULT next = items->Next(1, &raw, &fetched);
    if (FAILED(next) || fetched != 1 || !raw) {
      if (raw) CoTaskMemFree(raw);
      break;
    }
    if ((++visited & 63) == 0 && std::chrono::steady_clock::now() > deadline) {
      CoTaskMemFree(raw);
      if (exact) CoTaskMemFree(exact);
      if (stem_match) CoTaskMemFree(stem_match);
      return nullptr;
    }

    const std::wstring in_folder = DisplayName(folder, raw, SHGDN_INFOLDER);
    const std::wstring normal = DisplayName(folder, raw, SHGDN_NORMAL);
    if (EqualsName(in_folder, wanted) || EqualsName(normal, wanted)) {
      if (exact) {
        // Duplicate display names cannot be resolved safely.
        CoTaskMemFree(raw);
        CoTaskMemFree(exact);
        if (stem_match) CoTaskMemFree(stem_match);
        return nullptr;
      }
      exact = raw;
      break;
    }

    if (!wanted_has_dot) {
      // Explorer hides known extensions by default, while SHGDN_FORPARSING
      // keeps the real name. A unique stem match still identifies the item.
      const std::wstring parsing = DisplayName(folder, raw, SHGDN_FORPARSING);
      bool stem_matches = false;
      if (!parsing.empty()) {
        std::wstring file_name = PathFindFileNameW(parsing.c_str());
        PathRemoveExtensionW(file_name.data());
        stem_matches = EqualsName(file_name, wanted);
      }
      if (stem_matches) {
        if (stem_match) {
          // Two files differ only by a hidden extension.
          CoTaskMemFree(raw);
          CoTaskMemFree(stem_match);
          if (exact) CoTaskMemFree(exact);
          return nullptr;
        }
        stem_match = raw;
        continue;
      }
    }
    CoTaskMemFree(raw);
  }

  if (exact) {
    if (stem_match) CoTaskMemFree(stem_match);
    return exact;
  }
  return stem_match;
}

std::string ItemPathAt(const ShellHit& hit, const ElementInfo& target,
                       bool require_directory) {
  ComPtr<IFolderView2> folder_view;
  if (!hit.view || FAILED(hit.view.As(&folder_view)) || !folder_view) return {};
  ComPtr<IShellFolder> folder;
  if (FAILED(folder_view->GetFolder(IID_PPV_ARGS(&folder))) || !folder) return {};

  PITEMID_CHILD chosen = nullptr;
  bool name_matched = false;
  int near_candidates = 0;
  int count = 0;
  if (SUCCEEDED(folder_view->ItemCount(SVGIO_ALLVIEW, &count)) && count > 0) {
    const bool has_bounds = target.bounds.right > target.bounds.left &&
                            target.bounds.bottom > target.bounds.top;
    RECT expanded = target.bounds;
    if (has_bounds) InflateRect(&expanded, 6, 6);
    double best_distance = 1.0e18;
    const auto deadline =
        std::chrono::steady_clock::now() +
        std::chrono::milliseconds(kMaxItemScanMilliseconds);

    for (int index = 0; index < count; ++index) {
      if ((index & 31) == 0 && std::chrono::steady_clock::now() > deadline) break;
      PITEMID_CHILD item = nullptr;
      if (FAILED(folder_view->Item(index, &item)) || !item) continue;
      POINT position{-1, -1};
      const HRESULT result = folder_view->GetItemPosition(item, &position);
      if (FAILED(result) || position.x < 0 || position.y < 0) {
        CoTaskMemFree(item);
        continue;
      }
      POINT screen = position;
      if (!ClientToScreen(hit.view_window, &screen)) {
        CoTaskMemFree(item);
        continue;
      }

      if (!has_bounds || !PtInRect(&expanded, screen)) {
        CoTaskMemFree(item);
        continue;
      }
      ++near_candidates;

      const std::wstring display = DisplayName(folder.Get(), item, SHGDN_INFOLDER);
      if (!target.name.empty() && EqualsName(display, target.name)) {
        if (chosen) CoTaskMemFree(chosen);
        chosen = item;
        name_matched = true;
        break;
      }
      const double distance = std::abs(double(screen.x - target.bounds.left)) +
                              std::abs(double(screen.y - target.bounds.top));
      if (!chosen || distance < best_distance) {
        if (chosen) CoTaskMemFree(chosen);
        chosen = item;
        best_distance = distance;
      } else {
        CoTaskMemFree(item);
      }
    }
  }

  if (chosen && !name_matched && near_candidates > 1) {
    // Several items share the UIA rectangle and the name did not disambiguate;
    // never guess a destination.
    CoTaskMemFree(chosen);
    chosen = nullptr;
  }
  if (!chosen && !target.name.empty()) {
    chosen = FindChildByName(folder.Get(), target.name);
    if (!chosen && hit.desktop) {
      // A per-monitor desktop view may not expose icons from another monitor.
      // The desktop namespace still knows every real desktop item.
      ComPtr<IShellFolder> desktop_folder;
      if (SUCCEEDED(SHGetDesktopFolder(desktop_folder.GetAddressOf())) &&
          desktop_folder) {
        chosen = FindChildByName(desktop_folder.Get(), target.name);
        if (chosen) folder = std::move(desktop_folder);
      }
    }
  }
  if (!chosen) return {};

  std::string path;
  const bool resolved = PathForItem(folder.Get(), chosen, require_directory, &path);
  CoTaskMemFree(chosen);
  return resolved ? path : std::string();
}

// --------------------------------------------------------------- native menu

enum class MenuChoice { Cancel, Copy, Move };

MenuChoice ShowOperationMenu(HWND owner, POINT at, bool chinese) {
  HMENU menu = CreatePopupMenu();
  if (!menu) return MenuChoice::Cancel;
  AppendMenuW(menu, MF_STRING, 1, chinese ? L"复制到当前位置" : L"Copy here");
  AppendMenuW(menu, MF_STRING, 2, chinese ? L"移动到当前位置" : L"Move here");
  AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
  AppendMenuW(menu, MF_STRING, 3, chinese ? L"取消" : L"Cancel");
  SetMenuDefaultItem(menu, 1, FALSE);

  // A menu opened while another application is foreground does not dismiss on
  // an outside click; the drag gesture began in the stream window, so making
  // it the owner is not a focus change the user did not already initiate.
  if (owner && IsWindow(owner) && IsWindowVisible(owner) &&
      GetForegroundWindow() != owner) {
    SetForegroundWindow(owner);
  }
  const UINT command = TrackPopupMenuEx(
      menu,
      TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON | TPM_LEFTALIGN | TPM_TOPALIGN,
      at.x, at.y, owner, nullptr);
  DestroyMenu(menu);
  if (owner && IsWindow(owner)) PostMessageW(owner, WM_NULL, 0, 0);

  switch (command) {
    case 1:
      return MenuChoice::Copy;
    case 2:
      return MenuChoice::Move;
    default:
      return MenuChoice::Cancel;
  }
}

// --------------------------------------------------------------- drop target

class DropState : public std::enable_shared_from_this<DropState> {
 public:
  DropState(HWND view, std::shared_ptr<const DropCallbacks> callbacks)
      : view_(view),
        callbacks_(std::move(callbacks)),
        ui_thread_(GetCurrentThreadId()) {}

  ~DropState() { Shutdown(); }

  DropState(const DropState&) = delete;
  DropState& operator=(const DropState&) = delete;

  DWORD ui_thread() const { return ui_thread_; }

  void AttachHelper(HWND helper) {
    if (GetCurrentThreadId() == ui_thread_) helper_ = helper;
  }

  static bool EnsureHelperClass() {
    static const bool ready = [] {
      WNDCLASSEXW window_class{};
      window_class.cbSize = sizeof(window_class);
      window_class.lpfnWndProc = &DropState::HelperProc;
      window_class.hInstance = GetModuleHandleW(nullptr);
      window_class.lpszClassName = kHelperClass;
      if (RegisterClassExW(&window_class)) return true;
      // Every stream window registers the same class; only the first call
      // creates it.
      return GetLastError() == ERROR_CLASS_ALREADY_EXISTS;
    }();
    return ready;
  }

  static HWND CreateHelper(DropState* state) {
    if (!state || !EnsureHelperClass()) return nullptr;
    return CreateWindowExW(0, kHelperClass, L"", 0, 0, 0, 0, 0, HWND_MESSAGE,
                           nullptr, GetModuleHandleW(nullptr), state);
  }

  static LRESULT CALLBACK HelperProc(HWND window, UINT message, WPARAM wparam,
                                     LPARAM lparam) {
    if (message == WM_NCCREATE) {
      auto* state =
          static_cast<DropState*>(reinterpret_cast<CREATESTRUCTW*>(lparam)->lpCreateParams);
      SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(state));
      return DefWindowProcW(window, message, wparam, lparam);
    }
    auto* state =
        reinterpret_cast<DropState*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (message == kDestroyHelperMessage && state) {
      state->DestroyHelperOnUi();
      return 0;
    }
    if (message == WM_TIMER && state && wparam == kExportTimerId) {
      auto self = state->shared_from_this();
      self->Tick();
      return 0;
    }
    if (message == WM_NCDESTROY) {
      SetWindowLongPtrW(window, GWLP_USERDATA, 0);
    }
    return DefWindowProcW(window, message, wparam, lparam);
  }

  void Arm(bool secondary, std::function<void()> left_stream,
           std::function<void(std::string, Operation)> finished) {
    if (shutdown_ || GetCurrentThreadId() != ui_thread_ || !helper_) return;

    // A new arm supersedes whatever was being observed without inventing a
    // completion for the old gesture; CancelExport is the explicit silent end.
    if (menu_open_) {
      cancel_requested_ = true;
      EndMenu();
    }
    ++generation_;
    armed_ = true;
    exported_ = false;
    secondary_ = secondary;
    menu_open_ = false;
    cancel_requested_ = false;
    button_vk_ = secondary ? VK_RBUTTON : VK_LBUTTON;
    left_ = left_stream ? std::make_shared<std::function<void()>>(std::move(left_stream))
                        : nullptr;
    finished_ =
        finished ? std::make_shared<std::function<void(std::string, Operation)>>(
                       std::move(finished))
                 : nullptr;

    KillTimer(helper_, kExportTimerId);
    if (!SetTimer(helper_, kExportTimerId, kExportPollMs, nullptr)) {
      LOG_WARN("Windows shell file drag: SetTimer failed");
      armed_ = false;
      auto completion = finished_;
      finished_.reset();
      left_.reset();
      if (completion && *completion) {
        (*completion)(std::string(), Operation::Cancel);
      }
    }
  }

  void CancelExport() {
    if (GetCurrentThreadId() != ui_thread_) return;
    if (!armed_ && !menu_open_ && !left_ && !finished_) return;
    ++generation_;
    armed_ = false;
    exported_ = false;
    cancel_requested_ = true;
    if (menu_open_) EndMenu();
    menu_open_ = false;
    if (helper_) KillTimer(helper_, kExportTimerId);
    left_.reset();
    finished_.reset();
  }

  void DestroyHelperOnUi() {
    if (GetCurrentThreadId() != ui_thread_) return;
    if (menu_open_) {
      cancel_requested_ = true;
      EndMenu();
    }
    menu_open_ = false;
    if (helper_) {
      KillTimer(helper_, kExportTimerId);
      HWND helper = helper_;
      helper_ = nullptr;
      DestroyWindow(helper);
    }
  }

  void Shutdown() {
    if (shutdown_) return;
    if (GetCurrentThreadId() == ui_thread_) {
      ++generation_;
      armed_ = false;
      exported_ = false;
      cancel_requested_ = true;
      DestroyHelperOnUi();
    } else {
      // Destruction is required on the UI thread because RevokeDragDrop is
      // apartment-affine. If the state is released early, still tear down the
      // timer window on its owner thread so no WM_TIMER can reach dead state.
      if (helper_) {
        SendMessageW(helper_, kDestroyHelperMessage, 0, 0);
        helper_ = nullptr;
      }
      ++generation_;
      armed_ = false;
      exported_ = false;
      cancel_requested_ = true;
    }
    left_.reset();
    finished_.reset();
    callbacks_.reset();
    shutdown_ = true;
    view_ = nullptr;
  }

  HRESULT DragEnter(IDataObject* data, DWORD keys, POINTL point, DWORD* effect) {
    if (!effect) return E_POINTER;
    *effect = DROPEFFECT_NONE;
    drag_has_files_ = false;
    drop_active_ = false;
    if (shutdown_ || GetCurrentThreadId() != ui_thread_ || !IsWindow(view_)) {
      return S_OK;
    }
    auto callbacks = callbacks_;
    if (!callbacks || !callbacks->accepts || !HasHDrop(data)) return S_OK;
    drag_has_files_ = true;

    float x = 0.0f;
    float y = 0.0f;
    if (!ToViewLogical(view_, point, &x, &y)) return S_OK;
    drag_secondary_ = (keys & MK_RBUTTON) != 0 ||
                      (GetAsyncKeyState(VK_RBUTTON) & 0x8000) != 0;
    bool accepted = false;
    try {
      accepted = callbacks->accepts(x, y);
    } catch (...) {
      accepted = false;
    }
    if (shutdown_ || !accepted) return S_OK;
    drop_active_ = true;
    *effect = DROPEFFECT_COPY;
    return S_OK;
  }

  HRESULT DragOver(DWORD keys, POINTL point, DWORD* effect) {
    if (!effect) return E_POINTER;
    *effect = DROPEFFECT_NONE;
    if (shutdown_ || !drag_has_files_ || GetCurrentThreadId() != ui_thread_) {
      return S_OK;
    }
    auto callbacks = callbacks_;
    if (!callbacks || !callbacks->accepts) {
      drop_active_ = false;
      return S_OK;
    }
    if ((keys & MK_RBUTTON) != 0 ||
        (GetAsyncKeyState(VK_RBUTTON) & 0x8000) != 0) {
      drag_secondary_ = true;
    }
    float x = 0.0f;
    float y = 0.0f;
    bool accepted = ToViewLogical(view_, point, &x, &y);
    if (accepted) {
      try {
        accepted = callbacks->accepts(x, y);
      } catch (...) {
        accepted = false;
      }
    }
    accepted = accepted && !shutdown_;
    drop_active_ = accepted;
    if (accepted) *effect = DROPEFFECT_COPY;
    return S_OK;
  }

  bool Drop(IDataObject* data, DWORD keys, POINTL point, DWORD* effect) {
    if (GetCurrentThreadId() != ui_thread_) {
      drop_active_ = false;
      drag_has_files_ = false;
      return false;
    }
    const bool active = drop_active_ || drag_has_files_;
    drop_active_ = false;
    drag_has_files_ = false;
    if (shutdown_ || !active || !IsWindow(view_)) return false;

    auto callbacks = callbacks_;
    if (!callbacks || !callbacks->dropped) return false;
    float x = 0.0f;
    float y = 0.0f;
    if (!ToViewLogical(view_, point, &x, &y)) return false;
    bool accepted = false;
    if (callbacks->accepts) {
      try {
        accepted = callbacks->accepts(x, y);
      } catch (...) {
        accepted = false;
      }
    }
    if (!accepted || shutdown_) return false;

    // This viewport owns the drop even when the user cancels or the queue
    // rejects it. Never let the underlying target report success instead.
    std::vector<std::string> paths;
    if (!ReadHDropPaths(data, &paths) || paths.empty()) return true;
    const bool secondary =
        drag_secondary_ || (keys & MK_RBUTTON) != 0 ||
        (GetAsyncKeyState(VK_RBUTTON) & 0x8000) != 0;
    const bool can_move = secondary && CanChooseMove();
    if (shutdown_) return true;
    Operation operation = Operation::Copy;
    if (can_move) {
      const MenuChoice choice = ShowOperationMenu(view_, POINT{point.x, point.y}, callbacks->chinese);
      if (choice == MenuChoice::Cancel || shutdown_) return true;
      operation = choice == MenuChoice::Move ? Operation::Move : Operation::Copy;
    }
    // The shell must never delete the source before the remote side confirms
    // the final write, even when the user chose Move.
    try {
      if (callbacks->dropped(std::move(paths), x, y, operation)) *effect = DROPEFFECT_COPY;
    } catch (...) {
      LOG_WARN("Windows shell file drag: drop callback failed");
    }
    return true;
  }

  void DragLeave() {
    drop_active_ = false;
    drag_has_files_ = false;
  }

  // Elevated (High-IL) fallback for drops from Medium-IL Windows Explorer,
  // where Windows UIPI blocks OLE IDropTarget COM marshalling with a forbidden
  // cursor while allowing WM_DROPFILES via ChangeWindowMessageFilterEx.
  bool HandleDropFiles(HDROP drop) {
    if (!drop || shutdown_ || GetCurrentThreadId() != ui_thread_ ||
        !IsWindow(view_)) {
      return false;
    }
    auto callbacks = callbacks_;
    if (!callbacks || !callbacks->dropped) return false;
    POINT client{};
    if (!DragQueryPoint(drop, &client)) {
      if (!GetCursorPos(&client) || !ScreenToClient(view_, &client)) {
        return false;
      }
    }
    const float scale = static_cast<float>(DpiForWindow(view_)) / 96.0f;
    if (!std::isfinite(scale) || scale <= 0.0f) return false;
    const float x = static_cast<float>(client.x) / scale;
    const float y = static_cast<float>(client.y) / scale;
    if (callbacks->accepts) {
      bool accepted = false;
      try {
        accepted = callbacks->accepts(x, y);
      } catch (...) {
        accepted = false;
      }
      if (!accepted || shutdown_) return false;
    }
    const UINT count = DragQueryFileW(drop, 0xFFFFFFFFu, nullptr, 0);
    if (count == 0 || count > kMaxDropPaths) return false;
    std::vector<std::string> paths;
    paths.reserve(count);
    for (UINT i = 0; i < count; ++i) {
      const UINT chars = DragQueryFileW(drop, i, nullptr, 0);
      if (chars == 0 || chars > 32768) continue;
      std::wstring wide(chars + 1, L'\0');
      const UINT copied = DragQueryFileW(drop, i, wide.data(), chars + 1);
      if (copied == 0) continue;
      wide.resize(copied);
      if (!IsExistingPath(wide)) continue;
      std::string utf8 = Utf8FromWide(wide);
      if (!utf8.empty()) paths.push_back(std::move(utf8));
    }
    if (paths.empty() || shutdown_) return false;
    try {
      return callbacks->dropped(std::move(paths), x, y, Operation::Copy);
    } catch (...) {
      LOG_WARN("Windows shell file drag: WM_DROPFILES callback failed");
      return false;
    }
  }

  bool CanChooseMove() {
    auto callbacks = callbacks_;
    if (!callbacks) return false;
    if (!callbacks->can_choose_move) return true;  // embedders/tests without policy
    try {
      return callbacks->can_choose_move();
    } catch (...) {
      return false;
    }
  }

  void Tick() {
    if (!armed_ || shutdown_ || GetCurrentThreadId() != ui_thread_) return;
    const uint64_t generation = generation_;
    if (!IsWindow(view_)) {
      CancelSilently();
      return;
    }
    const HWND root = GetAncestor(view_, GA_ROOT);
    if (!root || !IsWindowVisible(view_) || IsIconic(root)) {
      FinishEmpty();
      return;
    }

    POINT cursor{};
    if (!GetCursorPos(&cursor)) return;

    const SHORT escape = GetAsyncKeyState(VK_ESCAPE);
    if ((escape & 0x8000) != 0) {
      FinishEmpty();
      return;
    }

    const bool down = (GetAsyncKeyState(button_vk_) & 0x8000) != 0;
    // The Flutter view is a child HWND. A letterbox or toolbar can end the
    // video gesture, but only a release outside Farlink may save a file.
    const bool inside_window = IsPointInsideWindow(root, cursor);
    bool inside_stream = inside_window && IsPointInsideWindow(view_, cursor);
    if (inside_stream && !exported_) {
      auto callbacks = callbacks_;
      float x = 0, y = 0;
      if (callbacks && callbacks->accepts &&
          ToViewLogical(view_, POINTL{cursor.x, cursor.y}, &x, &y)) {
        try {
          inside_stream = callbacks->accepts(x, y);
        } catch (...) {
          FinishEmpty();
          return;
        }
        if (shutdown_ || generation_ != generation || !armed_) return;
      }
    }
    if (!exported_ && !inside_stream) {
      exported_ = true;
      auto release_remote = left_;
      if (release_remote && *release_remote) {
        (*release_remote)();
      }
      if (shutdown_ || generation_ != generation || !armed_) return;
    }

    if (down) return;
    if (inside_window) {
      FinishEmpty(Operation::ReleasedInside);
      return;
    }
    FinishOverFolder(cursor);
  }

  void FinishEmpty(Operation operation = Operation::Cancel) {
    ++generation_;
    if (helper_) KillTimer(helper_, kExportTimerId);
    armed_ = false;
    exported_ = false;
    auto completion = finished_;
    finished_.reset();
    left_.reset();
    if (completion && *completion) {
      (*completion)(std::string(), operation);
    }
  }

  void FinishOverFolder(POINT release) {
    const uint64_t generation = ++generation_;
    if (helper_) KillTimer(helper_, kExportTimerId);
    armed_ = false;
    exported_ = false;
    auto completion = finished_;
    auto callbacks = callbacks_;
    finished_.reset();
    left_.reset();
    if (!completion || !*completion) return;

    const bool secondary = secondary_;
    bool can_move = false;
    bool chinese = false;
    if (callbacks) {
      chinese = callbacks->chinese;
      // Policy callbacks are supplied by the UI layer. Treat a throwing or
      // unavailable policy as copy-only rather than unwinding the OLE drag
      // callback on the shell thread.
      can_move = CanChooseMove();
    }
    if (shutdown_ || generation_ != generation) return;

    const auto target = ResolveDropDirectory(
        DirectoryAt(Point{static_cast<double>(release.x), static_cast<double>(release.y)}),
        UserFolderPath);
    std::string directory = Utf8FromWide(target.native());
    if (shutdown_ || generation_ != generation) return;
    if (directory.empty()) {
      (*completion)(std::string(), Operation::Cancel);
      return;
    }

    if (!secondary || !can_move) {
      (*completion)(std::move(directory), Operation::Copy);
      return;
    }
    if (!IsWindow(view_)) {
      (*completion)(std::string(), Operation::Cancel);
      return;
    }

    menu_open_ = true;
    const MenuChoice choice = ShowOperationMenu(view_, release, chinese);
    menu_open_ = false;
    if (shutdown_ || generation_ != generation || cancel_requested_) return;
    if (choice == MenuChoice::Cancel) {
      (*completion)(std::string(), Operation::Cancel);
      return;
    }
    (*completion)(std::move(directory),
                  choice == MenuChoice::Move ? Operation::Move : Operation::Copy);
  }

  void CancelSilently() {
    ++generation_;
    if (helper_) KillTimer(helper_, kExportTimerId);
    armed_ = false;
    exported_ = false;
    left_.reset();
    finished_.reset();
  }

  HWND view_ = nullptr;
  HWND helper_ = nullptr;
  std::shared_ptr<const DropCallbacks> callbacks_;
  const DWORD ui_thread_;

  // Export gesture, UI thread only.
  bool armed_ = false;
  bool exported_ = false;
  bool secondary_ = false;
  bool menu_open_ = false;
  bool cancel_requested_ = false;
  bool shutdown_ = false;
  uint64_t generation_ = 0;
  DWORD button_vk_ = 0;
  std::shared_ptr<std::function<void()>> left_;
  std::shared_ptr<std::function<void(std::string, Operation)>> finished_;

  // OLE drag state, UI thread only.
  bool drag_has_files_ = false;
  bool drop_active_ = false;
  bool drag_secondary_ = false;
};

class OleDropTarget final : public IDropTarget {
 public:
  OleDropTarget(std::shared_ptr<DropState> state, ComPtr<IDropTarget> previous)
      : state_(std::move(state)), previous_(std::move(previous)) {}

  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** out) override {
    if (!out) return E_POINTER;
    *out = nullptr;
    if (iid == IID_IUnknown || iid == IID_IDropTarget) {
      *out = static_cast<IDropTarget*>(this);
      AddRef();
      return S_OK;
    }
    return E_NOINTERFACE;
  }

  ULONG STDMETHODCALLTYPE AddRef() override { return ++references_; }

  ULONG STDMETHODCALLTYPE Release() override {
    const ULONG remaining = --references_;
    if (!remaining) delete this;
    return remaining;
  }

  HRESULT STDMETHODCALLTYPE DragEnter(IDataObject* data, DWORD keys, POINTL point,
                                      DWORD* effect) override {
    if (!effect) return E_POINTER;
    *effect = DROPEFFECT_NONE;
    previous_active_ = false;
    HRESULT own_result = S_OK;
    if (state_) {
      own_result = state_->DragEnter(data, keys, point, effect);
      if (FAILED(own_result)) return own_result;
    }
    if (previous_) {
      DWORD previous_effect = DROPEFFECT_NONE;
      const HRESULT previous_result = previous_->DragEnter(data, keys, point,
                                                           &previous_effect);
      previous_active_ = true;
      if (*effect == DROPEFFECT_NONE) *effect = previous_effect;
      if (FAILED(previous_result) && *effect == DROPEFFECT_NONE) return previous_result;
    }
    return own_result;
  }

  HRESULT STDMETHODCALLTYPE DragOver(DWORD keys, POINTL point,
                                     DWORD* effect) override {
    if (!effect) return E_POINTER;
    *effect = DROPEFFECT_NONE;
    HRESULT own_result = S_OK;
    if (state_) {
      own_result = state_->DragOver(keys, point, effect);
      if (FAILED(own_result)) return own_result;
    }
    if (previous_active_ && previous_) {
      DWORD previous_effect = DROPEFFECT_NONE;
      const HRESULT previous_result = previous_->DragOver(keys, point, &previous_effect);
      if (*effect == DROPEFFECT_NONE) *effect = previous_effect;
      if (FAILED(previous_result) && *effect == DROPEFFECT_NONE) return previous_result;
    }
    return own_result;
  }

  HRESULT STDMETHODCALLTYPE DragLeave() override {
    if (previous_active_ && previous_) previous_->DragLeave();
    previous_active_ = false;
    if (state_) state_->DragLeave();
    return S_OK;
  }

  HRESULT STDMETHODCALLTYPE Drop(IDataObject* data, DWORD keys, POINTL point,
                                 DWORD* effect) override {
    if (!effect) return E_POINTER;
    *effect = DROPEFFECT_NONE;
    if (state_ && state_->Drop(data, keys, point, effect)) {
      if (previous_active_ && previous_) previous_->DragLeave();
      previous_active_ = false;
      return S_OK;
    }
    if (previous_active_ && previous_) {
      DWORD previous_effect = DROPEFFECT_NONE;
      const HRESULT result = previous_->Drop(data, keys, point, &previous_effect);
      previous_active_ = false;
      *effect = previous_effect;
      return result;
    }
    previous_active_ = false;
    return S_OK;
  }

 private:
  std::shared_ptr<DropState> state_;
  ComPtr<IDropTarget> previous_;
  std::atomic<ULONG> references_{1};
  bool previous_active_ = false;
};

class WinDropTarget final : public DropTarget {
 public:
  ~WinDropTarget() override {
    const bool on_ui = !state_ || GetCurrentThreadId() == state_->ui_thread();
    if (state_) state_->Shutdown();
    if (view_ && IsWindow(view_)) {
      if (!on_ui) {
        LOG_WARN("Windows shell file drag: drop target destroyed off the UI "
                 "thread; leaving it inert until the window closes");
      } else {
        if (wm_drop_files_) {
          DragAcceptFiles(view_, FALSE);
          if (original_wndproc_ &&
              reinterpret_cast<WNDPROC>(GetWindowLongPtrW(view_, GWLP_WNDPROC)) ==
                  &DropFilesWndProc) {
            SetWindowLongPtrW(view_, GWLP_WNDPROC,
                              reinterpret_cast<LONG_PTR>(original_wndproc_));
          }
          RemovePropW(view_, kDropFilesStateProp);
          RemovePropW(view_, kDropFilesProcProp);
          if (root_view_ && root_view_ != view_ && IsWindow(root_view_)) {
            DragAcceptFiles(root_view_, FALSE);
            if (original_root_wndproc_ &&
                reinterpret_cast<WNDPROC>(GetWindowLongPtrW(root_view_, GWLP_WNDPROC)) ==
                    &DropFilesWndProc) {
              SetWindowLongPtrW(root_view_, GWLP_WNDPROC,
                                reinterpret_cast<LONG_PTR>(original_root_wndproc_));
            }
            RemovePropW(root_view_, kDropFilesStateProp);
            RemovePropW(root_view_, kDropFilesProcProp);
          }
          if (previous_) {
            RegisterDragDrop(view_, previous_.Get());
          }
        } else if (registered_) {
          const HRESULT revoked = RevokeDragDrop(view_);
          if (FAILED(revoked)) {
            LOG_WARN("Windows shell file drag: RevokeDragDrop failed (0x{:08x})",
                     static_cast<unsigned>(revoked));
          } else if (previous_) {
            const HRESULT restored = RegisterDragDrop(view_, previous_.Get());
            if (FAILED(restored)) {
              LOG_WARN("Windows shell file drag: restoring the previous drop target "
                       "failed (0x{:08x})",
                       static_cast<unsigned>(restored));
            }
          }
        }
      }
    }
    ole_target_.Reset();
    previous_.Reset();
    if (ole_initialized_ && on_ui) OleUninitialize();
  }

  void ArmExport(bool secondary, std::function<void()> left_stream,
                 std::function<void(std::string, Operation)> finished) override {
    if (state_) state_->Arm(secondary, std::move(left_stream), std::move(finished));
  }

  void CancelExport() override {
    if (state_) state_->CancelExport();
  }

  static std::unique_ptr<DropTarget> Create(HWND view, DropCallbacks callbacks);

 private:
  static constexpr wchar_t kDropFilesStateProp[] = L"FarlinkDropFilesState";
  static constexpr wchar_t kDropFilesProcProp[] = L"FarlinkDropFilesProc";

  static bool IsProcessElevated() {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token) || !token) {
      return false;
    }
    TOKEN_ELEVATION elevation{};
    DWORD size = 0;
    const BOOL ok = GetTokenInformation(token, TokenElevation, &elevation,
                                        sizeof(elevation), &size);
    CloseHandle(token);
    return ok != FALSE && elevation.TokenIsElevated != 0;
  }

  static void AllowDropMessages(HWND hwnd) {
    if (!hwnd || !IsWindow(hwnd)) return;
    constexpr UINT kCopyGlobalData = 0x0049;  // WM_COPYGLOBALDATA
    for (const UINT message :
         {UINT(WM_DROPFILES), UINT(WM_COPYDATA), kCopyGlobalData}) {
      ChangeWindowMessageFilterEx(hwnd, message, MSGFLT_ALLOW, nullptr);
    }
  }

  static LRESULT CALLBACK DropFilesWndProc(HWND hwnd, UINT msg, WPARAM wp,
                                           LPARAM lp) {
    auto* original =
        reinterpret_cast<WNDPROC>(GetPropW(hwnd, kDropFilesProcProp));
    if (msg == WM_DROPFILES) {
      auto* state =
          reinterpret_cast<DropState*>(GetPropW(hwnd, kDropFilesStateProp));
      HDROP drop = reinterpret_cast<HDROP>(wp);
      if (state) state->HandleDropFiles(drop);
      DragFinish(drop);
      return 0;
    }
    if (msg == WM_NCDESTROY) {
      RemovePropW(hwnd, kDropFilesStateProp);
      RemovePropW(hwnd, kDropFilesProcProp);
      if (original) {
        SetWindowLongPtrW(hwnd, GWLP_WNDPROC,
                          reinterpret_cast<LONG_PTR>(original));
      }
    }
    return original ? CallWindowProcW(original, hwnd, msg, wp, lp)
                    : DefWindowProcW(hwnd, msg, wp, lp);
  }

  WinDropTarget() = default;

  HWND view_ = nullptr;
  HWND root_view_ = nullptr;
  std::shared_ptr<DropState> state_;
  ComPtr<OleDropTarget> ole_target_;
  ComPtr<IDropTarget> previous_;
  WNDPROC original_wndproc_ = nullptr;
  WNDPROC original_root_wndproc_ = nullptr;
  bool wm_drop_files_ = false;
  bool registered_ = false;
  bool ole_initialized_ = false;
};

std::unique_ptr<DropTarget> WinDropTarget::Create(HWND view, DropCallbacks callbacks) {
  if (!view || !IsWindow(view)) return nullptr;
  if (GetWindowThreadProcessId(view, nullptr) != GetCurrentThreadId()) {
    LOG_WARN("Windows shell file drag: InstallDropTarget called off the window "
             "thread");
    return nullptr;
  }

  const bool elevated = IsProcessElevated();
  const HRESULT ole_result = OleInitialize(nullptr);
  const bool ole_initialized = SUCCEEDED(ole_result);
  if (!ole_initialized && !elevated) {
    LOG_WARN("Windows shell file drag: OleInitialize failed (0x{:08x})",
             static_cast<unsigned>(ole_result));
    return nullptr;
  }

  auto callbacks_holder =
      std::make_shared<const DropCallbacks>(std::move(callbacks));
  auto state = std::make_shared<DropState>(view, std::move(callbacks_holder));
  HWND helper = DropState::CreateHelper(state.get());
  if (!helper) {
    LOG_WARN("Windows shell file drag: could not create the export helper window");
    state->Shutdown();
    state.reset();
    if (ole_initialized) OleUninitialize();
    return nullptr;
  }
  state->AttachHelper(helper);

  HWND root = GetAncestor(view, GA_ROOT);
  AllowDropMessages(view);
  if (root && root != view) AllowDropMessages(root);

  // Preserve whatever OLE target already belongs to this exact window. Flutter
  // and winit can both have their own registration.
  ComPtr<IDropTarget> previous = ExistingDropTarget(view);
  if (previous) {
    const HRESULT revoked = RevokeDragDrop(view);
    if (FAILED(revoked) && !elevated) {
      LOG_WARN("Windows shell file drag: could not take over the existing drop "
               "target (0x{:08x})",
               static_cast<unsigned>(revoked));
      state->Shutdown();
      state.reset();
      previous.Reset();
      if (ole_initialized) OleUninitialize();
      return nullptr;
    }
  } else if (elevated) {
    // Also revoke any opaque OLE target on view/root so Explorer uses
    // WM_DROPFILES instead of hitting UIPI E_ACCESSDENIED (forbidden cursor).
    RevokeDragDrop(view);
  }

  if (elevated) {
    // Allow cross-IL WM_DROPFILES on BOTH the child Flutter view AND the
    // top-level session window, and revoke any OLE target on both so Medium-IL
    // Explorer sees WS_EX_ACCEPTFILES instead of UIPI E_ACCESSDENIED (red
    // forbidden cursor).
    if (root && root != view) {
      RevokeDragDrop(root);
      AllowDropMessages(root);
      DragAcceptFiles(root, TRUE);
    }
    AllowDropMessages(view);
    DragAcceptFiles(view, TRUE);
    SetPropW(view, kDropFilesStateProp, state.get());
    WNDPROC original = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(
        view, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&DropFilesWndProc)));
    SetPropW(view, kDropFilesProcProp, reinterpret_cast<HANDLE>(original));
    WNDPROC original_root = nullptr;
    if (root && root != view) {
      SetPropW(root, kDropFilesStateProp, state.get());
      original_root = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(
          root, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&DropFilesWndProc)));
      SetPropW(root, kDropFilesProcProp, reinterpret_cast<HANDLE>(original_root));
    }

    auto result = std::unique_ptr<WinDropTarget>(new WinDropTarget());
    result->view_ = view;
    result->root_view_ = (root && root != view) ? root : nullptr;
    result->state_ = std::move(state);
    result->previous_ = std::move(previous);
    result->original_wndproc_ = original;
    result->original_root_wndproc_ = original_root;
    result->wm_drop_files_ = true;
    result->ole_initialized_ = ole_initialized;
    return result;
  }

  auto* raw_target = new OleDropTarget(state, previous);
  ComPtr<OleDropTarget> target;
  target.Attach(raw_target);
  HRESULT registered = RegisterDragDrop(view, raw_target);
  if (registered == DRAGDROP_E_ALREADYREGISTERED) {
    // Some OLE versions do not expose the previous target through GetPropW.
    const HRESULT revoked = RevokeDragDrop(view);
    if (SUCCEEDED(revoked)) {
      registered = RegisterDragDrop(view, raw_target);
    } else {
      LOG_WARN("Windows shell file drag: RevokeDragDrop failed (0x{:08x})",
               static_cast<unsigned>(revoked));
    }
  }
  if (FAILED(registered)) {
    if (previous) {
      const HRESULT restored = RegisterDragDrop(view, previous.Get());
      if (FAILED(restored)) {
        LOG_WARN("Windows shell file drag: restoring the previous drop target "
                 "failed (0x{:08x})",
                 static_cast<unsigned>(restored));
      }
    }
    LOG_WARN("Windows shell file drag: RegisterDragDrop failed (0x{:08x})",
             static_cast<unsigned>(registered));
    target.Reset();
    previous.Reset();
    state->Shutdown();
    state.reset();
    if (ole_initialized) OleUninitialize();
    return nullptr;
  }

  auto result = std::unique_ptr<WinDropTarget>(new WinDropTarget());
  result->view_ = view;
  result->state_ = std::move(state);
  result->ole_target_ = std::move(target);
  result->previous_ = std::move(previous);
  result->registered_ = true;
  result->ole_initialized_ = ole_initialized;
  return result;
}

class ScopedCom {
 public:
  // Windows Explorer's IShellWindows, IShellView, IFolderView2 and UIA shell
  // proxies require STA marshalling; MTA causes Explorer window enumeration
  // and SVGIO_SELECTION queries to fail on Windows 11.
  ScopedCom()
      : result_(CoInitializeEx(
            nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE)) {}
  ~ScopedCom() {
    if (SUCCEEDED(result_)) CoUninitialize();
  }
  ScopedCom(const ScopedCom&) = delete;
  ScopedCom& operator=(const ScopedCom&) = delete;
  bool ready() const {
    return SUCCEEDED(result_) || result_ == RPC_E_CHANGED_MODE;
  }

 private:
  HRESULT result_;
};

std::string DirectoryAtPoint(POINT point) {
  ShellHit hit;
  if (!ShellWindowAt(point, &hit)) return {};

  const auto current_folder = [&hit]() {
    std::string folder;
    return CurrentFolderPath(hit, &folder) ? folder : std::string();
  };

  auto automation = CreateAutomation();
  if (!automation) return current_folder();

  ElementInfo item;
  const PointTarget target =
      ClassifyPoint(automation.Get(), point, static_cast<int>(hit.process_id),
                    &item);
  if (target == PointTarget::Item) {
    std::string path = ItemPathAt(hit, item, true);
    if (!path.empty()) return path;
    return current_folder();
  }
  if (target == PointTarget::Background) {
    // Dropping onto a non-folder item row inside an Explorer window should
    // land in that Explorer window's current folder, never fall back to Desktop.
    return current_folder();
  }
  // Explorer panes, toolbars and folder chrome are valid drops into the
  // window's current folder even when UIA cannot classify an item.
  return current_folder();
}

std::vector<std::string> FilesAtPoint(POINT point) {
  ShellHit hit;
  if (!ShellWindowAt(point, &hit)) return {};

  // A previous Explorer selection can still exist during a marquee drag or
  // a click on another item. Only use it if it includes the actual press.
  auto automation = CreateAutomation();
  ElementInfo item;
  std::string path;
  if (automation &&
      ClassifyPoint(automation.Get(), point, static_cast<int>(hit.process_id),
                    &item) == PointTarget::Item) {
    path = ItemPathAt(hit, item, false);
  }
  if (path.empty()) {
    // UIA can miss the hovered item while a drag image overlays Explorer or
    // immediately after the gesture begins. Inside the active Explorer window
    // the shell's current selection is authoritative.
    if (!IsPointInsideWindow(hit.view_window, point) &&
        !IsPointInsideWindow(hit.top_window, point)) {
      return {};
    }
    return SelectedPathsAt(hit);
  }

  std::vector<std::string> paths;
  ComPtr<IDataObject> selection;
  if (SUCCEEDED(hit.view->GetItemObject(SVGIO_SELECTION, IID_PPV_ARGS(&selection))) &&
      selection && HasHDrop(selection.Get())) {
    // A selection that advertises CF_HDROP must parse completely; silently
    // falling back to one item would drop part of the user's selection.
    if (!ReadHDropPaths(selection.Get(), &paths)) return {};
    if (std::find(paths.begin(), paths.end(), path) != paths.end()) return paths;
    paths.clear();
  }
  paths.push_back(std::move(path));
  return paths;
}

}  // namespace

std::unique_ptr<DropTarget> InstallDropTarget(void* native_view,
                                              DropCallbacks callbacks) {
  return WinDropTarget::Create(reinterpret_cast<HWND>(native_view),
                               std::move(callbacks));
}

std::vector<std::string> FilesAt(Point point) {
  POINT screen{};
  if (!PointOnDesktop(point, &screen)) return {};
  ScopedCom com;
  if (!com.ready()) return {};
  auto paths = FilesAtPoint(screen);
  if (!paths.empty()) return paths;
  // The remote mouse-down can arrive slightly after the shell_drag begin
  // control packet; give Explorer one brief tick to select the pressed item.
  Sleep(45);
  paths = FilesAtPoint(screen);
  if (!paths.empty()) return paths;
  Sleep(75);
  return FilesAtPoint(screen);
}

std::string DirectoryAt(Point point) {
  POINT screen{};
  if (!PointOnDesktop(point, &screen)) return {};
  ScopedCom com;
  if (!com.ready()) return {};
  return DirectoryAtPoint(screen);
}

std::string UserFolderPath(UserFolder folder) {
  ScopedCom com;
  if (!com.ready()) return {};
  const auto& id = folder == UserFolder::Desktop ? FOLDERID_Desktop : FOLDERID_Downloads;
  PWSTR path = nullptr;
  const HRESULT status = SHGetKnownFolderPath(id, KF_FLAG_DEFAULT, nullptr, &path);
  std::string result;
  if (SUCCEEDED(status) && path && IsRealDirectory(path)) result = Utf8FromWide(path);
  CoTaskMemFree(path);
  return result;
}

}  // namespace crossdesk::shell_drag
