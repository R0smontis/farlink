#ifndef CROSSDESK_GUI_FEATURES_FILE_TRANSFER_SHELL_DRAG_NOTICE_H_
#define CROSSDESK_GUI_FEATURES_FILE_TRANSFER_SHELL_DRAG_NOTICE_H_

#include <string>

namespace crossdesk::shell_drag {

// Typed user-facing transfer status. The UI drains notices per tick and maps
// codes to localized text; file_name may be empty for gesture-level failures.
enum class NoticeCode {
  kNoHostTarget,
  kHostSourceRetained,
  kLocalSourceRetained,
  kTransferFailed,
  kBusy,
  kTimeout,
  kStatusUnknown,
  kTransferStarted,
  kTransferCompleted,
  kTransferDenied,
};

struct Notice {
  NoticeCode code = NoticeCode::kTransferFailed;
  std::string remote;
  std::string file_name;
  std::string message;
  bool source_retained = false;
};

}  // namespace crossdesk::shell_drag

#endif  // CROSSDESK_GUI_FEATURES_FILE_TRANSFER_SHELL_DRAG_NOTICE_H_
