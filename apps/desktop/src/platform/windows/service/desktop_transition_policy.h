/*
 * @Author: DI JUNKUN
 * @Date: 2026-10-08
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _DESKTOP_TRANSITION_POLICY_H_
#define _DESKTOP_TRANSITION_POLICY_H_

#include <Windows.h>

#include <array>
#include <cstdint>
#include <optional>
#include <string>

#include "../input/windows_input_injector.h"
#include "input_routing.h"
#include "interactive_desktop.h"

namespace crossdesk {

static_assert(kInputAccessDenied == ERROR_ACCESS_DENIED);

inline InputIntegrity ProcessIntegrityLevel(HANDLE process) {
  HANDLE token = nullptr;
  if (!OpenProcessToken(process, TOKEN_QUERY, &token)) return {0, GetLastError()};
  alignas(TOKEN_MANDATORY_LABEL) BYTE buffer[sizeof(TOKEN_MANDATORY_LABEL) +
                                              SECURITY_MAX_SID_SIZE];
  DWORD size = 0;
  const DWORD error = GetTokenInformation(token, TokenIntegrityLevel, buffer,
                                          sizeof(buffer), &size)
                          ? ERROR_SUCCESS : GetLastError();
  CloseHandle(token);
  if (error) return {0, error};
  const auto sid = reinterpret_cast<const TOKEN_MANDATORY_LABEL*>(buffer)->Label.Sid;
  if (!IsValidSid(sid)) return {0, ERROR_INVALID_SID};
  const UCHAR count = *GetSidSubAuthorityCount(sid);
  if (!count) return {0, ERROR_INVALID_SID};
  return {*GetSidSubAuthority(sid, count - 1), ERROR_SUCCESS};
}

inline bool WindowNeedsElevatedInput(HWND hwnd) {
  DWORD pid = 0;
  if (!hwnd || !GetWindowThreadProcessId(hwnd, &pid) || !pid ||
      pid == GetCurrentProcessId()) return false;

  // Foreground, child and root often belong to different processes. Keep all
  // three hot during a drag, and bound staleness when Windows reuses a PID.
  struct Entry {
    DWORD pid;
    ULONGLONG expires;
    bool elevated;
  };
  static thread_local std::array<Entry, 3> cache{};
  static thread_local size_t next = 0;
  const auto now = GetTickCount64();
  for (const auto& entry : cache)
    if (entry.pid == pid && now < entry.expires) return entry.elevated;

  const HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
  const InputIntegrity target = process ? ProcessIntegrityLevel(process)
                                        : InputIntegrity{0, GetLastError()};
  if (process) CloseHandle(process);
  static const auto host = ProcessIntegrityLevel(GetCurrentProcess());
  const bool elevated = IntegrityNeedsElevatedInput(target, host);
  if (!target.error || target.error == ERROR_ACCESS_DENIED) {
    cache[next] = {pid, now + 1000, elevated};
    next = (next + 1) % cache.size();
  }
  return elevated;
}

inline bool ForegroundWindowNeedsElevatedInput() {
  return WindowNeedsElevatedInput(GetForegroundWindow());
}

// Dynamically resolves DwmGetWindowAttribute to avoid adding a link-time
// dwmapi.lib requirement to every helper binary that includes this header.
inline bool QueryDwmWindowAttribute(HWND hwnd, DWORD attr, void* out, DWORD size) {
  using DwmGetAttrFn = HRESULT(WINAPI*)(HWND, DWORD, PVOID, DWORD);
  static const DwmGetAttrFn fn = []() -> DwmGetAttrFn {
    HMODULE mod = GetModuleHandleW(L"dwmapi.dll");
    if (!mod) mod = LoadLibraryW(L"dwmapi.dll");
    return mod ? reinterpret_cast<DwmGetAttrFn>(
                     GetProcAddress(mod, "DwmGetWindowAttribute"))
               : nullptr;
  }();
  return fn && SUCCEEDED(fn(hwnd, attr, out, size));
}

// True when a top-level window does not visually/interactively occupy `pt`
// (cloaked, click-through, alpha=0 layered, outside DWM extended frame bounds,
// or returning HTTRANSPARENT/HTNOWHERE to WM_NCHITTEST — e.g. oversized
// transparent shadow frames around elevated launchers like Wuthering Waves).
inline bool IsTopLevelWindowTransparentAtPoint(HWND root, POINT pt) {
  if (!root || !IsWindow(root) || !IsWindowVisible(root) || IsIconic(root)) {
    return true;
  }
  const LONG_PTR ex = GetWindowLongPtrW(root, GWL_EXSTYLE);
  if ((ex & WS_EX_TRANSPARENT) != 0) return true;
  if ((ex & WS_EX_LAYERED) != 0) {
    BYTE alpha = 255;
    DWORD flags = 0;
    if (GetLayeredWindowAttributes(root, nullptr, &alpha, &flags) &&
        (flags & LWA_ALPHA) != 0 && alpha == 0) {
      return true;
    }
  }
  DWORD cloaked = 0;
  constexpr DWORD kDwmwaCloaked = 14;
  if (QueryDwmWindowAttribute(root, kDwmwaCloaked, &cloaked, sizeof(cloaked)) &&
      cloaked != 0) {
    return true;
  }
  RECT dwm_rc{};
  constexpr DWORD kDwmwaExtendedFrameBounds = 9;
  if (QueryDwmWindowAttribute(root, kDwmwaExtendedFrameBounds, &dwm_rc,
                              sizeof(dwm_rc)) &&
      dwm_rc.right > dwm_rc.left && dwm_rc.bottom > dwm_rc.top &&
      !PtInRect(&dwm_rc, pt)) {
    return true;
  }
  DWORD_PTR ht = HTCLIENT;
  if (SendMessageTimeoutW(root, WM_NCHITTEST, 0, MAKELPARAM(pt.x, pt.y),
                          SMTO_ABORTIFHUNG | SMTO_BLOCK, 25, &ht) != 0) {
    const LRESULT code = static_cast<LRESULT>(ht);
    if (code == HTTRANSPARENT || code == HTNOWHERE) {
      return true;
    }
  }
  return false;
}

// Resolves the top-level interactive window visually occupying `screen_pt`,
// walking past oversized transparent/layered frames that WindowFromPoint alone
// misattributes to an elevated foreground launcher (06-03).
inline HWND ResolveVisibleTopLevelWindowAtPoint(POINT screen_pt,
                                                bool* bypassed_oversized = nullptr) {
  if (bypassed_oversized) *bypassed_oversized = false;
  const HWND wfp = WindowFromPoint(screen_pt);
  const HWND wfp_root = wfp ? GetAncestor(wfp, GA_ROOT) : nullptr;
  if (wfp_root && !IsTopLevelWindowTransparentAtPoint(wfp_root, screen_pt)) {
    return wfp_root;
  }
  for (HWND cur = GetTopWindow(nullptr); cur != nullptr;
       cur = GetWindow(cur, GW_HWNDNEXT)) {
    if (!IsWindowVisible(cur) || IsIconic(cur) || !IsWindowEnabled(cur)) {
      continue;
    }
    RECT rc{};
    if (!GetWindowRect(cur, &rc) || !PtInRect(&rc, screen_pt)) continue;
    if (IsTopLevelWindowTransparentAtPoint(cur, screen_pt)) continue;
    if (bypassed_oversized && wfp_root && cur != wfp_root) {
      *bypassed_oversized = true;
    }
    return cur;
  }
  return wfp_root;
}

// Call with per-monitor DPI awareness so the hit test uses physical pixels.
inline bool MouseTargetNeedsElevatedInput(std::optional<POINT> screen_pt) {
  POINT point{};
  if (screen_pt) point = *screen_pt;
  else if (!GetCursorPos(&point)) return ForegroundWindowNeedsElevatedInput();
  const HWND target = ResolveVisibleTopLevelWindowAtPoint(point);
  return MouseWindowsNeedElevatedInput(GetForegroundWindow(), target,
      [](HWND window) { return GetAncestor(window, GA_ROOT); }, WindowNeedsElevatedInput);
}

inline bool PreferUserDesktopInput(bool consent_ui_visible) {
  const bool active = IsCurrentSessionUserDesktopActive();
  return PreferUserDesktopInput(active, consent_ui_visible,
      active && !consent_ui_visible && ForegroundWindowNeedsElevatedInput());
}

template <typename Sender>
DesktopInputResult SendUserDesktopEvent(Sender send) {
  user_input_zero_insertions = false;
  SetLastError(ERROR_SUCCESS);
  const bool delivered = send();
  const DWORD error = GetLastError();
  return UserDesktopResult(delivered, !delivered && user_input_zero_insertions,
                            !delivered && IsDesktopTransitionInputError(error));
}

inline bool IsDesktopInputSetupPending(const std::string& error) {
  // These failures explicitly precede injection; timeouts remain ambiguous.
  return error == "secure_input_helper_not_ready" ||
         error == "secure_input_not_active";
}

inline bool IsCurrentDesktopSample(uint64_t sample_started, uint64_t event_tick,
                                   bool lock_known, bool session_locked,
                                   bool sample_locked) {
  // A reply received after a notification can still contain a pre-event sample.
  return (event_tick == 0 || sample_started > event_tick) &&
         (!lock_known || session_locked == sample_locked);
}

}  // namespace crossdesk
#endif  // _DESKTOP_TRANSITION_POLICY_H_
