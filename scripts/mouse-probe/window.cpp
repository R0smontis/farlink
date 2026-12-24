// A single window owns one sampling worker at a time. No hooks, tray agent
// or keyboard polling. Only the shortcuts selected for a run are registered.
#include "probe.h"
#include <commctrl.h>
#include <shellapi.h>
#include <shlobj.h>
#include <cstdio>
#include <memory>
#include <string>
#include <thread>

#pragma comment(                                                                       \
    linker,                                                                            \
    "\"/manifestdependency:type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")

namespace {
using std::wstring;
constexpr int width = 800, height = 548;
enum Id { Duration = 20, Frequency, Delay, Shortcuts, Folder, Result };
constexpr wchar_t title[] = L"Farlink 鼠标采集器";
constexpr const wchar_t *names[kSceneCount] = {
    L"桌面操作", L"视频播放", L"第一人称游戏", L"普通游戏",
    L"Alt 释放", L"窗口切换", L"多显示器",     L"远程控制"};
constexpr const wchar_t *hints[kSceneCount] = {
    L"快慢交替移动鼠标，在文字、链接和空白处分别停留。",
    L"全屏播放，等光标自动隐藏，再小幅移动，重复三次。",
    L"持续转动视角，停顿几秒，再向反方向转动。",
    L"在菜单、战斗和地图间切换，观察光标的变化。",
    L"游戏内按住 Alt 移动，再松开并转动视角，重复三次。",
    L"从游戏切到其他窗口，再返回游戏并移动鼠标。",
    L"在不同缩放比例的显示器之间移动鼠标，移入和移出游戏。",
    L"在被控机采集，用主控光标和相对鼠标分别操作一次。"};
constexpr int durations[] = {0, 15, 30, 60, 300, 600};
constexpr int rates[] = {125, 250, 500, 1000};
constexpr int delays[] = {0, 3, 5, 10};
constexpr COLORREF bg = RGB(243, 246, 251), card = RGB(255, 255, 255),
                   ink = RGB(24, 40, 65), muted = RGB(85, 104, 130),
                   edge = RGB(220, 228, 239), blue = RGB(21, 100, 222),
                   pale = RGB(231, 241, 255), green = RGB(0, 129, 99),
                   red = RGB(186, 55, 53), amber = RGB(179, 93, 7);
constexpr COLORREF levels[] = {RGB(228, 234, 243), RGB(119, 178, 250),
                               RGB(246, 171, 63), RGB(132, 96, 217)};

wstring TimeText(int64_t us) {
  const auto seconds = us / 1000000;
  wchar_t s[32];
  swprintf_s(s, L"%02lld:%02lld:%02lld", seconds / 3600, seconds / 60 % 60,
             seconds % 60);
  return s;
}

fs::path OutputRoot() {
  wchar_t exe[32768]{};
  if (!GetModuleFileNameW(nullptr, exe, DWORD(std::size(exe))))
    return {};
  return fs::path(exe).parent_path() / L"Records";
}

// The process receives the folder as its working directory, never as script
// text. Only include probe files, and only expose the final ZIP on success.
bool Archive(const fs::path &folder) {
  wchar_t system[MAX_PATH]{};
  if (!GetSystemDirectoryW(system, MAX_PATH))
    return false;
  auto ps = fs::path(system) / L"WindowsPowerShell\\v1.0\\powershell.exe";
  wstring command =
      LR"ps(powershell.exe -NoLogo -NoProfile -NonInteractive -Command "$ErrorActionPreference='Stop';
    Add-Type -AssemblyName System.IO.Compression.FileSystem;
    $dir=[IO.Directory]::GetCurrentDirectory();
    $temp=$dir+'.zip.partial';
    $n=(Get-Content -LiteralPath ([IO.Path]::Combine($dir,'summary.json')) -Raw | ConvertFrom-Json).sample_files;
    $zip=[IO.Compression.ZipFile]::Open($temp,'Create');
    try {
      function AddRecord($name) {
        $file=[IO.Path]::Combine($dir,$name);
        [void][IO.Compression.ZipFileExtensions]::CreateEntryFromFile($zip,$file,$name,[IO.Compression.CompressionLevel]::Fastest)
      }
      AddRecord 'summary.json'; AddRecord 'events.csv'; AddRecord 'samples.csv';
      for($i=2; $i -le $n; $i++) { AddRecord ('samples-{0:D3}.csv' -f $i) }
    } finally { $zip.Dispose() }
    [IO.File]::Move($temp,$dir+'.zip')")ps";
  STARTUPINFOW startup{};
  startup.cb = sizeof(startup);
  PROCESS_INFORMATION process{};
  if (!CreateProcessW(ps.c_str(), command.data(), nullptr, nullptr, FALSE,
                      CREATE_NO_WINDOW, nullptr, folder.c_str(), &startup, &process))
    return false;
  CloseHandle(process.hThread);
  WaitForSingleObject(process.hProcess, INFINITE);
  DWORD code = 1;
  GetExitCodeProcess(process.hProcess, &code);
  CloseHandle(process.hProcess);
  return code == 0 && GetFileAttributesW((folder.wstring() + L".zip").c_str()) !=
                          INVALID_FILE_ATTRIBUTES;
}

struct Run {
  Recording recording;
  std::atomic<bool> done{false};
  std::thread worker;
  int error = 0;
  fs::path folder;
  bool zipped = false;
  void start(Settings cfg) {
    worker = std::thread([this, cfg] {
      try {
        error = Record(cfg, recording, folder);
        if (!error && !recording.snapshot().lowSpace)
          zipped = Archive(folder);
      } catch (...) {
        error = 9;
      }
      done = true;
    });
  }
  ~Run() {
    recording.stop = true;
    if (worker.joinable())
      worker.join();
  }
};

enum Font { Small, Body, Bold, Heading, Number, Clock, FontCount };
struct Panel {
  HWND window = nullptr;
  HICON icon = nullptr;
  HFONT fonts[FontCount]{};
  int dpi = 96;
  int px(int n) const { return MulDiv(n, dpi, 96); }
  RECT box(int x, int y, int w, int h) const {
    return {px(x), px(y), px(x + w), px(y + h)};
  }
  HWND item(int id) const { return GetDlgItem(window, id); }
  void label(HDC dc, const wchar_t *s, RECT r, Font font, COLORREF color,
             UINT align = DT_LEFT) const {
    auto old = SelectObject(dc, fonts[font]);
    SetTextColor(dc, color);
    SetBkMode(dc, TRANSPARENT);
    DrawTextW(dc, s, -1, &r,
              DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS | align);
    SelectObject(dc, old);
  }
  void fill(HDC dc, RECT r, COLORREF color, int radius = 0) const {
    auto brush = GetStockObject(DC_BRUSH);
    SetDCBrushColor(dc, color);
    if (!radius) {
      FillRect(dc, &r, HBRUSH(brush));
      return;
    }
    auto oldBrush = SelectObject(dc, brush);
    auto oldPen = SelectObject(dc, GetStockObject(NULL_PEN));
    RoundRect(dc, r.left, r.top, r.right, r.bottom, px(2 * radius), px(2 * radius));
    SelectObject(dc, oldPen);
    SelectObject(dc, oldBrush);
  }
  void make(int id, const wchar_t *caption, DWORD style = BS_OWNERDRAW) {
    CreateWindowExW(0, L"BUTTON", caption, WS_CHILD | WS_VISIBLE | WS_TABSTOP | style,
                    0, 0, 0, 0, window, HMENU(INT_PTR(id)), GetModuleHandleW(nullptr),
                    nullptr);
  }
  void combo(int id, std::initializer_list<const wchar_t *> choices, int selected) {
    HWND h = CreateWindowExW(0, L"COMBOBOX", nullptr,
                             WS_CHILD | WS_VISIBLE | WS_TABSTOP | CBS_DROPDOWNLIST |
                                 CBS_HASSTRINGS | CBS_OWNERDRAWFIXED,
                             0, 0, 0, 0, window, HMENU(INT_PTR(id)),
                             GetModuleHandleW(nullptr), nullptr);
    for (auto choice : choices)
      SendMessageW(h, CB_ADDSTRING, 0, LPARAM(choice));
    SendMessageW(h, CB_SETCURSEL, selected, 0);
  }
  int selection(int id) const {
    int selected = int(SendMessageW(item(id), CB_GETCURSEL, 0, 0));
    return selected == CB_ERR ? 0 : selected;
  }
  void create(HWND hwnd) {
    window = hwnd;
    icon = LoadIconW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1));
    for (int i = 1; i <= kSceneCount; ++i)
      make(i, names[i - 1]);
    combo(Duration,
          {L"持续至手动结束", L"15 秒", L"30 秒", L"1 分钟", L"5 分钟", L"10 分钟"}, 0);
    combo(Frequency, {L"125 Hz", L"250 Hz", L"500 Hz", L"1000 Hz"}, 1);
    combo(Delay, {L"立即开始", L"3 秒", L"5 秒", L"10 秒"}, 1);
    make(Shortcuts, L"采集快捷键", BS_AUTOCHECKBOX);
    CheckDlgButton(window, Shortcuts, BST_CHECKED);
    make(Pause, L"开始采集");
    make(Mark, L"添加标记");
    make(Stop, L"结束并保存");
    make(Folder, L"打开记录目录");
    make(Result, L"查看结果");
  }
  void layout(int target, const RECT *suggested = nullptr) {
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    const auto monitor = suggested
                             ? MonitorFromRect(suggested, MONITOR_DEFAULTTONEAREST)
                             : MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST);
    GetMonitorInfoW(monitor, &mi);
    RECT area = mi.rcWork;
    dpi =
        std::max(64, std::min({target, MulDiv(area.right - area.left - 32, 96, width),
                               MulDiv(area.bottom - area.top - 24, 96, height + 44)}));
    auto adjust = reinterpret_cast<decltype(&AdjustWindowRectExForDpi)>(
        GetProcAddress(GetModuleHandleW(L"user32.dll"), "AdjustWindowRectExForDpi"));
    auto r = box(0, 0, width, height);
    const auto style = DWORD(GetWindowLongPtrW(window, GWL_STYLE));
    if (adjust)
      adjust(&r, style, FALSE, 0, target);
    else
      AdjustWindowRectEx(&r, style, FALSE, 0);
    const int w = r.right - r.left, h = r.bottom - r.top;
    SetWindowPos(window, nullptr,
                 suggested ? suggested->left : (area.left + area.right - w) / 2,
                 suggested ? suggested->top : (area.top + area.bottom - h) / 2, w, h,
                 SWP_NOZORDER | SWP_NOACTIVATE);
    const int sizes[] = {13, 14, 15, 19, 24, 30};
    for (int i = 0; i < FontCount; ++i) {
      if (fonts[i])
        DeleteObject(fonts[i]);
      fonts[i] =
          CreateFontW(-px(sizes[i]), 0, 0, 0, i >= Bold ? FW_SEMIBOLD : FW_NORMAL,
                      FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                      CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH,
                      i >= Number ? L"Segoe UI" : L"Microsoft YaHei UI");
    }
    auto place = [&](int id, int x, int y, int w0, int h0) {
      HWND control = item(id);
      SendMessageW(control, WM_SETFONT, WPARAM(fonts[Body]), FALSE);
      MoveWindow(control, px(x), px(y), px(w0), px(h0), TRUE);
    };
    place(Folder, 652, 13, 128, 34);
    for (int i = 1; i <= kSceneCount; ++i)
      place(i, 30, 118 + (i - 1) * 44, 168, 40);
    place(Duration, 246, 316, 196, 200);
    place(Frequency, 458, 316, 138, 200);
    place(Delay, 612, 316, 148, 200);
    for (int i = Duration; i <= Delay; ++i) {
      SendMessageW(item(i), CB_SETITEMHEIGHT, 0, px(26));
      SendMessageW(item(i), CB_SETITEMHEIGHT, WPARAM(-1), px(26));
    }
    place(Pause, 246, 365, 188, 44);
    place(Mark, 446, 365, 142, 44);
    place(Stop, 600, 365, 160, 44);
    place(Shortcuts, 246, 423, 114, 24);
    place(Result, 652, 494, 128, 36);
    InvalidateRect(window, nullptr, TRUE);
  }
  ~Panel() {
    for (auto f : fonts)
      if (f)
        DeleteObject(f);
  }
};

