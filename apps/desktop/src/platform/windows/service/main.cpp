#include <Windows.h>
#include <SetupAPI.h>

#include <filesystem>
#include <iostream>
#include <string>

#include "../autostart_task.h"
#include "../virtual_keyboard/virtual_keyboard.h"
#include "input_service_security.h"
#include "service_host.h"
#include "unattended_config.h"

namespace {

std::wstring GetExecutablePath() {
  wchar_t path[MAX_PATH] = {0};
  DWORD length = GetModuleFileNameW(nullptr, path, MAX_PATH);
  if (length == 0 || length >= MAX_PATH) {
    return L"";
  }
  return std::wstring(path, length);
}

// Called only after RepairCrossDeskService checked the protected installation
// tree. Never accept an INF path from a bootstrap command or from IPC.
bool StageBundledMttVdd(const std::filesystem::path& executable) {
  const auto inf = executable.parent_path() / L"usbmmidd_v2" / L"mttvdd" / L"MttVDD.inf";
  if (GetFileAttributesW(inf.c_str()) == INVALID_FILE_ATTRIBUTES) {
    const DWORD error = GetLastError();
    return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND;
  }
  const BOOL previous = SetupSetNonInteractiveMode(TRUE);
  const BOOL copied = SetupCopyOEMInfW(inf.c_str(), nullptr, SPOST_PATH,
      SP_COPY_NOOVERWRITE, nullptr, 0, nullptr, nullptr);
  const DWORD error = copied ? ERROR_SUCCESS : GetLastError();
  SetupSetNonInteractiveMode(previous);
  if (error == ERROR_SUCCESS || error == ERROR_FILE_EXISTS) return true;
  std::cerr << "MttVDD staging failed, Windows error " << error << '\n';
  return false;
}

void PrintUsage() {
  std::cout
      << "Farlink Windows input service\n"
      << "  --service    Run under the Windows Service Control Manager\n"
      << "  --console    Run the service loop in console mode\n"
      << "  --install    Install the service for the current executable\n"
      << "  --install-autostart Install and configure automatic startup\n"
      << "  --bootstrap-service [--unattended] Repair the service and stage the display driver\n"
      << "  --migrate-flutter-login Upgrade an existing Flutter login registration\n"
      << "  --enable-flutter-login Register the Flutter tray at sign-in\n"
      << "  --remove-flutter-login Remove this installation's Flutter login task\n"
      << "  --prepare-install Check the installation directory and stop the previous service\n"
      << "  --uninstall  Remove the installed service\n"
      << "  --start      Start the installed service\n"
      << "  --stop       Stop the installed service\n"
      << "  --sas        Ask the service to send Secure Attention Sequence\n"
      << "  --ping       Ping the running service over named pipe IPC\n"
      << "  --status     Query runtime status over named pipe IPC\n";
}

}  // namespace

int main(int argc, char* argv[]) {
  if (argc <= 1) {
    PrintUsage();
    return 0;
  }

  std::string command = argv[1];
  if (command == "--prepare-install") {
    return crossdesk::input_service::AdministratorProcess() &&
           crossdesk::input_service::ProtectedInstallDirectory(true) &&
           crossdesk::StopCrossDeskService() ? 0 : 1;
  }
  if (command == "--migrate-flutter-login" || command == "--enable-flutter-login")
    return crossdesk::platform::ConfigureInstalledFlutterLogin(
        command == "--enable-flutter-login") ? 0 : 1;
  if (command == "--remove-flutter-login")
    return crossdesk::platform::RemoveInstalledFlutterLogin() ? 0 : 1;
  crossdesk::CrossDeskServiceHost host;
  if (command == "--bootstrap-service") {
    const bool unattended = argc == 3 && std::string(argv[2]) == "--unattended";
    const auto executable_path = GetExecutablePath();
    if ((argc != 2 && !unattended) || !crossdesk::input_service::AdministratorProcess() ||
        !crossdesk::RepairCrossDeskService(executable_path) ||
        !crossdesk::SetCrossDeskServiceAutoStart(true)) return 1;
    // Repair itself must preserve a previous machine-level opt-out.
    if (unattended && !crossdesk::SetUnattendedEnabled(true)) return 1;
    return StageBundledMttVdd(executable_path) ? 0 : 2;
  }
  if (command == "--service") {
    return host.RunAsService();
  }
  if (command == "--console") {
    return host.RunInConsole();
  }
  if (command == "--install" || command == "--install-autostart") {
    std::wstring executable_path = GetExecutablePath();
    bool success = !executable_path.empty() &&
                   crossdesk::InstallCrossDeskService(executable_path);
    if (success && command == "--install-autostart") {
      success = crossdesk::SetCrossDeskServiceAutoStart(true);
    }
    std::cout << (success ? "install ok" : "install failed") << std::endl;
    return success ? 0 : 1;
  }
  if (command == "--uninstall") {
    bool success = crossdesk::UninstallCrossDeskService();
    // The stopped service no longer holds the keyboard open.
    if (success) {
      crossdesk::virtual_keyboard::Remove(
          std::filesystem::path(GetExecutablePath()).parent_path() /
          crossdesk::virtual_keyboard::kPackageDirectory);
    }
    std::cout << (success ? "uninstall ok" : "uninstall failed") << std::endl;
    return success ? 0 : 1;
  }
  if (command == "--start") {
    bool success = crossdesk::StartCrossDeskService();
    std::cout << (success ? "start ok" : "start failed") << std::endl;
    return success ? 0 : 1;
  }
  if (command == "--stop") {
    bool success = crossdesk::StopCrossDeskService();
    std::cout << (success ? "stop ok" : "stop failed") << std::endl;
    return success ? 0 : 1;
  }
  if (command == "--sas") {
    std::cout << crossdesk::QueryCrossDeskService("sas") << std::endl;
    return 0;
  }
  if (command == "--ping") {
    std::cout << crossdesk::QueryCrossDeskService("ping") << std::endl;
    return 0;
  }
  if (command == "--status") {
    std::cout << crossdesk::QueryCrossDeskService("status") << std::endl;
    return 0;
  }

  PrintUsage();
  return 1;
}