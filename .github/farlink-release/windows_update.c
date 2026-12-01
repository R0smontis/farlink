#define WIN32_LEAN_AND_MEAN
#define _WIN32_WINNT 0x0A00
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <iphlpapi.h>
#include <tlhelp32.h>
#include <bcrypt.h>
#include <stdio.h>
#include <stdint.h>
#include <wchar.h>

static FILE *report;
static unsigned shows;
static unsigned activations;
static unsigned updater_events;
static DWORD updater_pid;

static void CALLBACK observe(HWINEVENTHOOK hook, DWORD event, HWND window,
                             LONG object, LONG child, DWORD thread, DWORD time) {
    (void)hook;
    (void)thread;
    if (!window || object != OBJID_WINDOW || child != 0 || GetAncestor(window, GA_ROOT) != window) return;
    DWORD pid = 0;
    GetWindowThreadProcessId(window, &pid);
    if (event == EVENT_OBJECT_SHOW) ++shows;
    else ++activations;
    if (pid == GetCurrentProcessId() || pid == updater_pid) ++updater_events;
    fprintf(report, "event\t%lu\t%lu\t%lu\n", time, event, pid);
}

static void pump(void) {
    MSG message;
    while (PeekMessageW(&message, NULL, 0, 0, PM_REMOVE)) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
}

static BOOL wait_for(HANDLE process, DWORD timeout) {
    const ULONGLONG end = GetTickCount64() + timeout;
    for (;;) {
        const ULONGLONG now = GetTickCount64();
        if (now >= end) return FALSE;
        const DWORD status = MsgWaitForMultipleObjects(1, &process, FALSE, (DWORD)(end - now), QS_ALLINPUT);
        if (status == WAIT_OBJECT_0) return TRUE;
        if (status != WAIT_OBJECT_0 + 1) return FALSE;
        pump();
    }
}

static BOOL calculate_hash(const wchar_t *path, char output[65]) {
    const HANDLE file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, NULL);
    if (file == INVALID_HANDLE_VALUE) return FALSE;
    BCRYPT_ALG_HANDLE algorithm = NULL;
    BCRYPT_HASH_HANDLE hash = NULL;
    BOOL ok = FALSE;
    unsigned char input[64 * 1024], digest[32];
    if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, NULL, 0) < 0) goto cleanup;
    if (BCryptCreateHash(algorithm, &hash, NULL, 0, NULL, 0, 0) < 0) goto cleanup;
    for (;;) {
        DWORD bytes = 0;
        if (!ReadFile(file, input, (DWORD)sizeof(input), &bytes, NULL)) goto cleanup;
        if (!bytes) break;
        if (BCryptHashData(hash, input, bytes, 0) < 0) goto cleanup;
    }
    if (BCryptFinishHash(hash, digest, (ULONG)sizeof(digest), 0) < 0) goto cleanup;
    for (unsigned i = 0; i < 32; ++i) sprintf_s(output + 2 * i, 65U - 2U * i, "%02x", (unsigned)digest[i]);
    ok = TRUE;
cleanup:
    if (hash) BCryptDestroyHash(hash);
    if (algorithm) BCryptCloseAlgorithmProvider(algorithm, 0);
    CloseHandle(file);
    return ok;
}

static DWORD installed_process(const wchar_t *image) {
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return 0;
    PROCESSENTRY32W entry = {0};
    entry.dwSize = (DWORD)sizeof(entry);
    DWORD found = 0;
    for (BOOL more = Process32FirstW(snapshot, &entry); more; more = Process32NextW(snapshot, &entry)) {
        if (_wcsicmp(entry.szExeFile, L"farlink.exe") != 0) continue;
        HANDLE handle = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, entry.th32ProcessID);
        if (!handle) continue;
        wchar_t path[1024];
        DWORD size = ARRAYSIZE(path);
        BOOL match = QueryFullProcessImageNameW(handle, 0, path, &size) && _wcsicmp(path, image) == 0;
        CloseHandle(handle);
        if (match) { found = entry.th32ProcessID; break; }
    }
    CloseHandle(snapshot);
    return found;
}

