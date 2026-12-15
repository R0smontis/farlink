#ifndef CROSSDESK_GUI_FEATURES_FILE_TRANSFER_SHELL_DRAG_PROTOCOL_H_
#define CROSSDESK_GUI_FEATURES_FILE_TRANSFER_SHELL_DRAG_PROTOCOL_H_

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace crossdesk::shell_drag {

// Control-plane messages for gesture-scoped shell drag. These messages never
// carry source or destination paths: both endpoints resolve local paths from
// their own shell and screen state. File contents travel on the existing
// reliable file stream, and ACKs on the existing feedback stream.
inline constexpr std::size_t kMaxControlBytes = 32768;
inline constexpr std::size_t kMaxFiles = 64;
inline constexpr std::size_t kMaxNameBytes = 255;
inline constexpr std::size_t kMaxErrorBytes = 160;
inline constexpr int kMaxDisplay = 63;
// Wire coordinates are normalized to the selected display: [0, 1] in both
// axes. Only the host converts them to capture/desktop coordinates.
inline constexpr double kMaxNormalizedCoordinate = 1.0;

enum class MessageKind {
  kInvalid,
  kBegin,
  kBeginReply,
  kReady,
  kFinish,
  kCommit,
  kCommitReply,
  kCancel,
  kDropBegin,
  kDropReply,
  kDropResult,
  kDropCancel,
};

struct FileEntry {
  uint32_t id = 0;
  std::string name;
  uint64_t size = 0;
};

// One flexible struct for every op. Fields not relevant to a kind are ignored
// by EncodeMessage and left at their defaults by ParseMessage.
struct Message {
  MessageKind kind = MessageKind::kInvalid;
  // Gesture id for the begin/ready/finish/commit family, drop id for the drop
  // family. Always non-zero.
  uint32_t id = 0;
  bool ok = true;
  bool move = false;
  bool secondary = false;
  bool retained = false;
  int display = 0;
  double x = 0.0;
  double y = 0.0;
  std::vector<FileEntry> files;
  std::string error;
  // Optional display label on a successful drop_result. Never used for IO.
  std::string destination_name;
};

// Cheap pre-filter for the shared control stream. It only reports whether the
// payload mentions the protocol; ParseMessage still validates the JSON.
bool LooksLikeShellDrag(const char* data, std::size_t size);

bool ParseMessage(const char* data, std::size_t size, Message* output,
                  std::string* error = nullptr);

// Returns an empty string when the message is invalid or would exceed the
// control-stream bound.
std::string EncodeMessage(const Message& message);

// A wire name is a base name only. It must be valid UTF-8, contain no
// separators or NUL, and must not be "." or "..".
bool ValidFileName(const std::string& name);
bool ValidDestinationName(const std::string& name);

}  // namespace crossdesk::shell_drag

#endif  // CROSSDESK_GUI_FEATURES_FILE_TRANSFER_SHELL_DRAG_PROTOCOL_H_
