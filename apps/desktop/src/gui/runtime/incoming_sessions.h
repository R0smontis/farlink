#ifndef FARLINK_INCOMING_SESSIONS_H_
#define FARLINK_INCOMING_SESSIONS_H_

#include <chrono>
#include <cstdint>
#include <map>
#include <string>

namespace crossdesk {

// Held under connection_status_mutex_. A row exists only after host admission.
class IncomingSessions {
 public:
  using Clock = std::chrono::steady_clock;
  struct Entry {
    uint64_t ticket;
    uint64_t transport;
    Clock::time_point connected;
    std::chrono::system_clock::time_point started;
    uint64_t clipboard_grant = 0;
  };

  void Connected(const std::string& id, uint64_t transport) {
    const auto it = rows_.find(id);
    if (it != rows_.end() && it->second.transport == transport) return;
    rows_.insert_or_assign(id, Entry{++next_, transport, Clock::now(), std::chrono::system_clock::now()});
  }
  // Leave no admission available while the runtime drains the old file work.
  bool RetireReplaced(const std::string& id, uint64_t transport) {
    const auto it = rows_.find(id);
    if (it == rows_.end() || it->second.transport == transport) return false;
    rows_.erase(it);
    return true;
  }
  void Remove(const std::string& id) { rows_.erase(id); }
  const Entry* Find(const std::string& id, uint64_t ticket) const {
    const auto it = rows_.find(id);
    return it != rows_.end() && it->second.ticket == ticket ? &it->second : nullptr;
  }
  bool SetClipboard(const std::string& id, uint64_t ticket, bool enabled) {
    auto it = rows_.find(id);
    if (it == rows_.end() || it->second.ticket != ticket) return false;
    auto& grant = it->second.clipboard_grant;
    if (enabled != (grant != 0)) grant = enabled ? ++next_ : 0;
    return true;
  }
  uint64_t ClipboardGrant(const std::string& id) const {
    const auto it = rows_.find(id);
    return it == rows_.end() ? 0 : it->second.clipboard_grant;
  }
  uint64_t FileTransferTicket(const std::string& id) const {
    const auto it = rows_.find(id);
    return it != rows_.end() && it->second.ticket > last_file_revocation_
        ? it->second.ticket : 0;
  }
  void RevokeFileTransfers() { last_file_revocation_ = next_; }
  uint64_t LastIssuedTicket() const { return next_; }

  const auto& rows() const { return rows_; }

 private:
  uint64_t next_ = 0;
  uint64_t last_file_revocation_ = 0;
  std::map<std::string, Entry> rows_;
};

}  // namespace crossdesk
#endif
