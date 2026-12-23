/*
 * @Author: DI JUNKUN
 * @Date: 2026-04-21
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _SERVICE_HOST_H_
#define _SERVICE_HOST_H_

#include <Windows.h>
#include "../virtual_touchpad/reports.h"

#include <array>
#include <cstdint>
#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_set>

namespace crossdesk {

struct ServiceKeyboard;

inline constexpr wchar_t kCrossDeskServiceName[] = L"FarlinkService";
inline constexpr wchar_t kCrossDeskServiceDisplayName[] = L"Farlink Service";
inline constexpr wchar_t kCrossDeskServicePipeName[] =
    L"\\\\.\\pipe\\FarlinkService";

class CrossDeskServiceHost {
 public:
  CrossDeskServiceHost();
  ~CrossDeskServiceHost();

  int RunAsService();
  int RunInConsole();

 private:
  int RunServiceLoop(bool as_service);
  int InitializeRuntime();
  void ShutdownRuntime();
  void RequestStop();
  void ClientProcessMonitorLoop();
  bool LaunchUnattendedHost(DWORD session_id);
  void StopUnattendedHost();
  void ReportServiceStatus(DWORD current_state, DWORD win32_exit_code,
                           DWORD wait_hint);
  void IpcServerLoop();
  void SessionStateLoop();
  void RefreshInteractiveState();
  void WakeSessionState();
  void RefreshSessionState();
  void EnsureSessionHelper();
  void ReapSessionHelper();
  void StopSessionHelper();
  bool LaunchSessionHelper(DWORD session_id);
  void ReapSecureInputHelper();
  void StopSecureInputHelper();
  bool LaunchSecureInputHelper(DWORD session_id,
                               const std::string& interactive_stage,
                               const std::string& interactive_desktop);
  std::wstring GetSessionHelperPath() const;
  std::wstring GetSessionHelperStopEventName(DWORD session_id) const;
  std::wstring GetSecureInputHelperPath() const;
  std::wstring GetSecureInputHelperStopEventName(DWORD session_id) const;
  void ResetSessionHelperReportedStateLocked(const char* error,
                                             DWORD error_code);
  bool GetEffectiveSessionLockedLocked() const;
  bool IsHelperReportingLockScreenLocked() const;
  bool HasSecureInputUiLocked() const;
  void UpdateSasSecureDesktopGraceLocked(const std::string& observed_stage);
  bool IsSasSecureDesktopGraceActiveLocked() const;
  bool ShouldKeepSecureInputHelperLocked(DWORD target_session_id) const;
  std::string ResolveInteractiveStageLocked() const;
  std::string ResolveInteractiveDesktopLocked(
      const std::string& interactive_stage) const;
  void RefreshSessionHelperReportedState();
  void RecordSessionEvent(DWORD event_type, DWORD session_id);
  std::string HandleIpcCommand(const std::string& command,
                               DWORD client_session_id, HANDLE client_pipe);
  std::string BuildStatusResponse(DWORD client_session_id);
  std::string SendSecureAttentionSequence(DWORD client_session_id);
  struct SecureInputTarget {
    DWORD session_id = 0xFFFFFFFF;
    DWORD helper_pid = 0;
    std::string stage;
    std::string desktop;
  };
  // Returns an error response, or an empty string with a validated snapshot.
  std::string ResolveSecureInputTarget(DWORD client_session_id,
                                        SecureInputTarget& target);
  std::string QuerySecureInputHelper(const SecureInputTarget& target,
                                     const std::string& command);
  std::string SendSecureDesktopKeyboardInput(DWORD client_session_id,
                                             int key_code, bool is_down,
                                             uint32_t scan_code = 0,
                                             bool extended = false);
  std::string SendSecureDesktopMouseInput(DWORD client_session_id,
                                          int x, int y, int wheel, int flag,
                                          int wheel_units,
                                          bool has_wheel_units);
  std::string SendSecureDesktopTextInput(DWORD client_session_id,
                                         const std::string& text);
  std::string WriteVirtualKeyboard(DWORD client_session_id, DWORD client_pid,
                                   const std::string& state);
  // A client that exits or crashes must not leave its keys down.
  void ReleaseAbandonedVirtualKeys();

  static void WINAPI ServiceMain(DWORD argc, LPWSTR* argv);
  static BOOL WINAPI ConsoleControlHandler(DWORD control_type);
  static DWORD WINAPI ServiceControlHandler(DWORD control, DWORD event_type,
                                            LPVOID event_data, LPVOID context);

 private:
  SERVICE_STATUS_HANDLE status_handle_ = nullptr;
  SERVICE_STATUS service_status_{};
  HANDLE stop_event_ = nullptr;
  std::thread ipc_thread_;
  std::thread session_state_thread_;
  HANDLE session_state_event_ = nullptr;
  std::thread client_process_monitor_thread_;
  HANDLE client_process_monitor_event_ = nullptr;
  // The virtual keyboard remote keys are typed on, and its installation.
  std::unique_ptr<ServiceKeyboard> keyboard_;
  std::thread keyboard_install_thread_;
  // Owned exclusively by the monitor, then drained after it joins.
  HANDLE unattended_process_ = nullptr;
  HANDLE unattended_stop_event_ = nullptr;
  DWORD unattended_session_ = 0xFFFFFFFF;
  std::atomic<uint64_t> unattended_logoff_generation_{0};
  std::mutex state_mutex_;
  // Preserve RDP ownership when Windows clears the protocol after disconnect.
  std::unordered_set<DWORD> rdp_sessions_;
  uint64_t session_state_generation_ = 0;
  ULONGLONG last_session_transition_tick_ = 0;
  bool session_lock_state_known_ = false;
  HANDLE lifetime_mutex_ = nullptr;
  std::wstring lifetime_mutex_name_;
  DWORD active_session_id_ = 0xFFFFFFFF;
  DWORD process_session_id_ = 0xFFFFFFFF;
  DWORD input_desktop_error_code_ = 0;
  DWORD session_helper_process_id_ = 0;
  DWORD session_helper_session_id_ = 0xFFFFFFFF;
  DWORD session_helper_exit_code_ = 0;
  DWORD session_helper_last_error_code_ = 0;
  DWORD session_helper_status_error_code_ = 0;
  DWORD session_helper_report_session_id_ = 0xFFFFFFFF;
  DWORD session_helper_report_process_id_ = 0;
  DWORD session_helper_report_input_desktop_error_code_ = 0;
  DWORD secure_input_helper_process_id_ = 0;
  DWORD secure_input_helper_session_id_ = 0xFFFFFFFF;
  DWORD secure_input_helper_exit_code_ = 0;
  DWORD secure_input_helper_last_error_code_ = 0;
  DWORD last_session_event_type_ = 0;
  DWORD last_session_event_session_id_ = 0xFFFFFFFF;
  ULONGLONG started_at_tick_ = 0;
  ULONGLONG last_sas_tick_ = 0;
  ULONGLONG session_helper_started_at_tick_ = 0;
  ULONGLONG session_helper_report_state_age_ms_ = 0;
  ULONGLONG session_helper_report_uptime_ms_ = 0;
  ULONGLONG secure_input_helper_started_at_tick_ = 0;
  // Short idle grace after a validated user-desktop input request. This keeps
  // the SYSTEM helper available for elevated windows such as Task Manager.
  ULONGLONG user_desktop_input_until_tick_ = 0;
  ULONGLONG sas_secure_desktop_until_tick_ = 0;
  bool session_locked_ = false;
  bool logon_ui_visible_ = false;
  bool consent_ui_visible_ = false;
  bool prelogin_ = false;
  bool secure_desktop_active_ = false;
  bool input_desktop_available_ = false;
  bool session_helper_running_ = false;
  bool session_helper_status_ok_ = false;
  bool session_helper_report_session_locked_ = false;
  bool session_helper_report_input_desktop_available_ = false;
  bool session_helper_report_lock_app_visible_ = false;
  bool session_helper_report_logon_ui_visible_ = false;
  bool session_helper_report_consent_ui_visible_ = false;
  bool session_helper_report_secure_desktop_active_ = false;
  bool session_helper_report_credential_ui_visible_ = false;
  bool session_helper_report_unlock_ui_visible_ = false;
  bool secure_input_helper_running_ = false;
  bool console_mode_ = false;
  bool sas_secure_desktop_seen_ = false;
  DWORD last_sas_error_code_ = 0;
  bool last_sas_success_ = false;
  HANDLE session_helper_process_handle_ = nullptr;
  HANDLE session_helper_stop_event_ = nullptr;
  HANDLE secure_input_helper_process_handle_ = nullptr;
  HANDLE secure_input_helper_stop_event_ = nullptr;
  std::string input_desktop_name_;
  std::string session_username_;
  std::string last_sas_error_;
  std::string session_helper_last_error_;
  std::string session_helper_status_error_;
  std::string session_helper_report_input_desktop_;
  std::string session_helper_report_interactive_stage_;
  std::string secure_input_helper_last_error_;
  std::string secure_input_helper_interactive_stage_;
  std::string secure_input_helper_interactive_desktop_;

  static CrossDeskServiceHost* instance_;
};

bool IsCrossDeskServiceInstalled();
bool IsCrossDeskServiceAvailable();
// The settings channel is the GUID of the app's existing device-lifetime
// pipe. The helper generates the XML from the pinned package and requested
// mode. No caller-provided XML or filesystem path is written as SYSTEM.
bool ProvisionMttVddViaService(const std::string& driver_dir,
                               const std::string& settings_xml,
                               int width, int height, int refresh_hz,
                               std::string* error = nullptr);
// Match the connected helper to the last launch on this thread and channel.
DWORD ProvisionedMttVddHelperPid(const std::string& channel);
// A game that saturates the GPU leaves a process of the normal scheduling
// class waiting for GPU time: desktop copies and the encoder queue behind the
// game's frames, and the stream falls well below what the game renders. Only
// a privileged process may leave the normal class, so the desktop application
// asks the service to raise it. NVIDIA's driver stalls its encoder in the
// realtime class once it schedules the GPU itself, which is why the adapter
// that is captured selects the class.
bool RaiseGpuSchedulingClass(const LUID& adapter, unsigned vendor_id);
enum class ServiceRegistrationState {
  not_installed,
  current,
  repair_required,
  query_failed,
};
// start_type receives the registered start type, or SERVICE_DEMAND_START when
// the service is not installed.
ServiceRegistrationState QueryCrossDeskServiceRegistration(
    const std::wstring& binary_path, DWORD* error_code = nullptr,
    DWORD* start_type = nullptr);
bool InstallCrossDeskService(const std::wstring& binary_path);
// Switch between boot and on-demand start; a missing service counts as
// disabled.
bool SetCrossDeskServiceAutoStart(bool enabled);
bool RepairCrossDeskService(const std::wstring& binary_path);
bool UninstallCrossDeskService();
bool StartCrossDeskService();
bool StopCrossDeskService(DWORD timeout_ms = 20000);
std::string QueryCrossDeskService(const std::string& command,
                                  DWORD timeout_ms = 1000);
std::string SendCrossDeskSecureDesktopKeyInput(int key_code, bool is_down,
                                               uint32_t scan_code = 0,
                                               bool extended = false,
                                               DWORD timeout_ms = 1000);
// Available only when the optional precision touchpad is in multi-touch mode.
bool PrecisionTouchpadReady();
bool WritePrecisionTouchpad(const std::array<uint8_t, PAD_BYTES>& report);
// Hands the service the keys that are down on the virtual keyboard: the
// modifier bits, a reserved byte and six key usages. Windows takes them for
// the keys of a real keyboard. False without a service or a keyboard.
bool SendVirtualKeyboardState(const std::array<uint8_t, 8>& state,
                              DWORD timeout_ms = 250);
std::string SendCrossDeskSecureDesktopMouseInput(int x, int y, int wheel,
                                                 int flag,
                                                 DWORD timeout_ms = 1000);
std::string SendCrossDeskSecureDesktopMouseInputWithWheelUnits(
    int x, int y, int wheel, int flag, int wheel_units,
    DWORD timeout_ms = 1000);
std::string SendCrossDeskSecureDesktopTextInput(const std::string& text,
                                                DWORD timeout_ms = 1000);

}  // namespace crossdesk

#endif
