#include "gui/features/file_transfer/shell_drag_protocol.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <memory>
#include <set>
#include <string_view>

namespace crossdesk::shell_drag {
namespace {

using Json = nlohmann::json;

constexpr const char* kType = "shell_drag";
constexpr int kVersion = 1;

bool Fail(std::string* error, const char* message) {
  if (error) *error = message;
  return false;
}

bool ValidUtf8(std::string_view text) {
  std::size_t index = 0;
  while (index < text.size()) {
    const auto lead = static_cast<unsigned char>(text[index]);
    if (lead < 0x80) {
      ++index;
      continue;
    }
    std::size_t extra = 0;
    uint32_t codepoint = 0;
    if ((lead & 0xE0) == 0xC0) {
      extra = 1;
      codepoint = lead & 0x1F;
    } else if ((lead & 0xF0) == 0xE0) {
      extra = 2;
      codepoint = lead & 0x0F;
    } else if ((lead & 0xF8) == 0xF0) {
      extra = 3;
      codepoint = lead & 0x07;
    } else {
      return false;
    }
    if (index + extra >= text.size()) return false;
    for (std::size_t part = 1; part <= extra; ++part) {
      const auto next = static_cast<unsigned char>(text[index + part]);
      if ((next & 0xC0) != 0x80) return false;
      codepoint = (codepoint << 6) | (next & 0x3F);
    }
    static constexpr uint32_t kMinimal[] = {0, 0x80, 0x800, 0x10000};
    if (codepoint < kMinimal[extra] || codepoint > 0x10FFFF ||
        (codepoint >= 0xD800 && codepoint <= 0xDFFF)) {
      return false;
    }
    index += extra + 1;
  }
  return true;
}

bool ValidError(const std::string& error) {
  return error.size() <= kMaxErrorBytes && error.find('\0') == std::string::npos &&
         ValidUtf8(error);
}

bool ReadId(const Json& value, uint32_t* output) {
  if (!value.is_object() || !value.contains("id") ||
      !value["id"].is_number_unsigned()) {
    return false;
  }
  const auto id = value["id"].get<uint64_t>();
  if (!id || id > std::numeric_limits<uint32_t>::max()) return false;
  *output = static_cast<uint32_t>(id);
  return true;
}

bool ReadBool(const Json& value, const char* key, bool* output) {
  if (!value.contains(key) || !value[key].is_boolean()) return false;
  *output = value[key].get<bool>();
  return true;
}

bool ReadError(const Json& value, std::string* output) {
  if (!value.contains("error")) {
    output->clear();
    return true;
  }
  if (!value["error"].is_string()) return false;
  *output = value["error"].get<std::string>();
  return ValidError(*output);
}

bool ReadFiles(const Json& value, std::vector<FileEntry>* output,
               std::string* error, bool require_files) {
  if (!value.contains("files")) return !require_files;
  const auto& files = value["files"];
  if (!files.is_array() || files.empty() || files.size() > kMaxFiles)
    return Fail(error, "invalid_files");
  std::set<uint32_t> ids;
  output->clear();
  output->reserve(files.size());
  for (const auto& item : files) {
    if (!item.is_object() || !item.contains("name") ||
        !item.contains("size")) {
      return Fail(error, "invalid_files");
    }
    FileEntry entry;
    if (!ReadId(item, &entry.id) || !ids.insert(entry.id).second ||
        !item["name"].is_string()) {
      return Fail(error, "invalid_files");
    }
    entry.name = item["name"].get<std::string>();
    if (!ValidFileName(entry.name) || !item["size"].is_number_unsigned())
      return Fail(error, "invalid_files");
    const auto size = item["size"].get<uint64_t>();
    if (size > static_cast<uint64_t>(std::numeric_limits<int64_t>::max()))
      return Fail(error, "invalid_files");
    entry.size = size;
    output->push_back(std::move(entry));
  }
  return true;
}

bool ReadPoint(const Json& value, int* display, double* x, double* y) {
  if (!value.contains("display") || !value.contains("x") ||
      !value.contains("y")) {
    return false;
  }
  int raw_display = 0;
  if (value["display"].is_number_unsigned()) {
    const auto raw = value["display"].get<uint64_t>();
    if (raw > static_cast<uint64_t>(kMaxDisplay)) return false;
    raw_display = static_cast<int>(raw);
  } else if (value["display"].is_number_integer()) {
    const auto raw = value["display"].get<int64_t>();
    if (raw < 0 || raw > kMaxDisplay) return false;
    raw_display = static_cast<int>(raw);
  } else {
    return false;
  }
  if (!value["x"].is_number() || !value["y"].is_number()) return false;
  const double px = value["x"].get<double>();
  const double py = value["y"].get<double>();
  if (!std::isfinite(px) || !std::isfinite(py) || px < 0.0 ||
      py < 0.0 || px > kMaxNormalizedCoordinate ||
      py > kMaxNormalizedCoordinate) {
    return false;
  }
  *display = static_cast<int>(raw_display);
  *x = px;
  *y = py;
  return true;
}

bool ParseKind(const std::string& op, MessageKind* kind) {
  if (op == "begin") *kind = MessageKind::kBegin;
  else if (op == "begin_reply") *kind = MessageKind::kBeginReply;
  else if (op == "ready") *kind = MessageKind::kReady;
  else if (op == "finish") *kind = MessageKind::kFinish;
  else if (op == "commit") *kind = MessageKind::kCommit;
  else if (op == "commit_reply") *kind = MessageKind::kCommitReply;
  else if (op == "cancel") *kind = MessageKind::kCancel;
  else if (op == "drop_begin") *kind = MessageKind::kDropBegin;
  else if (op == "drop_reply") *kind = MessageKind::kDropReply;
  else if (op == "drop_result") *kind = MessageKind::kDropResult;
  else if (op == "drop_cancel") *kind = MessageKind::kDropCancel;
  else return false;
  return true;
}

const char* KindName(MessageKind kind) {
  switch (kind) {
    case MessageKind::kBegin: return "begin";
    case MessageKind::kBeginReply: return "begin_reply";
    case MessageKind::kReady: return "ready";
    case MessageKind::kFinish: return "finish";
    case MessageKind::kCommit: return "commit";
    case MessageKind::kCommitReply: return "commit_reply";
    case MessageKind::kCancel: return "cancel";
    case MessageKind::kDropBegin: return "drop_begin";
    case MessageKind::kDropReply: return "drop_reply";
    case MessageKind::kDropResult: return "drop_result";
    case MessageKind::kDropCancel: return "drop_cancel";
    case MessageKind::kInvalid: break;
  }
  return "";
}

}  // namespace

bool ValidFileName(const std::string& name) {
  if (name.empty() || name.size() > kMaxNameBytes || name == "." ||
      name == ".." || name.find('\0') != std::string::npos ||
      name.find('/') != std::string::npos ||
      name.find('\\') != std::string::npos) {
    return false;
  }
  return ValidUtf8(name);
}

bool ValidDestinationName(const std::string& name) {
  return ValidFileName(name) && name.find(':') == std::string::npos &&
         std::none_of(name.begin(), name.end(), [](unsigned char c) {
           return c < 0x20 || c == 0x7f;
         });
}

bool LooksLikeShellDrag(const char* data, std::size_t size) {
  if (!data || size == 0) return false;
  return std::string_view(data, size).find("\"shell_drag\"") !=
         std::string_view::npos;
}

bool ParseMessage(const char* data, std::size_t size, Message* output,
                  std::string* error) {
  if (error) error->clear();
  if (!output) return false;
  *output = Message{};
  if (!data || size == 0 || size > kMaxControlBytes)
    return Fail(error, "message_too_large");
  const auto json = Json::parse(data, data + size, nullptr, false);
  if (json.is_discarded() || !json.is_object())
    return Fail(error, "invalid_json");
  if (!json.contains("type") || !json["type"].is_string() ||
      json["type"].get<std::string>() != kType) {
    return Fail(error, "not_shell_drag");
  }
  if (!json.contains("version") || !json["version"].is_number_integer())
    return Fail(error, "invalid_version");
  if (json["version"].is_number_unsigned()) {
    if (json["version"].get<uint64_t>() != kVersion)
      return Fail(error, "invalid_version");
  } else if (json["version"].get<int64_t>() != kVersion) {
    return Fail(error, "invalid_version");
  }
  if (!json.contains("op") || !json["op"].is_string())
    return Fail(error, "invalid_op");
  Message message;
  if (!ParseKind(json["op"].get<std::string>(), &message.kind))
    return Fail(error, "invalid_op");
  if (!ReadId(json, &message.id)) return Fail(error, "invalid_id");

  switch (message.kind) {
    case MessageKind::kBegin:
      if (!ReadPoint(json, &message.display, &message.x, &message.y) ||
          !ReadBool(json, "secondary", &message.secondary)) {
        return Fail(error, "invalid_begin");
      }
      break;
    case MessageKind::kBeginReply:
      if (!ReadBool(json, "ok", &message.ok) ||
          !ReadFiles(json, &message.files, error, message.ok) ||
          !ReadError(json, &message.error)) {
        return Fail(error, "invalid_reply");
      }
      break;
    case MessageKind::kReady:
      break;
    case MessageKind::kFinish:
      if (!ReadBool(json, "ok", &message.ok) ||
          !ReadBool(json, "move", &message.move)) {
        return Fail(error, "invalid_finish");
      }
      break;
    case MessageKind::kCommit:
      if (!ReadBool(json, "ok", &message.ok) ||
          !ReadBool(json, "move", &message.move) ||
          !ReadError(json, &message.error)) {
        return Fail(error, "invalid_commit");
      }
      break;
    case MessageKind::kCommitReply:
      if (!ReadBool(json, "ok", &message.ok) ||
          !ReadBool(json, "retained", &message.retained) ||
          !ReadError(json, &message.error)) {
        return Fail(error, "invalid_reply");
      }
      break;
    case MessageKind::kCancel:
    case MessageKind::kDropCancel:
      break;
    case MessageKind::kDropBegin:
      if (!ReadPoint(json, &message.display, &message.x, &message.y) ||
          !ReadBool(json, "move", &message.move) ||
          !ReadFiles(json, &message.files, error, true)) {
        return Fail(error, "invalid_drop");
      }
      break;
    case MessageKind::kDropReply:
      if (!ReadBool(json, "ok", &message.ok) ||
          !ReadError(json, &message.error)) {
        return Fail(error, "invalid_reply");
      }
      break;
    case MessageKind::kDropResult:
      if (!ReadBool(json, "ok", &message.ok) ||
          !ReadError(json, &message.error)) {
        return Fail(error, "invalid_result");
      }
      if (const auto name = json.find("destination_name"); name != json.end()) {
        if (!message.ok || !name->is_string() ||
            !ValidDestinationName(name->get_ref<const std::string&>()))
          return Fail(error, "invalid_destination_name");
        message.destination_name = name->get<std::string>();
      }
      break;
    case MessageKind::kInvalid:
      return Fail(error, "invalid_op");
  }
  *output = std::move(message);
  return true;
}

std::string EncodeMessage(const Message& message) {
  if (message.kind == MessageKind::kInvalid || message.id == 0 ||
      std::string_view(KindName(message.kind)).empty()) {
    return {};
  }
  Json json{{"type", kType}, {"version", kVersion},
            {"op", KindName(message.kind)}, {"id", message.id}};
  switch (message.kind) {
    case MessageKind::kBegin:
      if (message.display < 0 || message.display > kMaxDisplay ||
          !std::isfinite(message.x) || !std::isfinite(message.y) ||
          message.x < 0.0 || message.y < 0.0 ||
          message.x > kMaxNormalizedCoordinate ||
          message.y > kMaxNormalizedCoordinate) {
        return {};
      }
      json["display"] = message.display;
      json["x"] = message.x;
      json["y"] = message.y;
      json["secondary"] = message.secondary;
      break;
    case MessageKind::kBeginReply:
      json["ok"] = message.ok;
      if (message.ok) {
        if (message.files.empty() || message.files.size() > kMaxFiles)
          return {};
      }
      if (!message.files.empty()) {
        std::set<uint32_t> ids;
        Json files = Json::array();
        for (const auto& entry : message.files) {
          if (!entry.id || !ids.insert(entry.id).second ||
              !ValidFileName(entry.name) ||
              entry.size > static_cast<uint64_t>(
                  std::numeric_limits<int64_t>::max())) {
            return {};
          }
          files.push_back({{"id", entry.id}, {"name", entry.name},
                           {"size", entry.size}});
        }
        json["files"] = std::move(files);
      }
      if (!ValidError(message.error)) return {};
      if (!message.error.empty()) json["error"] = message.error;
      break;
    case MessageKind::kReady:
      break;
    case MessageKind::kFinish:
      json["ok"] = message.ok;
      json["move"] = message.move;
      break;
    case MessageKind::kCommit:
      if (!ValidError(message.error)) return {};
      json["ok"] = message.ok;
      json["move"] = message.move;
      if (!message.error.empty()) json["error"] = message.error;
      break;
    case MessageKind::kCommitReply:
      if (!ValidError(message.error)) return {};
      json["ok"] = message.ok;
      json["retained"] = message.retained;
      if (!message.error.empty()) json["error"] = message.error;
      break;
    case MessageKind::kCancel:
    case MessageKind::kDropCancel:
      break;
    case MessageKind::kDropBegin:
      if (message.display < 0 || message.display > kMaxDisplay ||
          !std::isfinite(message.x) || !std::isfinite(message.y) ||
          message.x < 0.0 || message.y < 0.0 ||
          message.x > kMaxNormalizedCoordinate ||
          message.y > kMaxNormalizedCoordinate ||
          message.files.empty() || message.files.size() > kMaxFiles) {
        return {};
      }
      {
        std::set<uint32_t> ids;
        Json files = Json::array();
        for (const auto& entry : message.files) {
          if (!entry.id || !ids.insert(entry.id).second ||
              !ValidFileName(entry.name) ||
              entry.size > static_cast<uint64_t>(
                  std::numeric_limits<int64_t>::max())) {
            return {};
          }
          files.push_back({{"id", entry.id}, {"name", entry.name},
                           {"size", entry.size}});
        }
        json["files"] = std::move(files);
      }
      json["display"] = message.display;
      json["x"] = message.x;
      json["y"] = message.y;
      json["move"] = message.move;
      break;
    case MessageKind::kDropReply:
    case MessageKind::kDropResult:
      if (!ValidError(message.error)) return {};
      if (message.kind == MessageKind::kDropResult && !message.destination_name.empty()) {
        if (!message.ok || !ValidDestinationName(message.destination_name)) return {};
        json["destination_name"] = message.destination_name;
      }
      json["ok"] = message.ok;
      if (!message.error.empty()) json["error"] = message.error;
      break;
    case MessageKind::kInvalid:
      return {};
  }
  auto wire = json.dump(-1, ' ', false, Json::error_handler_t::replace);
  if (wire.size() > kMaxControlBytes) return {};
  return wire;
}

}  // namespace crossdesk::shell_drag
