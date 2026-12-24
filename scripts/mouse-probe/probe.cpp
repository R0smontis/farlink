// Standalone Windows 10/11 mouse diagnostics. No keyboard, hooks, injection,
// window titles, process names, screen content, networking or elevation.
#include "probe.h"
#include "../../apps/desktop/src/platform/windows/input/windows_cursor_shape.h"
#include "evidence.h"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <mmsystem.h>

namespace {
struct Raw {
  int count = 0, absolute = 0, errors = 0, flags = 0, buttons = 0, wheel = 0,
      hwheel = 0;
  int64_t dx = 0, dy = 0, travel = 0;
};
thread_local Raw raw;
Recording console;
BOOL WINAPI OnStop(DWORD event) {
  if (event != CTRL_C_EVENT && event != CTRL_BREAK_EVENT)
    return FALSE;
  console.stop = true;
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
int Parse(const wchar_t *s, int max) {
  wchar_t *end = nullptr;
  long n = wcstol(s, &end, 10);
  return (*end || n < 1 || n > max) ? 0 : int(n);
}

struct Input {
  HWND sink = nullptr;
  bool listening = false, timer = false;

  DWORD enable() {
    raw = {};
    timer = timeBeginPeriod(1) == TIMERR_NOERROR;
    if (!sink) {
      WNDCLASSW wc{};
      wc.lpfnWndProc = MouseProc;
      wc.hInstance = GetModuleHandleW(nullptr);
      wc.lpszClassName = L"FarlinkMouseProbe";
      if (!RegisterClassW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
        return GetLastError();
      sink = CreateWindowW(wc.lpszClassName, L"", 0, 0, 0, 0, 0, HWND_MESSAGE,
                           nullptr, wc.hInstance, nullptr);
      if (!sink)
        return GetLastError();
    }
    RAWINPUTDEVICE device{1, 2, RIDEV_INPUTSINK, sink};
    listening = RegisterRawInputDevices(&device, 1, sizeof(device));
    return listening ? 0 : GetLastError();
  }

  void disable() {
    if (listening) {
      RAWINPUTDEVICE device{1, 2, RIDEV_REMOVE, nullptr};
      RegisterRawInputDevices(&device, 1, sizeof(device));
      listening = false;
    }
    if (timer) {
      timeEndPeriod(1);
      timer = false;
    }
    if (sink) {
      DestroyWindow(sink);
      sink = nullptr;
    }
    raw = {};
  }
  ~Input() { disable(); }
};

bool CloseFile(FILE *&file) {
  if (!file)
    return true;
  const bool ok = !ferror(file);
  const int result = fclose(file);
  file = nullptr;
  return ok && !result;
}

struct Files {
  FILE *csv = nullptr, *events = nullptr;
  int parts = 0;
  bool openPart(const fs::path &folder) {
    if (!CloseFile(csv))
      return false;
    wchar_t name[48] = L"samples.csv";
    if (++parts > 1)
      swprintf_s(name, L"samples-%03d.csv", parts);
    if (_wfopen_s(&csv, (folder / name).c_str(), L"w"))
      return false;
    setvbuf(csv, nullptr, _IOFBF, 65536);
    fputs(
        "us,interval_us,missed,cursor_ok,flags,visible,suppressed,shape_id,"
        "shape,w,h,hot_x,hot_y,x,y,dx,dy,physical_ok,physical_x,physical_y,"
        "clip_ok,clip_l,clip_t,clip_r,clip_b,limited,desktop_x,desktop_y,"
        "desktop_w,desktop_h,monitors,monitor_ok,monitor_l,monitor_t,monitor_r,"
        "monitor_b,fg_root,hit_root,over_fg,client_ok,client_l,client_t,client_"
        "r,client_b,center_dx,center_dy,dpi,gui_ok,gui_flags,focus,capture,raw_"
        "packets,raw_absolute,raw_flags,raw_dx,raw_dy,raw_travel,button_flags,"
        "wheel,hwheel,raw_errors,hidden_us,still_us,evidence,scene\n",
        csv);

    return !ferror(csv);
  }
  bool openEvents(const fs::path &folder) {
    if (_wfopen_s(&events, (folder / L"events.csv").c_str(), L"w"))
      return false;
    return fputs("us,active_us,event,scene,marker\n", events) >= 0;
  }
  bool event(const Progress &p, const char *name) {
    return fprintf(events, "%lld,%lld,%s,%s,%lld\n", p.us, p.activeUs, name,
                   kScenes[p.scene - 1], p.markers) >= 0 &&
           !fflush(events);
  }
  bool close() {
    const bool a = CloseFile(csv);
    return CloseFile(events) && a;
  }
  ~Files() { close(); }
};

bool physical = false;
} // namespace

void SetProbeDpi() {
  const auto aware =
      reinterpret_cast<decltype(&SetProcessDpiAwarenessContext)>(GetProcAddress(
          GetModuleHandleW(L"user32.dll"), "SetProcessDpiAwarenessContext"));
  physical = aware && aware(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
  if (!physical)
    SetProcessDPIAware();
}

int RunConsole(int argc, wchar_t **argv) {
  const int scene = Parse(argv[1], kSceneCount);
  const int seconds = argc > 2 ? Parse(argv[2], 600) : 30;
  const int hz = argc > 3 ? Parse(argv[3], 1000) : 125;
  if (!scene || !seconds || !hz || argc > 4) {
    puts("usage: MouseProbe [scene 1-8] [seconds 1-600] [Hz 1-1000]");
    return 2;
  }
  SetConsoleCtrlHandler(OnStop, TRUE);
  printf("Recording %s for %d s at %d Hz. Ctrl+C to finish.\n",
         kScenes[scene - 1], seconds, hz);
  fs::path folder;
  const int rc =
      Record({scene, seconds, hz, fs::current_path(), 0}, console, folder);
  if (rc) {
    printf("Recording failed (%d).\n", rc);
    return rc;
  }
  const Progress p = console.snapshot();
  if (!p.valid)
    puts("INVALID: no cursor samples. Run on the interactive desktop.");
  if (p.rawError)
    printf("Raw input unavailable (%lu).\n", p.rawError);
  printf("Samples %lld, hidden %lld, returns %lld, missed %lld. %s\n",
         p.samples, p.hidden, p.returns, p.missed,
         folder.filename().string().c_str());
  return 0;
}

int Record(const Settings &cfg, Recording &control, fs::path &folder) {
  const auto dpi = reinterpret_cast<decltype(&GetDpiForWindow)>(
      GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetDpiForWindow"));
  const int hz = cfg.hz;
  Progress progress;
  progress.scene = cfg.scene;
  control.publish(progress);
  SYSTEMTIME t{};
  GetLocalTime(&t);
  wchar_t name[120];
  swprintf_s(name, L"Mouse-%04u%02u%02u-%02u%02u%02u-%03u-%hs", t.wYear,
             t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond, t.wMilliseconds,
             kScenes[cfg.scene - 1]);
  const auto output = cfg.root / name;
  if (!CreateDirectoryW(output.c_str(), nullptr))
    return 4;
  folder = output;
  Files files;
  if (!files.openPart(folder) || !files.openEvents(folder) ||
      !files.event(progress, "start"))
    return 5;
  LARGE_INTEGER qpc;
  QueryPerformanceFrequency(&qpc);
  Intervals intervals;
  Timeline timeline;
  Input input;
  progress.rawError = input.enable();
  const auto start = Now();
  auto elapsed = [&]() -> int64_t {
    const auto ticks = Now() - start;
    return ticks / qpc.QuadPart * 1000000 +
           ticks % qpc.QuadPart * 1000000 / qpc.QuadPart;
  };
  auto updateTime = [&]() {
    progress.us = elapsed();
    progress.activeUs = timeline.active(progress.us);
    progress.paused = timeline.paused();
  };
  int64_t hiddenSince = -1, stillSince = 0, travel = 0, lastPublish = -100000,
          lastFlush = 0, lastCheck = -5000000, rateStart = 0, rateSamples = 0;
  DWORD cursorError = 0;
  int64_t suppressed = 0, errors = 0, confined = 0, repeated = 0, pinned = 0,
          rawErrors = 0, changes = 0;
  ProbeEvidence evidence;
  Shape shape;
  POINT prev{};
  bool valid = false;
  std::vector<int> commands;

  for (;;) {
    MSG msg{};
    for (int i = 0; i < 512 && PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE);
         ++i)
      DispatchMessageW(&msg);
    // Drain every scene change / marker queued before the stop request.
    const bool stopping = control.stop;
    commands.clear();
    control.take(commands);
    for (const int command : commands) {
      updateTime();
      const char *action = nullptr;
      if (command >= 1 && command <= kSceneCount && command != progress.scene) {
        progress.scene = command;
        ++changes;
        action = "scene";
      } else if (command == Mark && !timeline.paused()) {
        ++progress.markers;
        progress.history.put(progress.activeUs, History::Marker);
        action = "mark";
      } else if (command == Pause) {
        timeline.toggle(progress.us);
        progress.paused = timeline.paused();
        if (progress.paused) {
          input.disable();
          if (fflush(files.csv))
            return 6;
        } else {
          DWORD error = input.enable();
          if (error)
            progress.rawError = error;
        }
        action = progress.paused ? "pause" : "resume";
      }
      if (action) {
        if (command != Mark) {
          valid = false;
          hiddenSince = -1;
          raw = {};
          evidence = {};
        }
        if (!files.event(progress, action))
          return 6;
        control.publish(progress);
      }
    }
    updateTime();
    const auto us = progress.us, active = progress.activeUs;
    if ((stopping && (timeline.samples || timeline.paused())) ||
        (cfg.seconds && active >= cfg.seconds * 1000000LL))
      break;
    if (timeline.paused()) {
      Sleep(30);
      continue;
    }
    if (active < timeline.next) {
      MsgWaitForMultipleObjectsEx(
          0, nullptr,
          DWORD(std::min<int64_t>(30, (timeline.next - active + 999) / 1000)),
          QS_RAWINPUT, MWMO_INPUTAVAILABLE);
      continue;
    }
    if (us - lastCheck >= 5000000) {
      lastCheck = us;
      ULARGE_INTEGER space{};
      if (GetDiskFreeSpaceExW(folder.c_str(), &space, nullptr, nullptr) &&
          space.QuadPart < 64 * 1024 * 1024) {
        progress.lowSpace = true;
        break;
      }
    }
    if (cfg.rowsPerFile && timeline.samples &&
        timeline.samples % cfg.rowsPerFile == 0 && !files.openPart(folder))
      return 6;
    FILE *csv = files.csv;
    const auto [dt, skipped] = timeline.sample(active, hz);
    intervals.add(dt);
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
    progress.hidden += hide;
    suppressed += sup;
    errors += !ok;
    progress.rawPackets += raw.count;
    rawErrors += raw.errors;
    travel += raw.travel;
    confined += !!(flags & 1);
    progress.returns += !!(flags & 2);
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
    fprintf(csv, "%d,%d,%d,%lld,%lld,%lld,%d,%d,%d,%d,%lld,%lld,%d,%s\n",
            raw.count, raw.absolute, raw.flags, raw.dx, raw.dy, raw.travel,
            raw.buttons, raw.wheel, raw.hwheel, raw.errors,
            hide ? us - hiddenSince : 0LL, us - stillSince, flags,
            kScenes[progress.scene - 1]);

    raw = {};
    if (ferror(csv))
      return 6;
    if (us - lastFlush >= 1000000) {
      if (fflush(csv))
        return 6;
      lastFlush = us;
    }
    progress.history.put(active, flags           ? History::Evidence
                                 : hide          ? History::Hidden
                                 : shown && !sup ? History::Visible
                                                 : History::Unknown);
    progress.samples = timeline.samples;
    progress.valid = progress.samples - errors;
    progress.missed = timeline.missed;
    if (active - rateStart >= 1000000) {
      progress.hz =
          (timeline.samples - rateSamples) * 1e6 / (active - rateStart);
      rateStart = active;
      rateSamples = timeline.samples;
    }
    if (us - lastPublish >= 100000) {
      control.publish(progress);
      lastPublish = us;
    }
  }
  input.disable();
  progress.saving = true;
  progress.hz =
      timeline.samples * 1e6 / std::max<int64_t>(1, progress.activeUs);
  control.publish(progress);
  if (!files.event(progress, "stop") || !files.close() || !progress.samples)
    return 6;
  FILE *report = nullptr;
  if (_wfopen_s(&report, (folder / L"summary.json").c_str(), L"w"))
    return 7;
  int speed = 0, accel[3]{};
  SystemParametersInfoW(SPI_GETMOUSESPEED, 0, &speed, 0);
  SystemParametersInfoW(SPI_GETMOUSE, 0, accel, 0);
  fprintf(report,
          "{\n  \"schema\":2, \"scene\":\"%s\", \"requested_hz\":%d, "
          "\"duration_us\":%lld, \"samples\":%lld, \"missed\":%lld, "
          "\"actual_hz\":%.2f,\n",
          kScenes[cfg.scene - 1], hz, progress.us, progress.samples,
          progress.missed, progress.hz);
  fprintf(report,
          "  \"active_us\":%lld, \"sample_files\":%d, \"markers\":%lld, "
          "\"scene_changes\":%lld, \"low_space\":%d,\n"
          "  \"valid_cursor_samples\":%lld, \"first_cursor_error\":%lu,\n",
          progress.activeUs, files.parts, progress.markers, changes,
          progress.lowSpace, progress.valid, cursorError);
  fprintf(report,
          "  \"interval_us\":{\"p50\":%lld,\"p95\":%lld,\"p99\":%lld,\"max\":%"
          "lld}, \"qpc_hz\":%lld, \"per_monitor_v2\":%d, \"rdp\":%d,\n",
          intervals.percentile(50), intervals.percentile(95),
          intervals.percentile(99), intervals.maximum, qpc.QuadPart, physical,
          Metric(SM_REMOTESESSION));
  fprintf(report,
          "  \"mouse_speed\":%d, \"acceleration\":[%d,%d,%d], "
          "\"raw_registration_error\":%lu, \"raw_packets\":%lld, "
          "\"raw_travel\":%lld, \"raw_errors\":%lld,\n",
          speed, accel[0], accel[1], accel[2], progress.rawError,
          progress.rawPackets, travel, rawErrors);
  fprintf(report,
          "  \"cursor_errors\":%lld, \"hidden_samples\":%lld, "
          "\"suppressed_samples\":%lld, \"confined_hidden_samples\":%lld, "
          "\"returns\":%lld, \"repeated_returns\":%lld, "
          "\"stationary_motion_samples\":%lld\n}\n",
          errors, progress.hidden, suppressed, confined, progress.returns,
          repeated, pinned);
  return CloseFile(report) ? 0 : 8;
}
