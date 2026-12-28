/*
 * Copyright (c) 2026 Farlink Contributors
 */

#ifndef _ACCOUNT_RUNTIME_H_
#define _ACCOUNT_RUNTIME_H_

#include <cstdint>
#include <string>

#include "runtime/account_sync_types.h"

namespace crossdesk {

class GuiRuntime;
struct AccountApiError;
struct AccountEndpoint;

// A view of the GUI's existing account session. Network operations are
// synchronous and run on account workers, outside the account state lock.
class AccountRuntime {
 public:
  explicit AccountRuntime(GuiRuntime& runtime) : runtime_(runtime) {}

  AccountSnapshot Snapshot() const;
  bool HasOnlineRouter() const;
  bool RenameDevice(const std::string& device_id, const std::string& alias,
                    std::string* error = nullptr);
  bool PostDisplayInvite(const nlohmann::json& invite);
  bool UpdateDeviceQuickLaunch(const std::string& device_id,
                               const std::string& quick_launch_json,
                               std::string* error = nullptr);
  bool WakeDeviceViaRouter(const std::string& mac, const std::string& device_id,
                           std::string* out_router_name = nullptr,
                           std::string* error = nullptr);

 private:
  friend class GuiRuntime;
  AccountApiError RefreshCredentials(const AccountEndpoint& endpoint,
                                     uint64_t generation, AccountSession& session);
  template <class Send, class Apply>
  bool Perform(Send&& send, Apply&& apply, std::string* error);

  GuiRuntime& runtime_;
};

}  // namespace crossdesk

#endif