static BOOL active_connections(DWORD pid, ULONG family) {
    if (!pid) return FALSE;
    ULONG bytes = 0;
    if (GetExtendedTcpTable(NULL, &bytes, FALSE, family, TCP_TABLE_OWNER_PID_CONNECTIONS, 0) != ERROR_INSUFFICIENT_BUFFER) return TRUE;
    void *table = HeapAlloc(GetProcessHeap(), 0, bytes);
    if (!table) return TRUE;
    BOOL established = TRUE;
    if (GetExtendedTcpTable(table, &bytes, FALSE, family, TCP_TABLE_OWNER_PID_CONNECTIONS, 0) == NO_ERROR) {
        established = FALSE;
        if (family == AF_INET) {
            const MIB_TCPTABLE_OWNER_PID *rows = table;
            for (DWORD i = 0; i < rows->dwNumEntries; ++i) {
                if (rows->table[i].dwOwningPid == pid && rows->table[i].dwState == MIB_TCP_STATE_ESTAB) {
                    established = TRUE;
                    break;
                }
            }
        } else {
            const MIB_TCP6TABLE_OWNER_PID *rows = table;
            for (DWORD i = 0; i < rows->dwNumEntries; ++i) {
                if (rows->table[i].dwOwningPid == pid && rows->table[i].dwState == MIB_TCP_STATE_ESTAB) {
                    established = TRUE;
                    break;
                }
            }
        }
    }
    HeapFree(GetProcessHeap(), 0, table);
    return established;
}

