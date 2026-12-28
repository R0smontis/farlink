#ifndef FARLINK_INCOMING_SESSIONS_H_
#define FARLINK_INCOMING_SESSIONS_H_

#include <array>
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
    bool clipboard_requested = true;
    bool watch_only = false;
    // Transport admission alone is never a request to capture the desktop.
    bool video = false;
    bool audio = false;
    std::array<uint32_t, 4> pad_sequence{};
    unsigned pad_seen = 0;
    bool data_only() const { return !video && !audio; }
  };

  // Zero means the same transport became ready again, not a new admission.
  uint64_t Connected(const std::string& id, uint64_t transport) {
    const auto it = rows_.find(id);
    if (it != rows_.end() && it->second.transport == transport) return 0;
    // One fresh generation for this admission. Repeated Connected notifications
    // must keep both the ticket and any explicit clipboard opt-out intact.
    const auto ticket = ++next_;
    rows_.insert_or_assign(id, Entry{ticket, transport, Clock::now(),
                                    std::chrono::system_clock::now()});
    return ticket;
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
    it->second.clipboard_requested = enabled;
    UpdateClipboardGrant(it->second);
    return true;
  }
  bool SetWatchOnly(const std::string& id, bool watch_only) {
    auto it = rows_.find(id);
    if (it == rows_.end() || it->second.watch_only == watch_only) return false;
    it->second.watch_only = watch_only;
    UpdateClipboardGrant(it->second);
    return true;
  }
  bool SetMedia(const std::string& id, bool video, bool audio) {
    auto it = rows_.find(id);
    if (it == rows_.end()) return false;
    auto& entry = it->second;
    if (entry.video == video && entry.audio == audio) return false;
    entry.video = video;
    entry.audio = audio;
    UpdateClipboardGrant(entry);
    return true;
  }
  bool AcceptGamepad(const std::string& id, uint64_t ticket, unsigned slot, uint32_t sequence) {
    auto it = rows_.find(id);
    if (it == rows_.end() || it->second.ticket != ticket) return false;
    auto& entry = it->second;
    if (!entry.video || entry.watch_only || slot >= entry.pad_sequence.size()) return false;
    const auto delta = sequence - entry.pad_sequence[slot];
    if ((entry.pad_seen & (1u << slot)) && (!delta || delta >= 0x80000000u)) return false;
    entry.pad_seen |= 1u << slot;
    entry.pad_sequence[slot] = sequence;
    return true;
  }
  bool WantsVideo(const std::string& id) const {
    const auto it = rows_.find(id);
    return it != rows_.end() && it->second.video;
  }
  bool WantsAudio(const std::string& id) const {
    const auto it = rows_.find(id);
    return it != rows_.end() && it->second.audio;
  }
  bool WatchOnly(const std::string& id) const {
    const auto it = rows_.find(id);
    return it != rows_.end() && it->second.watch_only;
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
  void UpdateClipboardGrant(Entry& entry) {
    const bool enabled = entry.video && entry.clipboard_requested && !entry.watch_only;
    if (enabled != (entry.clipboard_grant != 0)) entry.clipboard_grant = enabled ? ++next_ : 0;
  }

  uint64_t next_ = 0;
  uint64_t last_file_revocation_ = 0;
  std::map<std::string, Entry> rows_;
};

}  // namespace crossdesk
#endif
