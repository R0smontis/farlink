#ifndef CROSSDESK_GUI_SETTINGS_MANAGER_H_
#define CROSSDESK_GUI_SETTINGS_MANAGER_H_

#include <cstdint>
#include <mutex>
#include <string>
#include <optional>
#include <string_view>

#include "thumbnail.h"
#include "common/credential_cache.h"

namespace crossdesk {

class GuiRuntime;

// Owns the local credential cache used by the GUI runtime.
class SettingsManager {
public:
  explicit SettingsManager(GuiRuntime &owner);

  int Save();
  int Load();
  std::string ActiveIdentity() const;
  std::optional<std::string> ChangedActivePassword(std::string_view displayed) const;
  bool ApplyHostIdentity(const std::string& identity, bool self_hosted);

  std::string RecentConnectionDisplayName(
      const Thumbnail::RecentConnection &connection) const;

  // Loads the cached self-hosted identity into the owner's active connection
  // fields. Returns true only when a non-empty identity was restored.
  bool LoadCachedSelfHostedIdentity();
  bool HasSignalingCredentials() const;
  // Restores the public-server identity kept in the in-memory cache fields.
  // This must run when switching away from a self-hosted server so signal
  // callbacks are matched against the identity used by the replacement peer.
  bool ActivateCachedPublicIdentity();

  // Password rotation is deliberately persisted in two phases. The active
  // credential remains usable while the pending credential records the value
  // that may already have been committed by the server. On the next launch the
  // caller can try the pending credential first and safely fall back to the
  // active credential when the request never reached the server.
  bool StagePendingPasswordChange(const std::string &identity,
                                  bool self_hosted,
                                  const std::string &server_host,
                                  int server_port,
                                  const std::string &request_id);
  std::string PendingPasswordChangeIdentity(
      bool self_hosted, const std::string &server_host,
      int server_port, std::string* request_id = nullptr) const;
  bool PromotePendingPasswordChange();
  bool ClearPendingPasswordChange();

private:
  using CacheV1 = credential_cache::CacheV1;
  using CacheV2 = credential_cache::CacheV2;
  using CacheV3 = credential_cache::CacheV3;
  using CacheV4 = credential_cache::CacheV4;

  int SaveLocked();
  bool ReadV4Locked();
  bool ReadV3Locked();
  bool ReadV2Locked();
  void ActivateIdentity(const char *identity, bool self_hosted);

  GuiRuntime &owner_;
  CacheV4 cache_{};
  mutable std::mutex cache_mutex_;
};

} // namespace crossdesk

#endif // CROSSDESK_GUI_SETTINGS_MANAGER_H_
