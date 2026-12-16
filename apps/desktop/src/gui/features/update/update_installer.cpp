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
                                        UpdateAssetKind kind,
                                        std::string_view target_tag) {
  if (!CanAutoInstall(kind)) {
    return {false, "当前安装方式不支持自动更新"};
  }
  std::error_code ec;
  if (!std::filesystem::is_regular_file(asset_path, ec)) {
    return {false, "更新文件不存在"};
  }
  std::string target_version(target_tag);
  if (!target_version.empty() &&
      (target_version.front() == 'v' || target_version.front() == 'V')) {
    target_version.erase(0, 1);
  }
  if (target_version.empty()) {
    return {false, "更新目标版本无效"};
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
         << "EXPECTED_RELEASE=" << ShellQuote(target_version) << "\n"
         << R"SH(exec >>"$LOG" 2>&1
fail() {
  printf '%s\n' "$*" >&2
  exit 1
}
EXPECTED_BASE="${EXPECTED_RELEASE%%[-+]*}"
TARGET_INFO="$TARGET/Contents/Info.plist"
EXPECTED_ID=$(/usr/libexec/PlistBuddy -c 'Print :CFBundleIdentifier' "$TARGET_INFO")
APP_EXEC=$(/usr/libexec/PlistBuddy -c 'Print :CFBundleExecutable' "$TARGET_INFO")
[ -n "$EXPECTED_ID" ] || fail 'Missing installed bundle identifier'
case "$APP_EXEC" in
  *'/'*) fail 'Invalid bundle executable name' ;;
esac
validate_bundle() {
  bundle_info="$1/Contents/Info.plist"
  # Flutter uses an independent integer build number. Accept either version field.
  bundle_release=$(/usr/libexec/PlistBuddy -c 'Print :FarlinkReleaseVersion' "$bundle_info" 2>/dev/null || :)
  case "$bundle_release" in v*|V*) bundle_release="${bundle_release#?}" ;; esac
  [ "$bundle_release" = "$EXPECTED_RELEASE" ] ||
    [ "$(/usr/libexec/PlistBuddy -c 'Print :CFBundleShortVersionString' "$bundle_info")" = "$EXPECTED_BASE" ] || return 1
  [ "$(/usr/libexec/PlistBuddy -c 'Print :CFBundleIdentifier' "$bundle_info")" = "$EXPECTED_ID" ] || return 1
  [ "$(/usr/libexec/PlistBuddy -c 'Print :CFBundleExecutable' "$bundle_info")" = "$APP_EXEC" ] || return 1
  [ -f "$1/Contents/MacOS/$APP_EXEC" ] && [ -x "$1/Contents/MacOS/$APP_EXEC" ]
}
# Keep Developer ID updates on the same Apple team, including certificate
# renewals. A self-signed release has no team: its designated requirement pins
# the certificate, and macOS privacy grants follow that same requirement.
# Ad-hoc builds have neither and use the verified release digest.
SIGNATURE=$(/usr/bin/codesign -dv --verbose=4 "$TARGET" 2>&1 || :)
TEAM=''
PINNED=''
case "$SIGNATURE" in
  *'Authority=Developer ID Application:'*)
    TEAM=$(printf '%s\n' "$SIGNATURE" | /usr/bin/sed -n 's/^TeamIdentifier=//p')
    case "$TEAM" in ''|*[!A-Z0-9]*) fail 'Missing installed Developer ID team' ;; esac ;;
  *'Signature=adhoc'*) ;;
  *'Authority='*)
    PINNED=$(/usr/bin/codesign -d -r- "$TARGET" 2>/dev/null | /usr/bin/sed -n 's/^designated => //p')
    [ -n "$PINNED" ] || fail 'Missing installed signing requirement' ;;
esac
swap_bundles() {
  # Darwin RENAME_SWAP atomically exchanges two directories on one volume.
  # Pass both names as arguments, including quotes and non-ASCII characters.
  /usr/bin/osascript -l JavaScript - "$TARGET" "$NEW_APP" <<'JXA'
ObjC.bindFunction('renamex_np', ['int', ['char *', 'char *', 'unsigned int']]);
function run(paths) {
  if ($.renamex_np(paths[0], paths[1], 2) !== 0) throw Error('Cannot exchange application bundles');
}
JXA
}
MOUNT_DIR=$(/usr/bin/mktemp -d "$STAGING/mount.XXXXXX")
MOUNTED=0
WORK=''
SWAPPED=0
cleanup() {
  if [ "$MOUNTED" -eq 1 ]; then
    /usr/bin/hdiutil detach "$MOUNT_DIR" -quiet 2>/dev/null || true
  fi
  /bin/rmdir "$MOUNT_DIR" 2>/dev/null || true
  if [ "$SWAPPED" -eq 1 ] && ! swap_bundles; then
    printf 'Rollback failed. Original bundle retained at %s\n' "$NEW_APP" >&2
    return
  fi
  if [ -n "$WORK" ]; then /bin/rm -rf "$WORK"; fi
}
trap cleanup EXIT
/usr/bin/hdiutil attach "$DMG" -nobrowse -readonly -mountpoint "$MOUNT_DIR" -quiet || fail 'Failed to mount update image'
MOUNTED=1
SRC_APP=$(/usr/bin/find "$MOUNT_DIR" -maxdepth 1 -type d -name '*.app' -print -quit)
[ -n "$SRC_APP" ] || fail 'No application bundle in update package'
validate_bundle "$SRC_APP" || fail 'Staged bundle version does not match target release'
WORK=$(/usr/bin/mktemp -d "${TARGET}.update.XXXXXX")
NEW_APP="$WORK/${TARGET##*/}"
/usr/bin/ditto "$SRC_APP" "$NEW_APP"
if [ -n "$TEAM" ]; then
  /usr/bin/codesign --verify --strict --deep -R="anchor apple generic and certificate leaf[field.1.2.840.113635.100.6.1.13] exists and certificate leaf[subject.OU] = \"$TEAM\"" "$NEW_APP" || fail 'Developer ID signature mismatch'
