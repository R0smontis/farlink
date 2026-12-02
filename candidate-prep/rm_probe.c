#include <windows.h>
#include <restartmanager.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>
#pragma comment(lib, "rstrtmgr.lib")
static volatile LONG g_shows = 0, g_fg = 0;
static void CALLBACK Ev(HWINEVENTHOOK h, DWORD e, HWND w, LONG o, LONG c, DWORD t, DWORD tm) {
  (void)h; (void)t; (void)tm;
  if (!w || o != OBJID_WINDOW || c != 0) return;
  if (GetAncestor(w, GA_ROOT) != w) return;
  if (e == EVENT_OBJECT_SHOW) InterlockedIncrement(&g_shows);
  else InterlockedIncrement(&g_fg);
}
static void Pump(DWORD ms) {
  ULONGLONG end = GetTickCount64() + ms; MSG m;
  while (GetTickCount64() < end) {
    while (PeekMessageW(&m, NULL, 0, 0, PM_REMOVE)) { TranslateMessage(&m); DispatchMessageW(&m); }
    Sleep(10);
  }
}
int wmain(int argc, wchar_t** argv) {
  if (argc < 3) { wprintf(L"usage: rm_probe list <file> | shutdown <pid>\n"); return 2; }
  DWORD session = 0; WCHAR key[CCH_RM_SESSION_KEY + 1] = {0};
  DWORD rc = RmStartSession(&session, 0, key);
  if (rc != ERROR_SUCCESS) { wprintf(L"rm_start_rc=%lu\n", rc); return 1; }
  if (_wcsicmp(argv[1], L"list") == 0) {
    LPCWSTR files[] = {argv[2]};
    rc = RmRegisterResources(session, 1, files, 0, NULL, 0, NULL);
    wprintf(L"rm_register_rc=%lu\n", rc);
    UINT need = 0, count = 0; DWORD reason = 0;
    rc = RmGetList(session, &need, &count, NULL, &reason);
    if (reason == ERROR_MORE_DATA && need > 0) {
      RM_PROCESS_INFO* info = (RM_PROCESS_INFO*)malloc(need);
      rc = RmGetList(session, &need, &count, info, &reason);
      for (UINT i = 0; i < count; ++i) {
        wprintf(L"rm_app_%u name=%ls pid=%lu service=%ls type=%d\n", i, info[i].strAppName,
                info[i].Process.dwProcessId, info[i].strServiceShortName, (int)info[i].ApplicationType);
      }
      free(info);
    }
    wprintf(L"rm_list_rc=%lu count=%u needed=%u reason=%lu\n", rc, count, need, reason);
  } else if (_wcsicmp(argv[1], L"shutdown") == 0) {
    DWORD pid = (DWORD)wcstoul(argv[2], NULL, 10);
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, pid);
    if (!h) { wprintf(L"open_process_failed=%lu\n", GetLastError()); RmEndSession(session); return 1; }
    FILETIME create = {0}, exit_t = {0}, kernel = {0}, user = {0};
    if (!GetProcessTimes(h, &create, &exit_t, &kernel, &user)) { wprintf(L"get_process_times_failed=%lu\n", GetLastError()); }
    RM_UNIQUE_PROCESS proc; proc.dwProcessId = pid; proc.ProcessStartTime = create;
    rc = RmRegisterResources(session, 0, NULL, 1, &proc, 0, NULL);
    wprintf(L"rm_register_process_rc=%lu pid=%lu\n", rc, pid);
    UINT need = 0, count = 0; DWORD reason = 0;
    rc = RmGetList(session, &need, &count, NULL, &reason);
    if (reason == ERROR_MORE_DATA && need > 0) {
      RM_PROCESS_INFO* info = (RM_PROCESS_INFO*)malloc(need);
      rc = RmGetList(session, &need, &count, info, &reason);
      for (UINT i = 0; i < count; ++i)
        wprintf(L"rm_list_app_%u name=%ls pid=%lu service=%ls type=%d\n", i, info[i].strAppName,
                info[i].Process.dwProcessId, info[i].strServiceShortName, (int)info[i].ApplicationType);
      free(info);
    }
    wprintf(L"rm_list_before_shutdown_rc=%lu count=%u needed=%u reason=%lu\n", rc, count, need, reason);
    HWINEVENTHOOK hs = SetWinEventHook(EVENT_OBJECT_SHOW, EVENT_OBJECT_SHOW, NULL, Ev, 0, 0, WINEVENT_OUTOFCONTEXT);
    HWINEVENTHOOK hf = SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, NULL, Ev, 0, 0, WINEVENT_OUTOFCONTEXT);
    ULONGLONG t0 = GetTickCount64();
    rc = RmShutdown(session, 0, NULL);
    wprintf(L"rm_shutdown_rc=%lu flags=0 elapsed_ms=%llu\n", rc, GetTickCount64() - t0);
    DWORD wr = WaitForSingleObject(h, 20000);
    DWORD code = 0; GetExitCodeProcess(h, &code);
    Pump(500);
    wprintf(L"rm_wait=%lu exit_code=%lu shows=%ld foregrounds=%ld\n", wr, code, g_shows, g_fg);
    if (hs) UnhookWinEvent(hs); if (hf) UnhookWinEvent(hf);
    CloseHandle(h);
  } else {
    wprintf(L"unknown mode\n");
  }
  RmEndSession(session);
  return 0;
}