struct Window : Panel {
  fs::path root = OutputRoot(), lastFolder;
  std::unique_ptr<Run> run;
  Progress progress;
  int scene = 1, countdown = 0;
  ULONGLONG deadline = 0;
  bool closing = false, hasZip = false, warning = false, registered = false;
  wstring message, unavailable;

  bool saving() const { return run && (run->recording.stop || progress.saving); }

  void hotkeys(bool enable) {
    if (enable == registered)
      return;
    unavailable.clear();
    registered = enable;
    for (int i = 1; i <= Stop; ++i) {
      if (!enable) {
        UnregisterHotKey(window, i);
        continue;
      }
      int vk = i <= kSceneCount ? '0' + i : VK_F8 + i - Mark;
      if (!RegisterHotKey(window, i, MOD_CONTROL | MOD_SHIFT | MOD_NOREPEAT, vk)) {
        unavailable += L" ";
        unavailable += i <= kSceneCount ? std::to_wstring(i)
                                        : L"F" + std::to_wstring(i - Mark + 8);
      }
    }
  }

  void update() {
    bool busy = run || countdown;
    bool ending = saving();
    if (ending || !busy)
      hotkeys(false);
    if (!busy)
      KillTimer(window, 1);
    SetWindowTextW(item(Pause), countdown         ? L"取消倒计时"
                                : ending          ? L"正在保存…"
                                : !run            ? L"开始采集"
                                : progress.paused ? L"继续采集"
                                                  : L"暂停采集");
    for (int i = Duration; i <= Shortcuts; ++i)
      EnableWindow(item(i), !busy);
    for (int i = 1; i <= kSceneCount; ++i)
      EnableWindow(item(i), !ending);
    EnableWindow(item(Pause), !ending);
    EnableWindow(item(Mark), run && !progress.paused && !ending);
    EnableWindow(item(Stop), run && !ending);
    SetWindowTextW(item(Result), hasZip ? L"定位 ZIP" : L"查看原始记录");
    ShowWindow(item(Result), !busy && !lastFolder.empty() ? SW_SHOWNA : SW_HIDE);
    InvalidateRect(window, nullptr, FALSE);
    for (int id : {int(Pause), int(Mark), int(Stop), int(Result)})
      InvalidateRect(item(id), nullptr, FALSE);
  }

