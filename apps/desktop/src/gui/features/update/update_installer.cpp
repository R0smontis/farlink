#include "update_installer.h"

#include <cstdlib>
#include <fstream>
#include <sstream>
#include <system_error>

#include "private_file.h"

#if defined(__APPLE__)
#include <fcntl.h>
#include <mach-o/dyld.h>
#include <sys/stat.h>
#include <unistd.h>
#elif defined(_WIN32)
#include <Windows.h>
#endif

namespace crossdesk::updates {
namespace {

std::string SanitizeTagForPath(std::string_view tag) {
  std::string out;
  out.reserve(tag.size());
  for (char c : tag) {
    if ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') ||
        (c >= 'a' && c <= 'z') || c == '.' || c == '-' || c == '_') {
      out.push_back(c);
    } else {
      out.push_back('_');
    }
  }
  return out.empty() ? "latest" : out;
}

#if defined(__APPLE__)
std::filesystem::path CurrentExecutablePath() {
  uint32_t size = 0;
  _NSGetExecutablePath(nullptr, &size);
  if (size == 0) return {};
  std::string buf(size, '\0');
  if (_NSGetExecutablePath(buf.data(), &size) != 0) return {};
  std::error_code ec;
  return std::filesystem::canonical(std::filesystem::path(buf.c_str()), ec);
}

std::filesystem::path CurrentMacAppBundle() {
  auto p = CurrentExecutablePath();
  if (p.empty()) return {};
  // Expected layout: <Something>.app/Contents/MacOS/<binary>
  const auto macos = p.parent_path();
  const auto contents = macos.parent_path();
  const auto bundle = contents.parent_path();
  if (macos.filename() == "MacOS" && contents.filename() == "Contents" &&
      bundle.extension() == ".app") {
    return bundle;
  }
  return {};
}

std::string ShellQuote(const std::string& raw) {
  std::string out = "'";
  for (char c : raw) {
    if (c == '\'') out += "'\\''";
    else out.push_back(c);
  }
  out.push_back('\'');
  return out;
}
#elif defined(_WIN32)
std::filesystem::path CurrentExecutablePath() {
  std::wstring buf(MAX_PATH, L'\0');
  for (;;) {
    const DWORD len = GetModuleFileNameW(nullptr, buf.data(),
                                         static_cast<DWORD>(buf.size()));
    if (len == 0) return {};
    if (len < buf.size() - 1) {
      buf.resize(len);
      return std::filesystem::path(buf);
    }
    buf.resize(buf.size() * 2);
  }
}

std::string PathToUtf8(const std::filesystem::path& path) {
  const auto u8 = path.u8string();
  return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
}

std::string PowerShellSingleQuote(const std::string& raw) {
  std::string out = "'";
  for (char c : raw) {
    if (c == '\'') out += "''";
    else out.push_back(c);
  }
  out.push_back('\'');
  return out;
}
#endif

}  // namespace

std::filesystem::path UpdateStagingDirectory(
    const std::filesystem::path& cache_dir, std::string_view tag) {
  return cache_dir / "updates" / SanitizeTagForPath(tag);
}

bool CanAutoInstall(UpdateAssetKind kind) {
#if defined(__APPLE__)
  if (kind != UpdateAssetKind::macos_dmg) return false;
  const auto bundle = CurrentMacAppBundle();
  if (bundle.empty()) return false;
  const auto parent = bundle.parent_path();
  return ::access(parent.c_str(), W_OK) == 0 && ::access(bundle.c_str(), W_OK) == 0;
#elif defined(_WIN32)
  if (kind != UpdateAssetKind::windows_setup_exe &&
      kind != UpdateAssetKind::windows_portable_zip) {
    return false;
  }
  const auto exe = CurrentExecutablePath();
  if (exe.empty()) return false;
  if (kind == UpdateAssetKind::windows_portable_zip) {
    const auto dir = exe.parent_path();
    const auto probe = dir / ".farlink_update_write_test";
    std::ofstream f(probe, std::ios::binary);
    if (!f.is_open()) return false;
    f.close();
    std::error_code ec;
    std::filesystem::remove(probe, ec);
  }
  return true;
#else
  (void)kind;
  return false;
#endif
}

