/*
 * Copyright (c) 2026 Farlink Contributors
 */

#ifndef _ACCOUNT_SESSION_STORE_H_
#define _ACCOUNT_SESSION_STORE_H_

#include <filesystem>
#include <optional>

#include "runtime/account_sync_types.h"

namespace crossdesk {

// Stores the local account session (tokens + cached device/group metadata,
// never plaintext passwords) in a 0600 private_file inside the config dir.
class AccountSessionStore {
 public:
  explicit AccountSessionStore(const std::filesystem::path& directory);

  std::optional<AccountSession> Load(std::string* error_out = nullptr) const;
  bool Save(const AccountSession& session) const;
  bool Clear() const;
  const std::filesystem::path& Path() const { return path_; }

 private:
  std::filesystem::path path_;
};

}  // namespace crossdesk

#endif