  bool ensureRoot() {
    std::error_code ec;
    if (!root.empty() && (fs::create_directory(root, ec) || fs::is_directory(root, ec)))
      return true;
    wchar_t path[MAX_PATH]{};
    if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_LOCAL_APPDATA, nullptr, 0, path))) {
      root = fs::path(path) / L"Farlink" / L"MouseProbe" / L"Records";
      fs::create_directories(root, ec);
      if (!ec)
        return true;
    }
    message = L"无法创建记录目录，请将采集器解压到可写目录。";
    warning = true;
    InvalidateRect(window, nullptr, FALSE);
    return false;
  }

  void open(int id) {
    if (id == Folder && !ensureRoot())
      return;
    const auto path = id == Folder ? root : lastFolder;
    if (id == Result && hasZip) {
      auto zip = path.wstring() + L".zip";
      auto pidl = ILCreateFromPathW(zip.c_str());
      if (pidl) {
        HRESULT hr = SHOpenFolderAndSelectItems(pidl, 0, nullptr, 0);
        CoTaskMemFree(pidl);
        if (SUCCEEDED(hr))
          return;
      }
    }
    if (INT_PTR(ShellExecuteW(window, L"open", path.c_str(), nullptr, nullptr,
                              SW_SHOWNORMAL)) <= 32)
      MessageBoxW(window, path.c_str(), L"无法打开记录目录", MB_OK | MB_ICONWARNING);
  }

  void select(int id) {
    if (scene == id)
      return;
    InvalidateRect(item(scene), nullptr, FALSE);
    scene = id;
    if (run)
      run->recording.request(scene);
    InvalidateRect(item(scene), nullptr, FALSE);
    InvalidateRect(window, nullptr, FALSE);
  }

  void begin() {
    countdown = 0;
    progress = {};
    progress.scene = scene;
    warning = false;
    message.clear();
    try {
      run = std::make_unique<Run>();
      run->start(
          {scene, durations[selection(Duration)], rates[selection(Frequency)], root});
      hotkeys(IsDlgButtonChecked(window, Shortcuts) == BST_CHECKED);
    } catch (...) {
      run.reset();
      warning = true;
      message = L"无法启动采集线程，请稍后重试。";
    }
    update();
  }

  void command(int id) {
    if (id == Folder || (id == Result && !lastFolder.empty())) {
      open(id);
      return;
    }
    if (saving())
      return;
    if (id == Shortcuts) {
      InvalidateRect(window, nullptr, FALSE);
    } else if (id >= 1 && id <= kSceneCount) {
      select(id);
    } else if (id == Pause && !run) {
      if (countdown) {
        countdown = 0;
      } else if (ensureRoot()) {
        if (!SetTimer(window, 1, 100, nullptr)) {
          warning = true;
          message = L"无法初始化计时器，请重新启动采集器。";
          update();
          return;
        }
        countdown = delays[selection(Delay)];
        if (!countdown) {
          begin();
          return;
        }
        deadline = GetTickCount64() + countdown * 1000;
      }
      update();
    } else if (run && (id == Pause || id == Mark)) {
      run->recording.request(id);
    } else if (run && id == Stop) {
      run->recording.stop = true;
      update();
    }
  }

  void tick() {
    if (countdown) {
      const auto now = GetTickCount64();
      if (now >= deadline) {
        begin();
        return;
      }
      int before = countdown;
      countdown = int((deadline - now + 999) / 1000);
      if (before != countdown)
        InvalidateRect(window, nullptr, FALSE);
    }
    if (!run)
      return;
    const bool done = run->done;
    const bool wasPaused = progress.paused, wasSaving = saving();
    progress = run->recording.snapshot();
    if (!done) {
      if (wasPaused != progress.paused || wasSaving != saving())
        update();
      if (!IsIconic(window) && !saving() && !progress.paused) {
        auto region = box(225, 0, 555, 281);
        InvalidateRect(window, &region, FALSE);
        auto status = box(0, 482, width, 66);
        InvalidateRect(window, &status, FALSE);
      }
      return;
    }
    lastFolder = run->folder;
    hasZip = run->zipped;
    warning = true;
    if (progress.lowSpace)
      message = L"磁盘可用空间不足 64 MB，已停止采集。请检查原始记录。";
    else if (run->error)
      message = L"记录写入失败，请检查目录权限和磁盘空间。错误码 " +
                std::to_wstring(run->error);
    else if (!hasZip)
      message = L"ZIP 生成失败。已保留原始记录，可手动压缩该目录。";
    else if (!progress.valid)
      message = L"未获得有效的光标样本，请在已解锁的交互桌面上运行。";
    else if (progress.rawError)
      message =
          L"已保存 ZIP，原始输入不可用。错误码 " + std::to_wstring(progress.rawError);
    else {
      warning = false;
      message = L"已保存  " + lastFolder.filename().wstring() + L".zip";
    }
    run.reset();
    update();
    if (closing) {
      closing = false;
      if (warning && IsWindowVisible(window))
        MessageBoxW(window, message.c_str(), title, MB_OK | MB_ICONWARNING);
      DestroyWindow(window);
    }
  }

  void drawItem(const DRAWITEMSTRUCT &d) const {
    int id = int(d.CtlID);
    RECT r = d.rcItem;
    bool disabled = d.itemState & ODS_DISABLED;
    bool down = d.itemState & ODS_SELECTED;
    if (d.CtlType == ODT_COMBOBOX) {
      bool highlight = down && !(d.itemState & ODS_COMBOBOXEDIT);
      fill(d.hDC, r, disabled ? bg : highlight ? pale : card);
      if (d.itemID != UINT(-1)) {
        wchar_t text[80]{};
        auto length = SendMessageW(d.hwndItem, CB_GETLBTEXTLEN, d.itemID, 0);
        if (length > 0 && length < int(std::size(text)))
          SendMessageW(d.hwndItem, CB_GETLBTEXT, d.itemID, LPARAM(text));
        r.left += px(7);
        label(d.hDC, text, r, Body, disabled ? muted : highlight ? blue : ink);
      }
    } else if (id <= kSceneCount) {
      bool current = id == scene;
      fill(d.hDC, r, card);
      if (current || down)
        fill(d.hDC, r, down ? RGB(212, 231, 255) : pale, 8);
      auto number = box(10, 9, 22, 22);
      fill(d.hDC, number, current ? blue : bg, 6);
      label(d.hDC, std::to_wstring(id).c_str(), number, Small, current ? card : muted,
            DT_CENTER);
      label(d.hDC, names[id - 1], box(42, 0, 124, 40), current ? Bold : Body,
            current ? blue : ink);
    } else {
      bool primary = id == Pause, stop = id == Stop;
      bool outside = id == Result || id == Folder;
      fill(d.hDC, r, outside ? bg : card);
      COLORREF color = disabled  ? RGB(144, 157, 175)
                       : primary ? card
                       : stop    ? red
                                 : blue;
      COLORREF surface = disabled  ? bg
                         : primary ? (down ? RGB(13, 72, 167) : blue)
                         : stop    ? (down ? RGB(255, 221, 217) : RGB(255, 242, 241))
                         : down    ? RGB(211, 229, 253)
                         : outside ? card
                                   : pale;
      fill(d.hDC, r, surface, 9);
      wchar_t caption[64]{};
      GetWindowTextW(d.hwndItem, caption, int(std::size(caption)));
      label(d.hDC, caption, r, outside ? Body : Bold, color, DT_CENTER);
    }
    if ((d.itemState & ODS_FOCUS) && !(d.itemState & ODS_NOFOCUSRECT)) {
      InflateRect(&r, -px(4), -px(4));
      DrawFocusRect(d.hDC, &r);
    }
  }

  void paint(HDC dc) const {
    fill(dc, box(0, 0, width, height), bg);
    DrawIconEx(dc, px(20), px(14), icon, px(32), px(32), 0, nullptr, DI_NORMAL);
    label(dc, title, box(63, 0, 214, 60), Heading, ink);
    const bool ending = saving();
    const wchar_t *state = countdown ? L"准备中"
                           : ending  ? L"保存中"
                           : run     ? progress.paused ? L"已暂停" : L"采集中"
                           : warning ? L"请检查"
                           : !lastFolder.empty() ? L"已完成"
                                                 : L"待采集";
    COLORREF tone = ending || countdown   ? blue
                    : run                 ? (progress.paused ? amber : green)
                    : warning             ? amber
                    : !lastFolder.empty() ? green
                                          : muted;
    fill(dc, box(548, 26, 9, 9), tone, 5);
    label(dc, state, box(565, 0, 78, 60), Body, tone);
    fill(dc, box(20, 64, 188, 416), card, 14);
    label(dc, L"采集场景", box(42, 77, 146, 32), Bold, muted);
    fill(dc, box(224, 64, 556, 416), card, 14);
    label(dc, names[scene - 1], box(246, 76, 112, 35), Bold, ink);
    label(dc, hints[scene - 1], box(356, 76, 406, 35), Small, muted);
    fill(dc, box(246, 117, 514, 1), edge);
    auto metric = [&](int x, int w, const wchar_t *name, const wstring &value,
                      bool clock = false) {
      label(dc, name, box(x, 132, w, 20), Small, muted);
      label(dc, value.c_str(), box(x, 153, w, 40), clock ? Clock : Number, ink);
    };
    // A new countdown must not appear to contain the previous run's data.
    const Progress empty{};
    const auto &metrics = countdown ? empty : progress;
    metric(246, 149, countdown ? L"距开始" : L"采集时长",
           TimeText(countdown ? countdown * 1000000LL : metrics.activeUs), true);
    metric(395, 100, L"实测频率",
           metrics.hz ? std::to_wstring(int(metrics.hz + 0.5)) + L" Hz" : L"—");
    metric(495, 107, L"有效样本", std::to_wstring(metrics.valid));
    metric(608, 80, L"回中次数", std::to_wstring(metrics.returns));
    metric(694, 67, L"标记数", std::to_wstring(metrics.markers));
    label(dc, L"最近 20 秒", box(246, 205, 128, 23), Small, muted);
    auto legend = [&](int x, COLORREF color, const wchar_t *text) {
      fill(dc, box(x, 212, 9, 9), color, 5);
      label(dc, text, box(x + 15, 205, 80, 23), Small, muted);
    };
    legend(434, levels[History::Visible], L"可见");
    legend(506, levels[History::Hidden], L"仅隐藏");
    legend(592, levels[History::Evidence], L"吸附线索");
    legend(701, red, L"标记");
    const auto graph = box(246, 235, 514, 20);
    const int span = graph.right - graph.left;
    for (int i = 0; i < History::size; ++i) {
      auto v = metrics.history.at(i);
      RECT bar{graph.left + i * span / History::size, graph.top,
               graph.left + (i + 1) * span / History::size, graph.bottom};
      if (v & History::Marker) {
        bar.top -= px(4);
        bar.bottom += px(4);
      }
      fill(dc, bar, v & History::Marker ? red : levels[v]);
    }
    fill(dc, box(246, 274, 514, 1), edge);
    label(dc, L"采集模式", box(246, 286, 180, 26), Small, muted);
    label(dc, L"目标采样率", box(458, 286, 136, 26), Small, muted);
    label(dc, L"开始前等待", box(612, 286, 136, 26), Small, muted);
    const bool shortcuts = IsDlgButtonChecked(window, Shortcuts) == BST_CHECKED;
    label(dc,
          shortcuts ? L"按住 Ctrl + Shift，再按下方任一键"
                    : L"快捷键已关闭，可用上方按钮操作",
          box(364, 423, 395, 24), Small, muted);
    label(dc,
          L"1–8  切换场景          F8  标记          F9  暂停 / 继续          F10  "
          L"结束并保存",
          box(246, 446, 516, 25), Small, shortcuts ? muted : RGB(147, 157, 172));
    wstring info = message;
    bool alert = warning;
    if (countdown) {
      alert = false;
      info = std::to_wstring(countdown) + L" 秒后开始采集，请切到要测试的窗口。";
    } else if (ending) {
      info = L"正在保存原始记录并生成 ZIP，请稍候…";
    } else if (run) {
      if (!progress.valid && progress.samples) {
        info = L"暂时无法读取光标，请确认 Windows 桌面已解锁。";
        alert = true;
      } else if (!unavailable.empty()) {
        info = L"以下快捷键已被占用，可使用窗口按钮代替。Ctrl + Shift +" + unavailable;
        alert = true;
      } else if (progress.rawError) {
        info = L"无法接收原始输入，仍在记录系统光标状态。";
        alert = true;
      } else if (progress.paused) {
        info = L"采集已暂停。可以切换场景，继续后会写入同一份记录。";
      } else {
        info = L"隐藏样本  " + std::to_wstring(progress.hidden) +
               L"      原始输入包  " + std::to_wstring(progress.rawPackets) +
               L"      错过时隙  " + std::to_wstring(progress.missed);
      }
    } else if (info.empty()) {
      info = L"仅在本机记录鼠标和窗口状态。可最小化采集，结束后自动生成 ZIP。";
    }
    label(dc, info.c_str(), box(23, 487, lastFolder.empty() || run ? 752 : 618, 49),
          Body, alert ? amber : muted);
  }
};

