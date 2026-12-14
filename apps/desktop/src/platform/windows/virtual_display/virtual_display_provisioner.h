/*
 * @Author: DI JUNKUN
 * @Date: 2026-09-20
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef CROSSDESK_VIRTUAL_DISPLAY_PROVISIONER_H_
#define CROSSDESK_VIRTUAL_DISPLAY_PROVISIONER_H_

#include <Windows.h>

#include <atomic>
#include <functional>
#include <string>

#include "usbmmidd_policy.h"

namespace crossdesk {

// Session-scoped usbmmidd virtual display for a host without any monitor.
// SYSTEM/elevated hosts provision directly with their existing token. Other
// hosts use the session helper, with a local fallback if it is unreachable.
// Release() unplugs only what this object plugged.
bool ReleaseSessionHelperOwnedUsbmmiddDisplays(std::string* error);

class VirtualDisplayProvisioner {
 public:
  VirtualDisplayProvisioner() = default;
  ~VirtualDisplayProvisioner() { Release(); }
  VirtualDisplayProvisioner(const VirtualDisplayProvisioner&) = delete;
  VirtualDisplayProvisioner& operator=(const VirtualDisplayProvisioner&) =
      delete;

  // A topology owner can journal the intended plug before the driver or
  // session helper changes anything, including during an interrupted install.
  using BeforePlug = std::function<bool(bool via_helper, std::string* error)>;
  bool Acquire(VirtualDisplayMode mode, std::string* error,
               const BeforePlug& before_plug = {});
  // Owner calls this before launching an Acquire worker. Clearing cancellation
  // inside the worker would lose a Stop() racing with thread startup.
  void PrepareAcquire() { cancel_.store(false, std::memory_order_relaxed); }
  bool Release(std::string* error = nullptr);
  bool active() const { return active_.load(std::memory_order_relaxed); }
  // True when Release() has something to undo. Read on the owner's thread
  // after the provisioning worker has been joined.
  bool NeedsRelease() const {
    return active() || pending_helper_release_ || plugged_locally_ > 0 ||
           helper_plugged_ > 0;
  }
  bool via_helper() const { return via_helper_ || pending_helper_release_; }
  int owned_count() const {
    return pending_helper_release_ ? 1 : (via_helper_ ? helper_plugged_ : plugged_locally_);
  }
  // After joining the worker, transfer cleanup to a persisted recovery
  // record if the physical screen could not be restored before destruction.
  void DeferReleaseToRecovery();
  // Makes a blocking Acquire() return early with "cancelled" at its next poll
  // (helper install/plug can take up to two minutes).
  void RequestCancel() { cancel_.store(true, std::memory_order_relaxed); }

 private:
  // |helper_reachable| tells the caller whether a local fallback makes sense.
  bool AcquireViaHelper(VirtualDisplayMode mode, std::string* error,
                        bool* helper_reachable, const BeforePlug& before_plug);
  bool AcquireLocally(VirtualDisplayMode mode, std::string* error,
                      const BeforePlug& before_plug);
  bool Cancelled() const { return cancel_.load(std::memory_order_relaxed); }

  // Acquire/Release run on the owner's provisioning worker; active() and
  // RequestCancel() are used from other threads.
  std::atomic<bool> active_{false};
  std::atomic<bool> cancel_{false};
  bool via_helper_ = false;
  // A cancelled helper plug still completes in the helper; Release() undoes it.
  bool pending_helper_release_ = false;
  int helper_plugged_ = 0;
  // Monitors plugged by this process (helper-plugged ones are tracked there).
  int plugged_locally_ = 0;
};

}  // namespace crossdesk

#endif  // CROSSDESK_VIRTUAL_DISPLAY_PROVISIONER_H_