elif [ -n "$PINNED" ]; then
  /usr/bin/codesign --verify --strict --deep -R="$PINNED" "$NEW_APP" || fail 'Signing identity mismatch'
fi
/usr/bin/xattr -dr com.apple.quarantine "$NEW_APP" 2>/dev/null || true
validate_bundle "$NEW_APP" || fail 'Copied bundle version does not match target release'
/usr/bin/cmp -s "$SRC_APP/Contents/MacOS/$APP_EXEC" "$NEW_APP/Contents/MacOS/$APP_EXEC" || fail 'Staged executable copy is incomplete'
NEW_ID=$(/usr/bin/stat -f '%d:%i' "$NEW_APP")
i=0
while kill -0 "$PID" 2>/dev/null; do
  if [ "$i" -ge 300 ]; then fail 'Timed out waiting for Farlink to exit'; fi
  /bin/sleep 0.1
  i=$((i + 1))
done
swap_bundles || fail 'Failed to replace installed bundle'
SWAPPED=1
validate_bundle "$TARGET" && [ "$(/usr/bin/stat -f '%d:%i' "$TARGET")" = "$NEW_ID" ] ||
  fail 'Installed bundle verification failed'
/usr/bin/hdiutil detach "$MOUNT_DIR" -quiet
MOUNTED=0
/usr/bin/open -n "$TARGET" || fail 'Could not launch installed application'
SWAPPED=0
cleanup
trap - EXIT
/bin/rm -rf "$STAGING"
)SH";

  try {
    private_file::Write(script_path, script.str());
  } catch (...) {
    return {false, "无法写入更新脚本"};
  }
  if (::chmod(script_path.c_str(), 0700) != 0) {
    return {false, "无法设置更新脚本权限"};
  }

  const pid_t child = ::fork();
  if (child < 0) {
    return {false, "无法启动更新进程"};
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
    ::execl("/bin/sh", "/bin/sh", script_path.c_str(), static_cast<char*>(nullptr));
    ::_exit(127);
  }
  return {true, {}};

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
     << "$dest = " << PowerShellSingleQuote(PathToUtf8(install_dir)) << "\n"
     << "$exe = Join-Path $dest 'farlink_app.exe'\n"
     << "$targetTag = " << PowerShellSingleQuote(target_version) << "\n"
     << "$pidToWait = " << pid << "\n"
     << R"PS(function ConvertTo-ReleaseVersion([string]$value) {
  $match = [regex]::Match($value.Trim(), '\A[vV]?(?<core>[0-9]+(?:\.[0-9]+){2,3})(?<suffix>(?:-[0-9A-Za-z]+(?:[.-][0-9A-Za-z]+)*)?(?:\+[0-9A-Za-z]+(?:[.-][0-9A-Za-z]+)*)?)\z')
  if (-not $match.Success) { throw "Invalid or missing product version: $value" }
  $core = [version]$match.Groups['core'].Value
  return [pscustomobject]@{
    Numeric = [version]::new($core.Major, $core.Minor, $core.Build, [Math]::Max(0, $core.Revision))
    Suffix = $match.Groups['suffix'].Value
  }
}
function Assert-TargetVersion([string]$path, [bool]$installer = $false) {
  if (-not (Test-Path -LiteralPath $path -PathType Leaf)) { throw "Expected binary is missing: $path" }
  $info = [System.Diagnostics.FileVersionInfo]::GetVersionInfo($path)
  $actual = ConvertTo-ReleaseVersion $info.ProductVersion
  # Flutter stamps the numeric base, optionally followed by its build number.
  # Inno can instead expose the full release tag or a numeric revision.
  if ($actual.Numeric -eq $targetVersion.Numeric -and
      ($actual.Suffix -ceq $targetVersion.Suffix -or !$actual.Suffix -or
       (!$installer -and $actual.Suffix -match '^\+[0-9]+$'))) { return }
  if ($installer -and !$actual.Suffix -and $targetVersion.Suffix -match '(?:^|[.-])([0-9]+)$') {
    $expected = [version]::new($targetVersion.Numeric.Major, $targetVersion.Numeric.Minor,
                               $targetVersion.Numeric.Build, [int]$Matches[1])
    if ($actual.Numeric -eq $expected) { return }
  }
  throw "Product version '$($info.ProductVersion)' does not match target '$targetTag': $path"
}
try {
  $targetVersion = ConvertTo-ReleaseVersion $targetTag
  $expectedExeHash = $null
  $expectedAppHash = $null
)PS";

  if (kind == UpdateAssetKind::windows_setup_exe) {
    ps << "  $setup = " << PowerShellSingleQuote(PathToUtf8(asset_path)) << "\n"
       << "  Assert-TargetVersion $setup $true\n";
  } else {
    const auto extract_dir = staging / "extracted";
    ps << "  $zip = " << PowerShellSingleQuote(PathToUtf8(asset_path)) << "\n"
       << "  $extract = " << PowerShellSingleQuote(PathToUtf8(extract_dir)) << "\n"
       << R"PS(  if (Test-Path -LiteralPath $extract) { Remove-Item -LiteralPath $extract -Recurse -Force }
  Expand-Archive -LiteralPath $zip -DestinationPath $extract -Force
  $source = $extract
  $children = @(Get-ChildItem -LiteralPath $extract -Force)
  if ($children.Count -eq 1 -and $children[0].PSIsContainer) { $source = $children[0].FullName }
  $sourceExe = Join-Path $source 'farlink_app.exe'
  Assert-TargetVersion $sourceExe
  $expectedExeHash = (Get-FileHash -LiteralPath $sourceExe -Algorithm SHA256).Hash
  $expectedAppHash = (Get-FileHash -LiteralPath (Join-Path $source 'data\app.so') -Algorithm SHA256).Hash
)PS";
  }
  ps << R"PS(  $parent = Get-Process -Id $pidToWait -ErrorAction SilentlyContinue
  if ($null -ne $parent -and -not $parent.WaitForExit(30000)) {
    throw 'Timed out waiting for Farlink to exit; application was not relaunched'
  }
)PS";
  if (kind == UpdateAssetKind::windows_setup_exe) {
    ps << R"PS(  $machineDir = Join-Path ([Environment]::GetFolderPath('ProgramFiles')) 'Farlink'
  $scope = if ($dest -eq $machineDir) { '/ALLUSERS' } else { '/CURRENTUSER' }
  $arguments = @($scope, '/SP-', '/VERYSILENT', '/SUPPRESSMSGBOXES', '/NORESTART',
                  '/CLOSEAPPLICATIONS', '/NORESTARTAPPLICATIONS', ('/DIR="' + $dest + '"'))
  $proc = Start-Process -FilePath $setup -ArgumentList $arguments -PassThru -WindowStyle Hidden
  $null = $proc.Handle
  if (-not $proc.WaitForExit(300000)) { throw 'Timed out waiting for setup; application was not relaunched' }
  $proc.Refresh()
  if ($proc.ExitCode -ne 0) { throw "Installer exited with code $($proc.ExitCode)" }
)PS";
  } else {
    ps << R"PS(  Get-ChildItem -LiteralPath $source -Force | ForEach-Object {
    if ($_.Name -in @('config.ini', 'logs', 'flutter_ui_prefs.json') -or $_.Name -like '*.db') { return }
    $item = $_.FullName
    for ($attempt = 1; $attempt -le 10; $attempt++) {
      try {
        Copy-Item -LiteralPath $item -Destination $dest -Recurse -Force
        break
      } catch {
        if ($attempt -eq 10) { throw }
        Start-Sleep -Milliseconds 300
      }
    }
  }
)PS";
  }
  ps << R"PS(  Assert-TargetVersion $exe
  if ($null -ne $expectedExeHash) {
    $installedExeHash = (Get-FileHash -LiteralPath $exe -Algorithm SHA256).Hash
    $installedAppHash = (Get-FileHash -LiteralPath (Join-Path $dest 'data\app.so') -Algorithm SHA256).Hash
    if ($installedExeHash -ne $expectedExeHash -or $installedAppHash -ne $expectedAppHash) {
      throw 'Installed Flutter binaries do not match the staged update'
    }
  }
  Start-Process -FilePath $exe -WorkingDirectory $dest
  Remove-Item -LiteralPath $staging -Recurse -Force -ErrorAction SilentlyContinue
} catch {
  $_ | Out-String | Set-Content -LiteralPath $logPath -Encoding UTF8
  exit 1
}
)PS";
  try {
    private_file::Write(script_path, ps.str());
  } catch (...) {
    return {false, "无法写入更新脚本"};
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
  si.cb = static_cast<DWORD>(sizeof(si));
  si.dwFlags = STARTF_USESHOWWINDOW;
  si.wShowWindow = SW_HIDE;
  PROCESS_INFORMATION pi{};
  // Do not combine DETACHED_PROCESS with CREATE_NO_WINDOW: on Windows
  // powershell.exe exits immediately without running -File when both are set.
  if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE,
                      CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
    return {false, "无法启动更新进程"};
  }
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);
  return {true, {}};
#else
  (void)asset_path;
  return {false, "当前平台不支持自动更新"};
#endif
}

}  // namespace crossdesk::updates
