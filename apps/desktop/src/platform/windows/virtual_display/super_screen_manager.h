#ifndef FARLINK_SUPER_SCREEN_MANAGER_H_
#define FARLINK_SUPER_SCREEN_MANAGER_H_

#include <Windows.h>

#include <chrono>
#include <deque>
#include <filesystem>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include <remote_action.h>

#include "display_topology_win.h"
#include "mttvdd_display.h"
#include "virtual_display_provisioner.h"

namespace crossdesk {

class SuperScreenManager {
 public:
  struct Completion {
    std::string remote_id;
    SuperScreenCommand command;
  };
  struct CaptureHooks {
    std::function<bool(const std::wstring&, super_screen_policy::Mode)>
        capture_virtual;
    std::function<bool()> capture_physical;
    std::function<bool()> captured_current_output;
  };
  struct Status {
    bool supported = false;
    bool enabled = false;
    bool pending = false;
    bool recovery_pending = false;
    std::string driver;
    int width = 0;
    int height = 0;
    int fps = 0;
    std::string error;
  };

  SuperScreenManager() = default;
  ~SuperScreenManager();
  SuperScreenManager(const SuperScreenManager&) = delete;
  SuperScreenManager& operator=(const SuperScreenManager&) = delete;

  void SetRecoveryPath(std::filesystem::path path);
  bool Recover(std::string* error = nullptr);
  bool Supported() const;
  void Request(std::string remote_id, const SuperScreenCommand& command);
  bool SetKeepOnDisconnect(const std::string& remote_id, bool keep);
  void OnOwnerDisconnected(const std::string& remote_id);
  bool NeedsOwner() const;
  bool Adopt(const std::string& remote_id);
  void Update(const std::function<bool(const std::string&)>& owner_active,
              const CaptureHooks& capture);
  void Shutdown(const CaptureHooks& capture);
  std::vector<Completion> TakeCompletions();
  Status GetStatus() const;

 private:
  enum class Phase {
    idle,
    provisioning,
    capture_virtual_pending,
    verify_virtual_capture,
    switching_virtual_only,
    verify_virtual_only,
    active,
    restoring_topology,
    capture_physical_pending,
    verify_physical_capture,
    releasing_virtual,
    rolling_back,
    rollback_capture_pending,
    rollback_release,
    failed,
  };
  struct PendingRequest {
    std::string remote_id;
    SuperScreenCommand command;
  };

  bool LaunchWorker(std::function<void()> work);
  void JoinFinishedWorker();
  void StartEnable(const PendingRequest& request);
  void StartDisable(const PendingRequest& request);
  void StartRollback(std::string error, bool restore_capture);
  void FinishEnable();
  void FinishDisable();
  void FinishRollback();
  void Complete(const PendingRequest& request, bool accepted,
                std::string error = {});
  bool RestoreAndRelease(bool restoring_capture, std::string* error);
  bool ReleaseOwnedVirtualDisplay(const super_screen_policy::RecoveryRecord& record,
                                  std::string* error);
  bool AddSudoVdaDisplay(const super_screen_policy::Mode& requested,
                         std::wstring* device, std::string* guid,
                         std::string* error);
  bool RemoveSudoVdaDisplay(const std::string& guid, std::string* error);
  bool ApplyDisplayMode(const std::wstring& device,
                        super_screen_policy::Mode requested,
                        super_screen_policy::Mode* applied,
                        std::string* error);
  std::optional<std::wstring> FindExistingVirtualDisplay(
      std::string* driver) const;
  void SetWorkerResult(std::string error);

  mutable std::mutex mutex_;
  std::filesystem::path recovery_path_;
  Phase phase_ = Phase::idle;
  super_screen_policy::Owner owner_;
  std::deque<PendingRequest> requests_;
  std::deque<Completion> completions_;
  std::thread worker_;
  bool worker_running_ = false;
  bool worker_done_ = false;
  std::string worker_error_;
  bool virtual_capture_selected_ = false;
  bool physical_capture_selected_ = false;
  bool cancel_requested_ = false;
  bool supported_ = false;
  bool virtual_device_owned_ = false;
  bool fallback_needs_elevation_ = false;
  std::string driver_;
  std::string driver_id_;
  std::wstring display_device_;
  std::string driver_settings_backup_;
  super_screen_policy::Mode requested_mode_;
  super_screen_policy::Mode applied_mode_;
  DisplayTopologySnapshot original_topology_;
  SuperScreenTopology virtual_topology_;
  super_screen_policy::RecoveryRecord recovery_record_;
  PendingRequest in_flight_;
  PendingRequest disable_request_;
  std::string rollback_error_;
  uint64_t phase_started_tick_ = 0;
  HANDLE sudo_vda_handle_ = INVALID_HANDLE_VALUE;
  uint64_t sudo_vda_next_ping_ = 0;
  uint64_t sudo_vda_ping_interval_ms_ = 0;
  int active_health_failures_ = 0;
  MttVddDisplay mttvdd_;
  VirtualDisplayProvisioner usbmmidd_;
};

}  // namespace crossdesk

#endif
