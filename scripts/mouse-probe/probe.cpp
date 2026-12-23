// Standalone Windows 10/11 mouse diagnostics. No keyboard, hooks, injection,
// window titles, process names, screen content, networking or elevation.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#define UNICODE
#define _UNICODE
#include "../../apps/desktop/src/platform/windows/input/windows_cursor_shape.h"
#include "evidence.h"
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mmsystem.h>
#include <vector>
#include <windows.h>

namespace {
struct Raw {
  int count = 0, absolute = 0, errors = 0, flags = 0, buttons = 0, wheel = 0,
      hwheel = 0;
  int64_t dx = 0, dy = 0, travel = 0;
};
Raw raw;
std::atomic<bool> stop{false};
BOOL WINAPI OnStop(DWORD event) {
  if (event != CTRL_C_EVENT && event != CTRL_BREAK_EVENT)
    return FALSE;
  stop = true;
  return TRUE;
}
LRESULT CALLBACK MouseProc(HWND w, UINT msg, WPARAM wp, LPARAM lp) {
  if (msg == WM_INPUT) {
    RAWINPUT data{};
    UINT n = sizeof(data);
    if (GetRawInputData(reinterpret_cast<HRAWINPUT>(lp), RID_INPUT, &data, &n,
                        sizeof(RAWINPUTHEADER)) == UINT(-1))
      ++raw.errors;
    else if (data.header.dwType == RIM_TYPEMOUSE) {
      const auto &m = data.data.mouse;
      ++raw.count;
      raw.flags |= m.usFlags;
      raw.buttons |= m.usButtonFlags;
      if (m.usButtonFlags & RI_MOUSE_WHEEL)
        raw.wheel += SHORT(m.usButtonData);
      if (m.usButtonFlags & RI_MOUSE_HWHEEL)
        raw.hwheel += SHORT(m.usButtonData);
      if (m.usFlags & MOUSE_MOVE_ABSOLUTE)
        ++raw.absolute;
      else {
        raw.dx += m.lLastX;
        raw.dy += m.lLastY;
        raw.travel += std::abs(int64_t(m.lLastX)) + std::abs(int64_t(m.lLastY));
      }
    }
  }
  return DefWindowProcW(w, msg, wp, lp);
}
int64_t Now() {
  LARGE_INTEGER ticks;
  QueryPerformanceCounter(&ticks);
  return ticks.QuadPart;
}
struct Shape {
  HCURSOR handle = nullptr;
  int width = 0, height = 0, x = 0, y = 0, type = -1;
  void sample(HCURSOR h) {
    if (handle == h)
      return;
    *this = {};
    handle = h;
    if (!h)
      return;
    type = int(crossdesk::ShapeFromWindowsCursor(h));
    ICONINFO info{};
    if (!GetIconInfo(h, &info))
      return;
    x = info.xHotspot;
    y = info.yHotspot;
    BITMAP bm{};
    if (GetObjectW(info.hbmColor ? info.hbmColor : info.hbmMask, sizeof(bm),
                   &bm)) {
      width = bm.bmWidth;
      height = bm.bmHeight / (info.hbmColor ? 1 : 2);
    }
    if (info.hbmMask)
      DeleteObject(info.hbmMask);
    if (info.hbmColor)
      DeleteObject(info.hbmColor);
  }
};
int Metric(int id) { return GetSystemMetrics(id); }
int Parse(const char *s, int max) {
  char *end = nullptr;
  long n = strtol(s, &end, 10);
  return (*end || n < 1 || n > max) ? 0 : int(n);
}
} // namespace

