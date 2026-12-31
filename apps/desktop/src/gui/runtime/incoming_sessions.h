#ifndef FARLINK_INCOMING_SESSIONS_H_
#define FARLINK_INCOMING_SESSIONS_H_

#include <array>
#include <chrono>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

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
    bool watch_only = false; // effective, including a pending takeover
    bool pending_control = false;
    Clock::time_point control_deadline{};
    bool RequestsWatchOnly() const { return watch_only && !pending_control; }
    // Transport admission alone is never a request to capture the desktop.
    bool video = false;
    bool audio = false;
    // Capture slots belong to one admission, not a global desktop or device ID.
    int display = 0;
    void* display_handle = nullptr;
    uint64_t display_binding = 0;
    int ActiveDisplay() const {
      return display_binding && !display_handle ? -1 : display;
    }
    bool display_keyframe_pending = true;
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
  // Disabling concurrent control affects new requests. Existing authorized
  // sessions keep their grants. Only interactive video occupies a slot.
  void SetAllowMultiControl(bool allow) { allow_multi_ = allow; }
  bool SetWatchOnly(const std::string& id, bool watch_only) {
    auto it = rows_.find(id);
    if (it == rows_.end() || it->second.RequestsWatchOnly() == watch_only) return false;
    auto& entry = it->second;
    entry.pending_control = false;
    entry.watch_only = watch_only;
    if (!watch_only && entry.video) ReserveInput(entry);
    UpdateClipboardGrant(entry);
    return true;
  }
  // The ordinary disconnect path retires old tickets asynchronously. Until
  // the slot is actually free a waiting viewer has no input/clipboard grant.
  std::vector<std::pair<std::string, uint64_t>> ReconcileControl(Clock::time_point now) {
    std::vector<std::pair<std::string, uint64_t>> expired;
    Entry* first = nullptr;
    bool occupied = false;
    for (auto& [id, entry] : rows_) {
      if (!entry.video) continue;
      if (!entry.pending_control) {
        occupied |= !entry.watch_only;
      } else if (entry.control_deadline <= now) {
        if (entry.control_deadline != Clock::time_point::min())
          expired.emplace_back(id, entry.ticket);
        entry.control_deadline = Clock::time_point::min();
      } else if (allow_multi_) {
        AdmitInput(entry);
      } else if (!first || entry.ticket < first->ticket) {
        first = &entry;
      }
    }
    if (!occupied && first) AdmitInput(*first);
    return expired;
  }
  bool SetMedia(const std::string& id, bool video, bool audio) {
    auto it = rows_.find(id);
    if (it == rows_.end()) return false;
    auto& entry = it->second;
    if (entry.video == video && entry.audio == audio) return false;
    if (entry.video != video) {
      if (!video && entry.pending_control) {
        entry.pending_control = false;
        entry.watch_only = false;
      }
      if (video) entry.display_keyframe_pending = true;
      if (video && !entry.watch_only) ReserveInput(entry);
    }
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
  int Display(const std::string& id) const {
    const auto it = rows_.find(id);
    return it == rows_.end() ? -1 : it->second.ActiveDisplay();
  }
  bool SelectDisplay(const std::string& id, uint64_t ticket, int slot, void* handle,
                     uint64_t binding = 0) {
    const auto it = rows_.find(id);
    if (it == rows_.end() || it->second.ticket != ticket || slot < 0) return false;
    if (it->second.display != slot || it->second.display_handle != handle ||
        it->second.display_binding != binding)
      it->second.display_keyframe_pending = true;
    it->second.display = slot;
    it->second.display_handle = handle;
    it->second.display_binding = binding;
    return true;
  }
  // A topology transaction can briefly remove all extended displays and
  // regenerate their handles. Suspend a virtual subscription until the same
  // binding is present. Never send primary frames or input during the gap.
  template <class Displays>
  std::vector<std::string> ReconcileDisplays(const Displays& displays,
                                              const Displays* previous = nullptr) {
    std::vector<std::string> suspended;
    for (auto& [id, entry] : rows_) {
      if (!entry.display && !entry.display_binding) continue;
      const auto slot = static_cast<size_t>(entry.display);
      const bool valid = slot < displays.size() && displays[slot].handle &&
                         displays[slot].width > 0 && displays[slot].height > 0;
      if (entry.display_binding) {
        void* handle = valid && displays[slot].session_binding == entry.display_binding
                           ? displays[slot].handle : nullptr;
        const bool resized = handle && previous && slot < previous->size() &&
            ((*previous)[slot].width != displays[slot].width ||
             (*previous)[slot].height != displays[slot].height);
        if (handle == entry.display_handle && !resized) continue;
        if (entry.display_handle && handle != entry.display_handle) suspended.push_back(id);
        entry.display_handle = handle;
        entry.display_keyframe_pending = true;
      } else if (!valid || displays[slot].handle != entry.display_handle ||
                 displays[slot].session_binding) {
        entry.display = 0;
        entry.display_handle = nullptr;
        entry.display_keyframe_pending = true;
      }
    }
    return suspended;
  }

  // Take a single snapshot for the capture worker. A disconnect or a
  // replacement ticket may invalidate a previously enumerated controller.
  std::map<int, std::vector<std::string>> VideoRoutes(
      const std::vector<std::string>& controllers) const {
    std::map<int, std::vector<std::string>> routes;
    for (const auto& id : controllers) {
      const auto it = rows_.find(id);
      if (it != rows_.end() && it->second.video && it->second.ActiveDisplay() >= 0)
        routes[it->second.display].push_back(id);
    }
    return routes;
  }
  bool AcceptsDisplay(const std::string& id, int slot) const {
    const auto it = rows_.find(id);
    return it != rows_.end() && it->second.video &&
           it->second.ActiveDisplay() >= 0 && (slot < 0 || it->second.display == slot);
  }
  // Consume the first-frame request only after the viewer's own pacing
  // gate opens. A late callback from the previous output cannot take it.
  enum class VideoDelivery { skip, normal, keyframe };
  VideoDelivery PrepareVideoFrame(const std::string& id, int slot) {
    auto it = rows_.find(id);
    if (it == rows_.end() || !it->second.video || it->second.ActiveDisplay() < 0 ||
        (slot >= 0 && it->second.display != slot)) return VideoDelivery::skip;
    if (!it->second.display_keyframe_pending) return VideoDelivery::normal;
    it->second.display_keyframe_pending = false;
    return VideoDelivery::keyframe;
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
  void ReserveInput(Entry& candidate) {
    if (allow_multi_) return;
    for (const auto& [id, row] : rows_) {
      if (&row == &candidate || !row.video || row.watch_only) continue;
      candidate.pending_control = candidate.watch_only = true;
      candidate.control_deadline = Clock::now() + std::chrono::seconds(15);
      return;
    }
  }
  void AdmitInput(Entry& entry) {
    entry.pending_control = entry.watch_only = false;
    UpdateClipboardGrant(entry);
  }
  bool allow_multi_ = true;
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