InstallLaunchResult LaunchStagedInstall(const std::filesystem::path& asset_path,
                                        UpdateAssetKind kind) {
  if (!CanAutoInstall(kind)) {
    return {.launched = false, .error = "当前安装方式不支持自动更新"};
  }
  std::error_code ec;
  if (!std::filesystem::is_regular_file(asset_path, ec)) {
    return {.launched = false, .error = "更新文件不存在"};
  }

#if defined(__APPLE__)
  const auto bundle = CurrentMacAppBundle();
  const auto staging = asset_path.parent_path();
  const auto script_path = staging / "apply_update.sh";
  const auto log_path = staging / "apply_update.log";
  const pid_t pid = ::getpid();

  std::ostringstream script;
  script << "#!/bin/sh\n"
         << "set -eu\n"
         << "PID=" << pid << "\n"
         << "DMG=" << ShellQuote(asset_path.string()) << "\n"
         << "TARGET=" << ShellQuote(bundle.string()) << "\n"
         << "STAGING=" << ShellQuote(staging.string()) << "\n"
         << "LOG=" << ShellQuote(log_path.string()) << "\n"
         << "exec >>\"$LOG\" 2>&1\n"
         << "i=0\n"
         << "while kill -0 \"$PID\" 2>/dev/null; do\n"
         << "  i=$((i + 1))\n"
         << "  if [ \"$i\" -gt 300 ]; then break; fi\n"
         << "  sleep 0.1\n"
         << "done\n"
         << "MOUNT_DIR=\"$STAGING/mount\"\n"
         << "mkdir -p \"$MOUNT_DIR\"\n"
         << "cleanup() {\n"
         << "  hdiutil detach \"$MOUNT_DIR\" -quiet 2>/dev/null || true\n"
         << "}\n"
         << "trap cleanup EXIT\n"
         << "hdiutil attach \"$DMG\" -nobrowse -readonly -mountpoint \"$MOUNT_DIR\" -quiet\n"
         << "SRC_APP=\"\"\n"
         << "for cand in \"$MOUNT_DIR\"/*.app; do\n"
         << "  if [ -d \"$cand\" ]; then SRC_APP=\"$cand\"; break; fi\n"
         << "done\n"
         << "if [ -z \"$SRC_APP\" ]; then exit 1; fi\n"
         << "NEW_APP=\"${TARGET}.new\"\n"
         << "BAK_APP=\"${TARGET}.bak\"\n"
         << "rm -rf \"$NEW_APP\" \"$BAK_APP\"\n"
         << "ditto \"$SRC_APP\" \"$NEW_APP\"\n"
         << "xattr -dr com.apple.quarantine \"$NEW_APP\" 2>/dev/null || true\n"
         << "mv \"$TARGET\" \"$BAK_APP\"\n"
         << "if mv \"$NEW_APP\" \"$TARGET\"; then\n"
         << "  rm -rf \"$BAK_APP\"\n"
         << "else\n"
         << "  mv \"$BAK_APP\" \"$TARGET\" 2>/dev/null || true\n"
         << "  exit 1\n"
         << "fi\n"
         << "cleanup\n"
         << "open -n \"$TARGET\" || open \"$TARGET\"\n"
         << "rm -rf \"$STAGING\"\n";

  try {
    private_file::Write(script_path, script.str());
  } catch (...) {
    return {.launched = false, .error = "无法写入更新脚本"};
  }
  if (::chmod(script_path.c_str(), 0700) != 0) {
    return {.launched = false, .error = "无法设置更新脚本权限"};
  }

  const pid_t child = ::fork();
  if (child < 0) {
    return {.launched = false, .error = "无法启动更新进程"};
  }
  if (child == 0) {
    ::setsid();
    const int devnull = ::open("/dev/null", O_RDWR);
    if (devnull >= 0) {
      ::dup2(devnull, STDIN_FILENO);
      ::dup2(devnull, STDOUT_FILENO);
      ::dup2(devnull, STDERR_FILENO);
      if (devnull > STDERR_FILENO) ::close(devnull);
    }
    const std::string sp = script_path.string();
    ::execl("/bin/sh", "/bin/sh", sp.c_str(), static_cast<char*>(nullptr));
    ::_exit(127);
  }
  return {.launched = true};

#elif defined(_WIN32)
  const auto exe = CurrentExecutablePath();
  const auto install_dir = exe.parent_path();
  const auto staging = asset_path.parent_path();
  const auto script_path = staging / "apply_update.ps1";
  const auto log_path = staging / "apply_update.log";
  const DWORD pid = GetCurrentProcessId();

  std::ostringstream ps;
  // UTF-8 BOM ensures Windows PowerShell 5.1 reads non-ASCII paths as UTF-8.
  ps << "\xEF\xBB\xBF"
     << "$ErrorActionPreference = 'Stop'\n"
     << "$logPath = " << PowerShellSingleQuote(PathToUtf8(log_path)) << "\n"
     << "$staging = " << PowerShellSingleQuote(PathToUtf8(staging)) << "\n"
     << "try {\n"
     << "  $pidToWait = " << pid << "\n"
     << "  $deadline = (Get-Date).AddSeconds(30)\n"
     << "  while ((Get-Date) -lt $deadline) {\n"
     << "    if (-not (Get-Process -Id $pidToWait -ErrorAction SilentlyContinue)) { break }\n"
     << "    Start-Sleep -Milliseconds 150\n"
     << "  }\n";

  if (kind == UpdateAssetKind::windows_setup_exe) {
    ps << "  $setup = " << PowerShellSingleQuote(PathToUtf8(asset_path)) << "\n"
       << "  $exe = " << PowerShellSingleQuote(PathToUtf8(exe)) << "\n"
       << "  $proc = Start-Process -FilePath $setup -ArgumentList "
          "'/VERYSILENT','/SUPPRESSMSGBOXES','/NORESTART','/CLOSEAPPLICATIONS','/FORCECLOSEAPPLICATIONS' "
          "-Wait -PassThru -WindowStyle Hidden\n"
       << "  if ($proc.ExitCode -ne 0) { throw \"Installer exited with code $($proc.ExitCode)\" }\n"
       << "  if (Test-Path -LiteralPath $exe) { Start-Process -FilePath $exe }\n";
  } else {
    const auto extract_dir = staging / "extracted";
    ps << "  $zip = " << PowerShellSingleQuote(PathToUtf8(asset_path)) << "\n"
       << "  $dest = " << PowerShellSingleQuote(PathToUtf8(install_dir)) << "\n"
       << "  $extract = " << PowerShellSingleQuote(PathToUtf8(extract_dir)) << "\n"
       << "  $exe = " << PowerShellSingleQuote(PathToUtf8(exe)) << "\n"
       << "  if (Test-Path -LiteralPath $extract) { Remove-Item -LiteralPath $extract -Recurse -Force }\n"
       << "  Expand-Archive -LiteralPath $zip -DestinationPath $extract -Force\n"
       << "  $source = $extract\n"
       << "  $children = @(Get-ChildItem -LiteralPath $extract)\n"
       << "  if ($children.Count -eq 1 -and $children[0].PSIsContainer) { $source = $children[0].FullName }\n"
       << "  Get-ChildItem -LiteralPath $source -Force | ForEach-Object {\n"
       << "    if ($_.Name -ieq 'config.ini' -or $_.Name -ieq 'data' -or $_.Name -ieq 'logs') { return }\n"
       << "    $item = $_.FullName\n"
       << "    for ($attempt = 1; $attempt -le 10; $attempt++) {\n"
       << "      try {\n"
       << "        Copy-Item -LiteralPath $item -Destination $dest -Recurse -Force\n"
       << "        break\n"
       << "      } catch {\n"
       << "        if ($attempt -eq 10) { throw }\n"
       << "        Start-Sleep -Milliseconds 300\n"
       << "      }\n"
       << "    }\n"
       << "  }\n"
       << "  if (Test-Path -LiteralPath $exe) { Start-Process -FilePath $exe }\n";
  }
  ps << "  Remove-Item -LiteralPath $staging -Recurse -Force -ErrorAction SilentlyContinue\n"
     << "} catch {\n"
     << "  $_ | Out-String | Set-Content -LiteralPath $logPath -Encoding UTF8\n"
     << "  exit 1\n"
     << "}\n";
  try {
    private_file::Write(script_path, ps.str());
  } catch (...) {
    return {.launched = false, .error = "无法写入更新脚本"};
  }

  std::wstring powershell = L"powershell.exe";
  wchar_t sys_dir[MAX_PATH]{};
  const UINT sys_len = GetSystemDirectoryW(sys_dir, MAX_PATH);
  if (sys_len > 0 && sys_len < MAX_PATH) {
    const auto candidate = std::filesystem::path(sys_dir) /
                           L"WindowsPowerShell\\v1.0\\powershell.exe";
    std::error_code ec;
    if (std::filesystem::exists(candidate, ec)) {
      powershell = L"\"" + candidate.wstring() + L"\"";
    }
  }
  std::wstring cmd = powershell +
                     L" -NoProfile -NonInteractive -WindowStyle Hidden "
                     L"-ExecutionPolicy Bypass -File \"" +
                     script_path.wstring() + L"\"";
  STARTUPINFOW si{};
  si.cb = sizeof(si);
  si.dwFlags = STARTF_USESHOWWINDOW;
  si.wShowWindow = SW_HIDE;
  PROCESS_INFORMATION pi{};
  // Do not combine DETACHED_PROCESS with CREATE_NO_WINDOW: on Windows
  // powershell.exe exits immediately without running -File when both are set.
  if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE,
                      CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
    return {.launched = false, .error = "无法启动更新进程"};
  }
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);
  return {.launched = true};
#else
  (void)asset_path;
  return {.launched = false, .error = "当前平台不支持自动更新"};
#endif
}

}  // namespace crossdesk::updates