int main(int argc, char **argv) {
  const char *scenes[] = {"desktop",     "player", "fps",           "game",
                          "alt-release", "switch", "multi-monitor", "remote"};
  const int scene = argc > 1 ? Parse(argv[1], 8) : 1;
  const int seconds = argc > 2 ? Parse(argv[2], 600) : 30;
  const int hz = argc > 3 ? Parse(argv[3], 1000) : 125;
  if (!scene || !seconds || !hz || argc > 4) {
    puts("usage: MouseProbe [scene 1-8] [seconds 1-600] [Hz 1-1000]");
    return 2;
  }
  const HMODULE user = GetModuleHandleW(L"user32.dll");
  auto dpiAware = reinterpret_cast<decltype(&SetProcessDpiAwarenessContext)>(
      GetProcAddress(user, "SetProcessDpiAwarenessContext"));
  auto dpi = reinterpret_cast<decltype(&GetDpiForWindow)>(
      GetProcAddress(user, "GetDpiForWindow"));
  const bool physical =
      dpiAware && dpiAware(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
  if (!physical)
    SetProcessDPIAware();
  WNDCLASSW wc{};
  wc.lpfnWndProc = MouseProc;
  wc.hInstance = GetModuleHandleW(nullptr);
  wc.lpszClassName = L"FarlinkMouseProbe";
  if (!RegisterClassW(&wc))
    return 3;
  HWND sink = CreateWindowW(wc.lpszClassName, L"", 0, 0, 0, 0, 0, HWND_MESSAGE,
                            nullptr, wc.hInstance, nullptr);
  RAWINPUTDEVICE device{1, 2, RIDEV_INPUTSINK, sink};
  const bool registered =
      sink && RegisterRawInputDevices(&device, 1, sizeof(device));
  DWORD rawError = registered ? 0 : GetLastError();
  SYSTEMTIME t{};
  GetLocalTime(&t);
  char path[150];
  sprintf_s(path, "Mouse-%04u%02u%02u-%02u%02u%02u-%03u-%s", t.wYear, t.wMonth,
            t.wDay, t.wHour, t.wMinute, t.wSecond, t.wMilliseconds,
            scenes[scene - 1]);
  if (!CreateDirectoryA(path, nullptr) || !SetCurrentDirectoryA(path)) {
    puts("Cannot create output directory");
    return 4;
  }
  FILE *csv = nullptr;
  if (fopen_s(&csv, "samples.csv", "w"))
    return 5;
  setvbuf(csv, nullptr, _IOFBF, 65536);
  fputs("us,interval_us,missed,cursor_ok,flags,visible,suppressed,shape_id,"
        "shape,w,h,hot_x,hot_y,x,y,dx,dy,physical_ok,physical_x,physical_y,"
        "clip_ok,clip_l,clip_t,clip_r,clip_b,limited,desktop_x,desktop_y,"
        "desktop_w,desktop_h,monitors,monitor_ok,monitor_l,monitor_t,monitor_r,"
        "monitor_b,fg_root,hit_root,over_fg,client_ok,client_l,client_t,client_"
        "r,client_b,center_dx,center_dy,dpi,gui_ok,gui_flags,focus,capture,raw_"
        "packets,raw_absolute,raw_flags,raw_dx,raw_dy,raw_travel,button_flags,"
        "wheel,hwheel,raw_errors,hidden_us,still_us,evidence\n",
        csv);
  printf("Recording %s for %d s at %d Hz in %s. Ctrl+C to finish.\n",
         scenes[scene - 1], seconds, hz, path);
  if (!registered)
    printf("Raw input unavailable (%lu).\n", rawError);
  SetConsoleCtrlHandler(OnStop, TRUE);
  LARGE_INTEGER qpc;
  QueryPerformanceFrequency(&qpc);
  const bool timer = timeBeginPeriod(1) == TIMERR_NOERROR;
  std::vector<int64_t> intervals;
  intervals.reserve(hz * seconds);
  const auto start = Now();
  auto elapsed = [&] { return (Now() - start) * 1000000 / qpc.QuadPart; };
  int64_t previous = 0, hiddenSince = -1, stillSince = 0, next = 0, missed = 0,
          totalRaw = 0, travel = 0;
  DWORD cursorError = 0;
  int count = 0, hidden = 0, suppressed = 0, errors = 0, confined = 0,
      returns = 0, repeated = 0, pinned = 0, rawErrors = 0;
  ProbeEvidence evidence;
  Shape shape;
  POINT prev{};
  bool valid = false;
  while (!stop) {
    MSG msg{};
    for (int i = 0; i < 512 && PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE);
         ++i)
      DispatchMessageW(&msg);
    const auto us = elapsed();
    if (us >= seconds * 1000000LL)
      break;
    if (us < next) {
      MsgWaitForMultipleObjectsEx(0, nullptr, DWORD((next - us + 999) / 1000),
                                  QS_RAWINPUT, MWMO_INPUTAVAILABLE);
      continue;
    }
    const auto slot = us * hz / 1000000;
    const auto skipped = slot - count - missed;
    missed += skipped;
    next = ((slot + 1) * 1000000 + hz - 1) / hz;
    const auto dt = count ? us - previous : 0;
    if (count)
      intervals.push_back(dt);
    previous = us;
    ++count;
    CURSORINFO info{};
    info.cbSize = sizeof(info);
    const bool ok = GetCursorInfo(&info);
    if (!ok && !cursorError)
      cursorError = GetLastError();
    const bool shown = ok && (info.flags & CURSOR_SHOWING),
               sup = ok && (info.flags & CURSOR_SUPPRESSED);
    const bool hide = ok && !shown && !sup;
    shape.sample(info.hCursor);
    POINT p = info.ptScreenPos, actual{};
    int dx = ok && valid ? p.x - prev.x : 0,
        dy = ok && valid ? p.y - prev.y : 0;
    if (!ok || !valid || dx || dy)
      stillSince = us;
    prev = p;
    valid = ok;
    if (!hide)
      hiddenSince = -1;
    else if (hiddenSince < 0)
      hiddenSince = us;
    int vw = Metric(SM_CXVIRTUALSCREEN), vh = Metric(SM_CYVIRTUALSCREEN);
    RECT clip{}, client{};
    bool phys = GetPhysicalCursorPos(&actual), clipOk = GetClipCursor(&clip);
    bool limited =
        ok && clipOk && PtInRect(&clip, p) &&
        (clip.right - clip.left < vw - 4 || clip.bottom - clip.top < vh - 4);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    bool mon =
        ok && GetMonitorInfoW(MonitorFromPoint(p, MONITOR_DEFAULTTONULL), &mi);
    auto m = mi.rcMonitor;
    HWND fg = GetAncestor(GetForegroundWindow(), GA_ROOT),
         hit = ok ? GetAncestor(WindowFromPoint(p), GA_ROOT) : nullptr;
    bool over = fg && hit == fg;
    GUITHREADINFO gui{};
    gui.cbSize = sizeof(gui);
    bool guiOk =
        fg && GetGUIThreadInfo(GetWindowThreadProcessId(fg, nullptr), &gui);
    POINT origin{};
    bool located = fg && GetClientRect(fg, &client) && !IsRectEmpty(&client) &&
                   ClientToScreen(fg, &origin);
    if (located)
      OffsetRect(&client, origin.x, origin.y);
    int cx = (client.right - client.left) / 2 + client.left,
        cy = (client.bottom - client.top) / 2 + client.top;
    int flags =
        evidence.update({us, uintptr_t(fg), located && over, hide, limited,
                         int(p.x), int(p.y), cx, cy, raw.travel});
    hidden += hide;
    suppressed += sup;
    errors += !ok;
    totalRaw += raw.count;
    rawErrors += raw.errors;
    travel += raw.travel;
    confined += !!(flags & 1);
    returns += !!(flags & 2);
    repeated += !!(flags & 4);
    pinned += !!(flags & 8);
    fprintf(csv,
            "%lld,%lld,%lld,%d,%lu,%d,%d,%llu,%d,%d,%d,%d,%d,%ld,%ld,%d,%d,%d,%"
            "ld,%ld,",
            us, dt, skipped, ok, info.flags, shown, sup,
            uintptr_t(info.hCursor), shape.type, shape.width, shape.height,
            shape.x, shape.y, p.x, p.y, dx, dy, phys, actual.x, actual.y);
    fprintf(csv, "%d,%ld,%ld,%ld,%ld,%d,%d,%d,%d,%d,%d,%d,%ld,%ld,%ld,%ld,",
            clipOk, clip.left, clip.top, clip.right, clip.bottom, limited,
            Metric(SM_XVIRTUALSCREEN), Metric(SM_YVIRTUALSCREEN), vw, vh,
            Metric(SM_CMONITORS), mon, m.left, m.top, m.right, m.bottom);
    fprintf(csv, "%llu,%llu,%d,%d,%ld,%ld,%ld,%ld,%ld,%ld,%u,%d,%lu,%llu,%llu,",
            uintptr_t(fg), uintptr_t(hit), over, located, client.left,
            client.top, client.right, client.bottom, p.x - cx, p.y - cy,
            (dpi && fg) ? dpi(fg) : 0u, guiOk, gui.flags,
            uintptr_t(gui.hwndFocus), uintptr_t(gui.hwndCapture));
    fprintf(csv, "%d,%d,%d,%lld,%lld,%lld,%d,%d,%d,%d,%lld,%lld,%d\n",
            raw.count, raw.absolute, raw.flags, raw.dx, raw.dy, raw.travel,
            raw.buttons, raw.wheel, raw.hwheel, raw.errors,
            hide ? us - hiddenSince : 0LL, us - stillSince, flags);
    raw = {};
    if (ferror(csv))
      break;
  }
  const auto duration = elapsed();
  if (timer)
    timeEndPeriod(1);
  if (sink)
    DestroyWindow(sink);
  const bool failed = ferror(csv) != 0;
  if (fclose(csv) || failed || !count)
    return 6;
  std::sort(intervals.begin(), intervals.end());
  auto percentile = [&](size_t pc) {
    return intervals.empty() ? 0LL
                             : intervals[(intervals.size() - 1) * pc / 100];
  };
  FILE *report = nullptr;
  if (fopen_s(&report, "summary.json", "w"))
    return 7;
  int speed = 0, accel[3]{};
  SystemParametersInfoW(SPI_GETMOUSESPEED, 0, &speed, 0);
  SystemParametersInfoW(SPI_GETMOUSE, 0, accel, 0);
  fprintf(report,
          "{\n  \"schema\":1, \"scene\":\"%s\", \"requested_hz\":%d, "
          "\"duration_us\":%lld, \"samples\":%d, \"missed\":%lld, "
          "\"actual_hz\":%.2f,\n",
          scenes[scene - 1], hz, duration, count, missed,
          count * 1e6 / std::max<int64_t>(1, duration));
  fprintf(report,
          "  \"valid_cursor_samples\":%d, \"first_cursor_error\":%lu,\n",
          count - errors, cursorError);
  if (errors == count)
    puts("INVALID: no cursor samples. Run on the interactive desktop, not SSH "
         "or a locked screen.");
  fprintf(report,
          "  "
          "\"interval_us\":{\"p50\":%lld,\"p95\":%lld,\"p99\":%lld,\"max\":%"
          "lld}, \"qpc_hz\":%lld, \"per_monitor_v2\":%d, \"rdp\":%d,\n",
          percentile(50), percentile(95), percentile(99), percentile(100),
          qpc.QuadPart, physical, Metric(SM_REMOTESESSION));
  fprintf(report,
          "  \"mouse_speed\":%d, \"acceleration\":[%d,%d,%d], "
          "\"raw_registration_error\":%lu, \"raw_packets\":%lld, "
          "\"raw_travel\":%lld, \"raw_errors\":%d,\n",
          speed, accel[0], accel[1], accel[2], rawError, totalRaw, travel,
          rawErrors);
  fprintf(report,
          "  \"cursor_errors\":%d, \"hidden_samples\":%d, "
          "\"suppressed_samples\":%d, \"confined_hidden_samples\":%d, "
          "\"returns\":%d, \"repeated_returns\":%d, "
          "\"stationary_motion_samples\":%d\n}\n",
          errors, hidden, suppressed, confined, returns, repeated, pinned);
  if (fclose(report))
    return 8;
  printf("Samples %d, hidden %d, confined %d, returns %d, missed %lld.\n",
         count, hidden, confined, returns, missed);
  return 0;
}
