#ifndef FARLINK_INCOMING_CONFIRMATION_H_
#define FARLINK_INCOMING_CONFIRMATION_H_

#include <algorithm>
#include <chrono>
#include <cstdint>

namespace crossdesk {

// One object per authenticated transport. Only the host admission tick opens
// a request, after the existing assistance and device-trust checks pass.
class IncomingConfirmation {
 public:
  using Clock = std::chrono::steady_clock;
  static constexpr auto kTimeout = std::chrono::seconds(30);
  enum class Status { not_required, waiting, allowed, denied, expired, unavailable, policy_changed };

  void Require() { required_ = true; }
  bool IsRequired() const { return required_; }
  bool IsAdmitted() const { return !required_ || decision_ == Status::allowed; }
  uint64_t ticket() const { return ticket_; }

  Status Advance(bool configured, bool has_ui, Clock::time_point now, uint64_t& next) {
    if (!required_) return Status::not_required;
    if (decision_ != Status::waiting) return decision_;
    if (!configured) return Status::policy_changed;
    if (!has_ui) return Status::unavailable;
    if (!ticket_) {
      ticket_ = ++next;
      deadline_ = now + kTimeout;
    }
    if (now >= deadline_) return Status::expired;
    return Status::waiting;
  }

  bool Awaiting(Clock::time_point now) const {
    return ticket_ && decision_ == Status::waiting && now < deadline_;
  }

  int RemainingSeconds(Clock::time_point now) const {
    if (!Awaiting(now)) return 0;
    const auto secs = std::chrono::duration_cast<std::chrono::seconds>(
        deadline_ - now + std::chrono::milliseconds(999)).count();
    return static_cast<int>(std::clamp<int64_t>(secs, 0, kTimeout.count()));
  }

  bool Decide(uint64_t ticket, bool allow, Clock::time_point now) {
    if (ticket != ticket_ || !Awaiting(now)) return false;
    decision_ = allow ? Status::allowed : Status::denied;
    return true;
  }

  static bool Admitted(Status status) {
    return status == Status::not_required || status == Status::allowed;
  }

  static const char* Rejection(Status status) {
    switch (status) {
      case Status::denied: return "local_confirmation_denied";
      case Status::expired: return "local_confirmation_timeout";
      case Status::unavailable: return "local_confirmation_unavailable";
      case Status::policy_changed: return "local_confirmation_policy_changed";
      default: return nullptr;
    }
  }

 private:
  bool required_ = false;
  uint64_t ticket_ = 0;
  Clock::time_point deadline_{};
  Status decision_ = Status::waiting;
};

}  // namespace crossdesk

#endif