LRESULT CALLBACK Procedure(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  static Window ui;
  switch (msg) {
  case WM_CREATE: {
    ui.create(hwnd);
    auto dpi = reinterpret_cast<decltype(&GetDpiForWindow)>(
        GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetDpiForWindow"));
    ui.layout(dpi ? int(dpi(hwnd)) : 96);
    ui.update();
    return 0;
  }
  case WM_DPICHANGED:
    ui.layout(LOWORD(wp), reinterpret_cast<RECT *>(lp));
    return 0;
  case WM_TIMER:
    ui.tick();
    return 0;
  case WM_COMMAND:
    if (lp && HIWORD(wp) == BN_CLICKED)
      ui.command(LOWORD(wp));
    return 0;
  case WM_HOTKEY:
    if (ui.registered && ui.run)
      ui.command(int(wp));
    return 0;
  case WM_CTLCOLORSTATIC:
  case WM_CTLCOLORBTN:
    SetTextColor(HDC(wp), muted);
    SetBkColor(HDC(wp), card);
    return LRESULT(GetStockObject(WHITE_BRUSH));
  case WM_MEASUREITEM:
    reinterpret_cast<MEASUREITEMSTRUCT *>(lp)->itemHeight = ui.px(26);
    return TRUE;
  case WM_DRAWITEM:
    ui.drawItem(*reinterpret_cast<DRAWITEMSTRUCT *>(lp));
    return TRUE;
  case WM_ERASEBKGND:
    return TRUE;
  case WM_PRINTCLIENT:
    ui.paint(HDC(wp));
    return 0;
  case WM_PAINT: {
    PAINTSTRUCT ps;
    HDC target = BeginPaint(hwnd, &ps);
    HDC dc = CreateCompatibleDC(target);
    HBITMAP bitmap = CreateCompatibleBitmap(target, ui.px(width), ui.px(height));
    auto old = SelectObject(dc, bitmap);
    ui.paint(dc);
    BitBlt(target, 0, 0, ui.px(width), ui.px(height), dc, 0, 0, SRCCOPY);
    SelectObject(dc, old);
    DeleteObject(bitmap);
    DeleteDC(dc);
    EndPaint(hwnd, &ps);
    return 0;
  }
  case WM_CLOSE:
    if (ui.run) {
      ui.closing = true;
      ui.command(Stop);
    } else {
      DestroyWindow(hwnd);
    }
    return 0;
  case WM_DESTROY:
    ui.hotkeys(false);
    KillTimer(hwnd, 1);
    PostQuitMessage(0);
    return 0;
  }
  return DefWindowProcW(hwnd, msg, wp, lp);
}
} // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, LPWSTR, int show) {
  SetProbeDpi();
  if (__argc > 1) {
    if (AttachConsole(ATTACH_PARENT_PROCESS)) {
      FILE *out;
      freopen_s(&out, "CONOUT$", "w", stdout);
    }
    return RunConsole(__argc, __wargv);
  }
  HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_STANDARD_CLASSES};
  InitCommonControlsEx(&controls);
  WNDCLASSW wc{};
  wc.hInstance = instance;
  wc.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(1));
  wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
  wc.lpfnWndProc = Procedure;
  wc.lpszClassName = L"FarlinkMouseProbeWindow";
  if (!RegisterClassW(&wc))
    return 3;
  HWND window = CreateWindowExW(
      0, wc.lpszClassName, title,
      WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_CLIPCHILDREN, CW_USEDEFAULT,
      CW_USEDEFAULT, 800, 548, nullptr, nullptr, instance, nullptr);
  if (!window)
    return 3;
  ShowWindow(window, show);
  UpdateWindow(window);
  MSG msg{};
  while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
    if (!IsDialogMessageW(window, &msg)) {
      TranslateMessage(&msg);
      DispatchMessageW(&msg);
    }
  }
  if (SUCCEEDED(com))
    CoUninitialize();
  return 0;
}