static DWORD launch(const wchar_t *exe, wchar_t *arguments, const wchar_t *directory,
                    PROCESS_INFORMATION *process) {
    STARTUPINFOW startup = {0};
    startup.cb = (DWORD)sizeof(startup);
    startup.dwFlags = STARTF_USESHOWWINDOW;
    startup.wShowWindow = SW_HIDE;
    if (!CreateProcessW(exe, arguments, NULL, NULL, FALSE, CREATE_NO_WINDOW,
                        NULL, directory, &startup, process)) return GetLastError();
    CloseHandle(process->hThread);
    return ERROR_SUCCESS;
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE previous, PWSTR parameters, int initial_show) {
    (void)instance;
    (void)previous;
    (void)parameters;
    (void)initial_show;
    wchar_t directory[1024], root[1024], installed[1200], config[1200];
    DWORD length = GetModuleFileNameW(NULL, directory, ARRAYSIZE(directory));
    if (!length || length >= ARRAYSIZE(directory)) return 2;
    wchar_t *end = wcsrchr(directory, L'\\');
    if (!end) return 2;
    *end = 0;
    if (!SetCurrentDirectoryW(directory)) return 2;
    if (_wfopen_s(&report, L"result.tsv", L"wbx") != 0 || !report) return 2;
    setvbuf(report, NULL, _IONBF, 0);
    length = GetEnvironmentVariableW(L"LOCALAPPDATA", root, ARRAYSIZE(root));
    if (!length || length >= ARRAYSIZE(root) - 32) return 3;
    wcscat_s(root, ARRAYSIZE(root), L"\\Programs\\Farlink");
    swprintf_s(installed, ARRAYSIZE(installed), L"%ls\\farlink.exe", root);
    swprintf_s(config, ARRAYSIZE(config), L"%ls\\data\\config.ini", root);
    char host[MAX_COMPUTERNAME_LENGTH + 1];
    DWORD host_length = ARRAYSIZE(host);
    if (!GetComputerNameA(host, &host_length)) return 3;
    fprintf(report, "host\t%s\n", host);
    const DWORD prior = installed_process(installed);
    fprintf(report, "installed_pid\t%lu\n", prior);
    const BOOL busy = active_connections(prior, AF_INET) || active_connections(prior, AF_INET6);
    fprintf(report, "active_connections\t%d\n", busy);
    char digest[65];
    if (calculate_hash(installed, digest)) fprintf(report, "existing_sha256\t%s\n", digest);
    FILE *authorization = NULL;
    if (fopen_s(&authorization, "installer.sha256", "rb") != 0) {
        fputs("inspect_complete\n", report);
        return fclose(report) == 0 ? 0 : 3;
    }
    char expected[66];
    const BOOL matched = fgets(expected, sizeof(expected), authorization) &&
                         calculate_hash(L"farlink-setup.exe", digest) && strncmp(digest, expected, 64) == 0;
    fclose(authorization);
    if (!matched) { fputs("installer_hash_mismatch\n", report); return 4; }
    if (busy) { fputs("active_connections_deferred\n", report); return 5; }
    wchar_t preference[16];
    GetPrivateProfileStringW(L"Settings", L"silent_autostart", L"true", preference, ARRAYSIZE(preference), config);
    const BOOL hidden = _wcsicmp(preference, L"true") == 0 ||
                        _wcsicmp(preference, L"yes") == 0 ||
                        _wcsicmp(preference, L"on") == 0 || wcscmp(preference, L"1") == 0;
    const HWND previous_foreground = GetForegroundWindow();
    HWINEVENTHOOK popup = SetWinEventHook(EVENT_OBJECT_SHOW, EVENT_OBJECT_SHOW, NULL, observe, 0, 0, WINEVENT_OUTOFCONTEXT);
    HWINEVENTHOOK focus = SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, NULL, observe, 0, 0, WINEVENT_OUTOFCONTEXT);
    if (!popup || !focus) { fputs("event_hook_failed\n", report); return 6; }
    wchar_t setup[1200], arguments[3500];
    swprintf_s(setup, ARRAYSIZE(setup), L"%ls\\farlink-setup.exe", directory);
    swprintf_s(arguments, ARRAYSIZE(arguments),
               L"\"%ls\" /SP- /VERYSILENT /SUPPRESSMSGBOXES /NORESTART /CURRENTUSER /CLOSEAPPLICATIONS /NORESTARTAPPLICATIONS /DIR=\"%ls\" /LOG=\"%ls\\installer.log\"",
               setup, root, directory);
    PROCESS_INFORMATION process = {0};
    DWORD status = launch(setup, arguments, directory, &process);
    if (status != ERROR_SUCCESS) { fprintf(report, "setup_launch_error\t%lu\n", status); return 7; }
    updater_pid = process.dwProcessId;
    if (!wait_for(process.hProcess, 90000)) { fputs("setup_wait_timeout\n", report); CloseHandle(process.hProcess); return 7; }
    if (!GetExitCodeProcess(process.hProcess, &status)) status = 1;
    CloseHandle(process.hProcess);
    fprintf(report, "setup_exit\t%lu\n", status);
    if (status != 0 || !calculate_hash(installed, digest)) return 8;
    fprintf(report, "installed_sha256\t%s\n", digest);
    const DWORD lingering = installed_process(installed);
    if (hidden && !lingering) {
        swprintf_s(arguments, ARRAYSIZE(arguments), L"\"%ls\" --autostart", installed);
        status = launch(installed, arguments, root, &process);
        if (status != ERROR_SUCCESS) { fprintf(report, "client_launch_error\t%lu\n", status); return 9; }
        fprintf(report, "new_client_pid\t%lu\n", process.dwProcessId);
        updater_pid = process.dwProcessId;
        (void)wait_for(process.hProcess, 6500);
        CloseHandle(process.hProcess);
    } else {
        fprintf(report, "client_restart_deferred\t%lu\t%d\n", lingering, hidden);
    }
    pump();
    fprintf(report, "foreground_unchanged\t%d\n", previous_foreground == GetForegroundWindow());
    fprintf(report, "window_audit\t%u\t%u\t%u\n", shows, activations, updater_events);
    UnhookWinEvent(popup);
    UnhookWinEvent(focus);
    fputs("complete\n", report);
    return fclose(report) == 0 ? 0 : 10;
}
