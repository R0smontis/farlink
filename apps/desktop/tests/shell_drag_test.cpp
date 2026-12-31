/*
 * Deterministic shell-drag tests: wire validation, safe source commit,
 * conflict-safe placement and a two-controller gesture simulation covering
 * copy, move, source replacement, cancellation, wrong-session messages and
 * multi-file drops with duplicate base names. Drag uses manual Poll mode and
 * deferred clipboard paste uses two local workers with no GUI or native shell.
 *
 * Copyright (c) 2026 Farlink contributors
 * SPDX-License-Identifier: GPL-3.0-only
 */

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <iostream>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

#include "gui/features/clipboard/clipboard_file_transfer.h"
#include "filesystem_utf8.h"
#include "gui/features/file_transfer/shell_drag_commit.h"
#include "gui/features/file_transfer/shell_drag_controller.h"
#include "gui/features/file_transfer/shell_drag_notice.h"
#include "gui/features/file_transfer/shell_drag_protocol.h"
#include "stream_names.h"

namespace {

namespace fs = std::filesystem;
using crossdesk::PeerEventHandler;
using namespace crossdesk::shell_drag;

int failures = 0;

bool Expect(bool condition, const char* message) {
  if (condition) return true;
  std::cerr << "FAIL: " << message << '\n';
  ++failures;
  return false;
}

int64_t Unique() {
  static int64_t counter = 0;
  return static_cast<int64_t>(
      std::chrono::steady_clock::now().time_since_epoch().count()) +
         ++counter;
}

class TempDir {
 public:
  explicit TempDir(const std::string& label) {
    path = fs::temp_directory_path() /
           ("farlink-shell-drag-test-" + label + "-" +
            std::to_string(Unique()));
    std::error_code error;
    fs::create_directories(path, error);
  }
  ~TempDir() {
    std::error_code error;
    fs::remove_all(path, error);
  }
  fs::path path;
};

void WriteFile(const fs::path& path, const std::string& content) {
  std::error_code error;
  fs::create_directories(path.parent_path(), error);
  std::ofstream output(path, std::ios::binary | std::ios::trunc);
  output.write(content.data(), static_cast<std::streamsize>(content.size()));
}

std::string PathText(const fs::path& path) {
  const auto text = path.u8string();
  return {text.begin(), text.end()};
}

std::string ReadFile(const fs::path& path) {
  std::ifstream input(path, std::ios::binary);
  std::ostringstream output;
  output << input.rdbuf();
  return output.str();
}

std::size_t FileCount(const fs::path& directory) {
  std::size_t count = 0;
  std::error_code error;
  for (fs::directory_iterator it(directory, error), end;
       !error && it != end; it.increment(error)) {
    if (it->is_regular_file(error)) ++count;
  }
  return count;
}

std::set<std::string> FileContents(const fs::path& directory) {
  std::set<std::string> contents;
  std::error_code error;
  for (fs::directory_iterator it(directory, error), end;
       !error && it != end; it.increment(error)) {
    if (it->is_regular_file(error)) contents.insert(ReadFile(it->path()));
  }
  return contents;
}

namespace ft = crossdesk::file_transfer;

// Exercise the same TLS stream as the file manager. Only the small control
// messages are delivered inline to make the test independent of MiniRTC.
struct LocalStream {
  std::future<void> reader;
  std::atomic<unsigned> chunks{0};
  unsigned interrupt_after = 0;
  std::shared_ptr<ft::LanSend> Connect(const ft::SendState& file, ft::LanTarget target,
                                       ft::Deliver deliver) {
    if (!deliver) return {};
    const ft::LanRoute loopback{"127.0.0.1", "127.0.0.1"};
    auto link = std::make_shared<ft::LanSend>();
    link->Start(loopback, file, [&](const nlohmann::json& request) {
      auto offer = ft::LanOffer::Parse(nlohmann::json::parse(request.dump()));
      if (!offer || offer->target.kind != target.kind || offer->target.token != target.token)
        return false;
      reader = std::async(std::launch::async, [this, loopback, offer, link, deliver] {
        auto stream = ft::LanFileStream::Create(loopback);
        if (!stream) return;
        offer->Receive(*stream, [&](const nlohmann::json& response) {
          link->Reply(nlohmann::json::parse(response.dump()));
          return true;
        }, [&](const char* data, size_t size) {
          if (!deliver(data, size)) return false;
          if (++chunks == interrupt_after) stream->Stop();
          return true;
        });
      });
      return true;
    }, target);
    return link->Active() ? link : nullptr;
  }
  void Wait() { if (reader.valid()) reader.get(); }
  ~LocalStream() { Wait(); }
};

struct Harness {
  Harness(const fs::path& root) {
    const auto state = root / "state";
    staging_viewer = state / "stage-viewer";
    staging_host = state / "stage-host";
    trash = state / "trash";
    desktop = root / "Desktop";
    downloads = root / "Downloads";

    Controller::Callbacks viewer_callbacks;
    viewer_callbacks.open_lan = [this](PeerEventHandler*, const std::string&,
        const ft::SendState& file, uint32_t token) -> std::shared_ptr<ft::LanSend> {
      if (!use_lan) return {};
      Expect(!host_controller->LanReceiver(b_handler, "viewer", token + 1, file.id, file.total) &&
             !host_controller->LanReceiver(b_handler, "viewer", token, file.id, file.total + 1),
             "TLS drag rejects wrong gesture and size");
      return stream.Connect(file, {ft::LanTarget::Drag, token},
          host_controller->LanReceiver(b_handler, "viewer", token, file.id, file.total));
    };
    viewer_callbacks.events = [this](const std::string&) { return a_handler; };
    viewer_callbacks.authorized = [this](PeerEventHandler*, const std::string&) {
      return viewer_allowed;
    };
    viewer_callbacks.host_shell_allowed = [this] { return host_allowed; };
    viewer_callbacks.watch_only = [this](const std::string&) { return watch_only; };
    viewer_callbacks.staging_root = [this] { return staging_viewer; };
    viewer_callbacks.trash_root = [this] { return trash; };
    viewer_callbacks.map_point =
        [this](const std::string&, int, float, float, Point*) {
          viewer_map_invoked = true;
          return false;  // Viewer never maps; the host owns conversion.
        };
    viewer_callbacks.is_viewer_session = [](const std::string&) {
      return true;
    };
    viewer_callbacks.send_control =
        [this](PeerEventHandler* handler, const std::string& remote,
               const std::string& wire) {
          return handler == a_handler && remote == "host" && host_controller &&
                 host_controller->HandleControl(b_handler, "viewer",
                                                wire.data(), wire.size());
        };
    viewer_callbacks.send_file =
        [this](PeerEventHandler* handler, const std::string& remote,
               const char* label, const char* data, std::size_t size) {
          if (handler != a_handler || remote != "host" || !host_controller)
            return -1;
          if (label && std::string_view(label) == crossdesk::kFileStream) {
            ++sent_chunks;
            if (sent_chunks == revoke_after) viewer_allowed = false;
          }
          return SendTo(*host_controller, b_handler, "viewer", label, data,
                        size);
        };
    viewer_callbacks.files_at = [](Point) { return std::vector<std::string>{}; };
    viewer_callbacks.directory_at = [](Point) { return std::string{}; };
    viewer_callbacks.notice = [this](const Notice& notice) {
      viewer_notices.push_back(notice);
    };
    viewer = std::make_unique<Controller>(std::move(viewer_callbacks), false);

    Controller::Callbacks host_callbacks;
    host_callbacks.events = [this](const std::string&) { return b_handler; };
    host_callbacks.authorized = [this](PeerEventHandler*, const std::string&) {
      return host_allowed;
    };
    host_callbacks.host_shell_allowed = [this] { return host_allowed; };
    host_callbacks.watch_only = [](const std::string&) { return false; };
    host_callbacks.staging_root = [this] { return staging_host; };
    host_callbacks.trash_root = [this] { return trash; };
    host_callbacks.map_point =
        [this](const std::string&, int, float x, float y, Point* point) {
          if (!map_ok || !point) return false;
          host_point = Point{-1920.0 + static_cast<double>(x) * 100.0,
                             250.0 + static_cast<double>(y) * 100.0};
          *point = host_point;
          host_point_used = true;
          return true;
        };
    host_callbacks.is_viewer_session = [this](const std::string&) {
      return host_is_viewer_session;
    };
    host_callbacks.send_control =
        [this](PeerEventHandler* handler, const std::string& remote,
               const std::string& wire) {
          if (hold_drop_result && wire.find("\"drop_result\"") != std::string::npos) {
            held_result = wire;
            return true;
          }
          return handler == b_handler && remote == "viewer" && viewer &&
                 viewer->HandleControl(a_handler, "host", wire.data(),
                                       wire.size());
        };
    host_callbacks.send_file =
        [this](PeerEventHandler* handler, const std::string& remote,
               const char* label, const char* data, std::size_t size) {
          if (handler != b_handler || remote != "viewer" || !viewer) return -1;
          return SendTo(*viewer, a_handler, "host", label, data, size);
        };
    host_callbacks.files_at = [this](Point) {
      ++files_at_calls;
      return host_files;
    };
    host_callbacks.directory_at = [this](Point) {
      ++directory_at_calls;
      return host_directory;
    };
    host_callbacks.user_folder = [this](UserFolder folder) {
      return PathText(folder == UserFolder::Desktop ? desktop : downloads);
    };
    host_callbacks.notice = [this](const Notice& notice) {
      host_notices.push_back(notice);
    };
    host_controller =
        std::make_unique<Controller>(std::move(host_callbacks), false);

    viewer->SetSupport(a_handler, "host", true);
    host_controller->SetSupport(b_handler, "viewer", true);
  }

  static int SendTo(Controller& target, PeerEventHandler* handler,
                    const std::string& remote, const char* label,
                    const char* data, std::size_t size) {
    if (label &&
        std::string_view(label) == crossdesk::kFileFeedbackStream) {
      target.HandleAck(handler, remote, data, size);
      return 0;
    }
    target.HandleFileData(handler, remote, data, size);
    return 0;
  }

  void Pump(int iterations = 1000) {
    for (int index = 0; index < iterations; ++index) {
      viewer->Poll();
      host_controller->Poll();
    }
  }

  bool PumpUntil(const std::function<bool()>& done, int limit = 1000) {
    for (int index = 0; index < limit; ++index) {
      if (done()) return true;
      viewer->Poll();
      host_controller->Poll();
    }
    return done();
  }

  bool HasNotice(const std::vector<Notice>& notices, NoticeCode code) const {
    for (const auto& notice : notices)
      if (notice.code == code) return true;
    return false;
  }

  PeerEventHandler* a_handler = reinterpret_cast<PeerEventHandler*>(0x11);
  PeerEventHandler* b_handler = reinterpret_cast<PeerEventHandler*>(0x22);
  bool map_ok = true;
  bool watch_only = false;
  bool host_allowed = true;
  bool viewer_allowed = true;
  int sent_chunks = 0;
  int revoke_after = 0;
  bool host_is_viewer_session = false;
  bool hold_drop_result = false;
  std::string held_result;
  bool viewer_map_invoked = false;
  bool host_point_used = false;
  Point host_point{};
  int files_at_calls = 0;
  int directory_at_calls = 0;
  fs::path staging_viewer;
  fs::path staging_host;
  fs::path trash;
  fs::path desktop;
  fs::path downloads;
  std::vector<std::string> host_files;
  std::string host_directory;
  std::vector<Notice> viewer_notices;
  std::vector<Notice> host_notices;
  std::unique_ptr<Controller> viewer;
  std::unique_ptr<Controller> host_controller;
  bool use_lan = false;
  LocalStream stream;
};

void TestProtocol() {
  Message begin;
  begin.kind = MessageKind::kBegin;
  begin.id = 7;
  begin.display = 1;
  begin.x = 0.25;
  begin.y = 0.75;
  begin.secondary = true;
  auto wire = EncodeMessage(begin);
  Expect(!wire.empty(), "begin encodes");
  Expect(LooksLikeShellDrag(wire.data(), wire.size()), "looks like shell drag");
  Message parsed;
  std::string error;
  Expect(ParseMessage(wire.data(), wire.size(), &parsed, &error), "begin parses");
  Expect(parsed.kind == MessageKind::kBegin && parsed.id == 7 &&
             parsed.display == 1 && parsed.x == 0.25 &&
             parsed.y == 0.75 && parsed.secondary,
         "begin round trip");

  Message drop;
  drop.kind = MessageKind::kDropBegin;
  drop.id = 9;
  drop.display = 0;
  drop.x = 0.1;
  drop.y = 0.2;
  drop.move = true;
  drop.files = {{11, "same.txt", 3}, {12, "same.txt", 5}};
  wire = EncodeMessage(drop);
  Expect(!wire.empty(), "drop encodes");
  Expect(ParseMessage(wire.data(), wire.size(), &parsed, &error), "drop parses");
  Expect(parsed.files.size() == 2 && parsed.files[1].id == 12 &&
             parsed.move,
         "drop round trip");

  nlohmann::json duplicate = {
      {"type", "shell_drag"}, {"version", 1}, {"op", "drop_begin"},
      {"id", 9}, {"display", 0}, {"x", 0.1}, {"y", 0.2}, {"move", false}};
  duplicate["files"] = nlohmann::json::array(
      {{{"id", 5}, {"name", "a.txt"}, {"size", 1}},
       {{"id", 5}, {"name", "b.txt"}, {"size", 1}}});
  auto text = duplicate.dump();
  Expect(!ParseMessage(text.data(), text.size(), &parsed, &error),
         "duplicate file id rejected");
  nlohmann::json bad_name = duplicate;
  bad_name["files"][0]["name"] = "../escape.txt";
  bad_name["files"][1]["id"] = 6;
  text = bad_name.dump();
  Expect(!ParseMessage(text.data(), text.size(), &parsed, &error),
         "path-like name rejected");
  nlohmann::json bad_version = {
      {"type", "shell_drag"}, {"version", 2}, {"op", "cancel"}, {"id", 1}};
  text = bad_version.dump();
  Expect(!ParseMessage(text.data(), text.size(), &parsed, &error),
         "unknown version rejected");
  nlohmann::json bad_point = {
      {"type", "shell_drag"}, {"version", 1}, {"op", "begin"}, {"id", 1},
      {"display", 0}, {"x", 2.0}, {"y", 0}, {"secondary", false}};
  text = bad_point.dump();
  Expect(!ParseMessage(text.data(), text.size(), &parsed, &error),
         "out-of-range point rejected");
  Message invalid_encode = begin;
  invalid_encode.display = -1;
  Expect(EncodeMessage(invalid_encode).empty(),
         "encoder rejects negative display boundary");
  invalid_encode = begin;
  invalid_encode.x = 1.000001;
  Expect(EncodeMessage(invalid_encode).empty(),
         "encoder rejects coordinate above normalized boundary");
  Message reply;
  reply.kind = MessageKind::kCommitReply;
  reply.id = 11;
  reply.ok = false;
  reply.retained = true;
  reply.error = "source_changed";
  wire = EncodeMessage(reply);
  Expect(ParseMessage(wire.data(), wire.size(), &parsed, &error), "reply parses");
  Expect(parsed.retained && !parsed.ok && parsed.error == "source_changed",
         "reply round trip");

  Message result;
  result.kind = MessageKind::kDropResult;
  result.id = 18;
  wire = EncodeMessage(result);
  Expect(ParseMessage(wire.data(), wire.size(), &parsed) && parsed.destination_name.empty(),
         "a previous-version result needs no folder label");
  result.destination_name = "Downloads";
  wire = EncodeMessage(result);
  Expect(ParseMessage(wire.data(), wire.size(), &parsed) && parsed.destination_name == "Downloads",
         "the receiving endpoint can confirm a destination basename");
  for (const auto* invalid : {"../folder", "C:\\folder", "..", "bad\nfolder"}) {
    auto forged = nlohmann::json::parse(wire);
    forged["destination_name"] = invalid;
    const auto data = forged.dump();
    result.destination_name = invalid;
    Expect(EncodeMessage(result).empty() && !ParseMessage(data.data(), data.size(), &parsed),
           "destination label rejects paths and control characters in both directions");
  }
}

void TestCommitAndPlacement() {
  TempDir temp("commit");
  const auto source = temp.path / "source.txt";
  WriteFile(source, "original");
  FileFingerprint fingerprint;
  Expect(CaptureFingerprint(source, &fingerprint), "capture fingerprint");
  Expect(CommitSource(source, fingerprint, temp.path / "trash") ==
             SourceCommit::kRelinquished,
         "unchanged source relinquished");
  Expect(!fs::exists(source), "source moved to trash");

  const auto trash = temp.path / "trash-preexisting";
  fs::create_directories(trash);
  WriteFile(trash / "trashme.txt", "sentinel");
  const auto trash_me = temp.path / "trashme.txt";
  WriteFile(trash_me, "payload");
  Expect(CaptureFingerprint(trash_me, &fingerprint), "capture trash source");
  Expect(CommitSource(trash_me, fingerprint, trash) ==
             SourceCommit::kRelinquished,
         "commit with pre-existing trash name");
  Expect(ReadFile(trash / "trashme.txt") == "sentinel",
         "pre-existing trash entry is not overwritten");
  Expect(FileContents(trash).count("payload") == 1,
         "source is recoverable under a unique trash name");

  const auto replaced = temp.path / "replaced.txt";
  WriteFile(replaced, "before");
  Expect(CaptureFingerprint(replaced, &fingerprint), "capture replacement");
  WriteFile(replaced, "after replacement");
  Expect(CommitSource(replaced, fingerprint, temp.path / "trash") ==
             SourceCommit::kRetainedChanged,
         "replacement retained");
  Expect(fs::exists(replaced), "replacement still exists");

  const auto staged = temp.path / "staged";
  const auto destination = temp.path / "destination";
  fs::create_directories(destination);
  WriteFile(staged / "a" / "report.txt", "A");
  WriteFile(staged / "b" / "report.txt", "B");
  WriteFile(destination / "report.txt", "existing");
  auto report = PlaceStagedFiles(
      {{staged / "a" / "report.txt", "report.txt"},
       {staged / "b" / "report.txt", "report.txt"}},
      destination);
  Expect(report.ok && report.placed == 2 && report.outputs.size() == 2,
         "multi-file placement succeeds");
  std::set<std::string> names;
  for (const auto& output : report.outputs) {
    names.insert(output.filename().string());
    Expect(fs::is_regular_file(output), "placed output exists");
  }
  Expect(names.size() == 2, "duplicate names get distinct outputs");
  Expect(ReadFile(destination / "report.txt") == "existing",
         "existing file is never overwritten");
  const auto contents = FileContents(destination);
  Expect(contents.count("A") && contents.count("B") && contents.count("existing"),
         "all contents preserved");
}

void TestExportCopy() {
  TempDir temp("export-copy");
  const auto source_a = temp.path / "a.txt";
  const auto source_b = temp.path / "nested" / "b.txt";
  const auto destination = temp.path / "destination";
  fs::create_directories(destination);
  WriteFile(source_a, "alpha");
  WriteFile(source_b, "beta");
  Harness harness(temp.path / "state");
  harness.host_files = {PathText(source_a), PathText(source_b)};
  harness.host_directory = PathText(destination);

  const auto gesture = harness.viewer->BeginExport("host", 0, 0.25f, 0.5f, false);
  Expect(gesture != 0, "begin returns gesture");
  Expect(harness.viewer->FinishExport("host", gesture, PathText(destination),
                                      false),
         "finish copy");
  Expect(harness.PumpUntil([&] { return FileCount(destination) == 2; }),
         "copy transfers both files");
  Expect(fs::exists(source_a) && fs::exists(source_b),
         "copy keeps host sources");
  const auto contents = FileContents(destination);
  Expect(contents.count("alpha") && contents.count("beta"),
         "copy contents published");
  Expect(!harness.viewer_map_invoked, "viewer never maps coordinates");
  Expect(harness.host_point_used && harness.host_point.x < 0 &&
             harness.host_point.x > -1920.0,
         "host maps normalized point with multi-monitor offset");
  Expect(!harness.HasNotice(harness.host_notices,
                            NoticeCode::kHostSourceRetained),
         "copy retains no source notice");
}

void TestExportMoveSourceReplacement() {
  TempDir temp("export-move");
  const auto source_a = temp.path / "a.txt";
  const auto source_b = temp.path / "b.txt";
  const auto destination = temp.path / "destination";
  fs::create_directories(destination);
  WriteFile(source_a, "alpha");
  WriteFile(source_b, "OLD");
  Harness harness(temp.path / "state");
  harness.host_files = {PathText(source_a), PathText(source_b)};

  const auto gesture = harness.viewer->BeginExport("host", 0, 0.25f, 0.5f, true);
  Expect(gesture != 0, "begin returns gesture");
  // Resolve and snapshot the originals, but do not start the transfer yet.
  harness.host_controller->Poll();
  WriteFile(source_b, "NEW-REPLACEMENT");
  Expect(harness.viewer->FinishExport("host", gesture, PathText(destination),
                                      true),
         "finish move");
  Expect(harness.PumpUntil([&] {
           return harness.HasNotice(harness.host_notices, NoticeCode::kTransferFailed);
         }), "replacement aborts the batch");
  Expect(fs::exists(source_a) && fs::exists(source_b), "failed batch keeps both sources");
  Expect(ReadFile(source_b) == "NEW-REPLACEMENT",
         "replacement content untouched");
  Expect(!FileContents(destination).count("NEW-REPLACEMENT"),
         "a replacement is not sent under the original gesture");
  Expect(!harness.viewer_map_invoked, "viewer mapping stays unused on move");
  Expect(harness.host_point_used, "host mapping is used on move");
}

void TestCancel() {
  TempDir temp("cancel");
  const auto source = temp.path / "a.txt";
  const auto destination = temp.path / "destination";
  fs::create_directories(destination);
  WriteFile(source, "alpha");
  Harness harness(temp.path / "state");
  harness.host_files = {PathText(source)};

  const auto gesture = harness.viewer->BeginExport("host", 0, 0.25f, 0.5f, false);
  Expect(gesture != 0, "begin returns gesture");
  harness.host_controller->Poll();
  harness.viewer->Poll();
  harness.host_controller->Poll();
  Expect(harness.viewer->FinishExport("host", gesture, "", false),
         "empty destination cancels");
  harness.Pump(50);
  Expect(fs::exists(source), "cancel keeps source");
  Expect(FileCount(destination) == 0, "cancel publishes nothing");
  Expect(harness.viewer_notices.empty() && !fs::exists(harness.staging_viewer),
         "a normal release inside leaves no download notice or staging artifacts");
}

void TestWrongSession() {
  TempDir temp("wrong-session");
  const auto source = temp.path / "a.txt";
  const auto destination = temp.path / "destination";
  fs::create_directories(destination);
  WriteFile(source, "alpha");
  Harness harness(temp.path / "state");
  harness.host_files = {PathText(source)};

  const auto gesture = harness.viewer->BeginExport("host", 0, 0.25f, 0.5f, true);
  Expect(gesture != 0, "begin returns gesture");
  harness.host_controller->Poll();
  Message finish;
  finish.kind = MessageKind::kFinish;
  finish.id = gesture;
  finish.ok = false;
  const auto wire = EncodeMessage(finish);
  auto* wrong = reinterpret_cast<PeerEventHandler*>(0x99);
  Expect(harness.host_controller->HandleControl(wrong, "viewer", wire.data(),
                                                wire.size()),
         "wrong-session message consumed");
  Expect(harness.viewer->FinishExport("host", gesture, PathText(destination),
                                      true),
         "real finish accepted");
  Expect(harness.PumpUntil([&] { return !fs::exists(source); }),
         "correct session completes move");
}

void TestDropSameNameMultiFile() {
  TempDir temp("drop");
  const auto source_a = temp.path / "one" / "report.txt";
  const auto source_b = temp.path / "two" / "report.txt";
  const auto source_c = temp.path / "three" / "other.bin";
  const auto destination = temp.path / "destination";
  fs::create_directories(destination);
  WriteFile(source_a, "A");
  WriteFile(source_b, "B");
  WriteFile(source_c, "C");
  Harness harness(temp.path / "state");
  harness.host_directory = PathText(destination);
  fs::create_directories(harness.desktop);
  fs::create_directories(harness.downloads);

  Expect(harness.viewer->DropLocalFiles(
             "host", {PathText(source_a), PathText(source_b), PathText(source_c)},
             0, 0.2f, 0.3f, false),
         "multi-file drop queued");
  Expect(harness.PumpUntil([&] { return FileCount(destination) == 3; }),
         "multi-file drop publishes all files");
  const auto contents = FileContents(destination);
  Expect(contents.count("A") && contents.count("B") && contents.count("C"),
         "duplicate base names keep both contents");
  Expect(fs::exists(source_a) && fs::exists(source_b) && fs::exists(source_c),
         "copy drop keeps local sources");

  const auto moved = temp.path / "move.txt";
  WriteFile(moved, "MOVE");
  harness.hold_drop_result = true;
  Expect(harness.viewer->DropLocalFiles("host", {PathText(moved)}, 0, 0.2f, 0.3f,
                                        true),
         "move drop queued");
  Expect(harness.PumpUntil([&] { return !harness.held_result.empty(); }), "batch result is waiting");
  harness.Pump(5);
  Expect(fs::exists(moved), "per-file ACK alone cannot remove the source");
  harness.viewer->HandleControl(harness.a_handler, "host", harness.held_result.data(), harness.held_result.size());
  Expect(harness.PumpUntil([&] { return !fs::exists(moved); }),
         "move drop deletes local source after ACK");
  Expect(FileContents(destination).count("MOVE") == 1,
         "move drop content published");
  Expect(fs::is_empty(harness.desktop) && fs::is_empty(harness.downloads),
         "a specific shell folder takes priority over both fallbacks");
}

void TestClipboardPrefetchLimits() {
  using Promise = crossdesk::ClipboardFilePromise;
  constexpr uint64_t limit = 8 * 1024 * 1024;
  Expect(!Promise({}).CanPrefetch(), "no empty clipboard batch");
  Expect(Promise({{1, "capture.png", limit - 1}, {2, "note.txt", 1}}).CanPrefetch(),
         "small clipboard batch includes its exact budget");
  Expect(!Promise({{1, "a", limit}, {2, "b", 1}}).CanPrefetch() &&
         !Promise({{1, "a", 1}, {2, "b", UINT64_MAX}}).CanPrefetch(),
         "large or overflowing totals remain on demand");
  Expect(!Promise(std::vector<Promise::Entry>(17)).CanPrefetch(), "bounded clipboard batch count");
  Promise offer({{1, "capture.png", 1}});
  int calls = 0;
  offer.SetRequest([&] { ++calls; });
  Expect(offer.Request() && offer.Request() && calls == 1 && !offer.ReadyFiles(),
         "prefetch and an early OS paste share a non-blocking request");
  auto files = std::make_shared<Promise::Files>();
  offer.Resolve(files);
  Expect(offer.ReadyFiles() == files && offer.Wait() == files, "both consumers see the same cache");
  offer.Cancel();
  Expect(!offer.ReadyFiles() && !offer.Request(), "cancellation closes access to prefetched data");
}

// Exercise both real transfer workers. No native paste or blocking Wait()
// is issued before resolving and inspecting the prefetched files.
void TestClipboardEagerCopy() {
  using Transfer = crossdesk::ClipboardFileTransfer;
  using Offer = std::shared_ptr<crossdesk::ClipboardFilePromise>;
  using namespace std::chrono_literals;
  TempDir temp("eager-copy");
  const auto image = temp.path / "capture.png";
  const auto note = temp.path / "note.txt";
  const std::string pixels(crossdesk::kFileChunkSize * 2 + 17, '\0');
  WriteFile(image, pixels);
  WriteFile(note, "copied back");
  struct Endpoint {
    std::atomic<int> requests{0};
    std::promise<bool> completed;
    Offer pending;
    std::unique_ptr<Transfer> worker;
    void Start(Endpoint& remote) {
      worker = std::make_unique<Transfer>(
          [&remote](const std::string& frame) {
            remote.worker->Receive(frame.data(), frame.size());
            return true;
          }, [] { return std::optional<uint64_t>{1}; },
          [this](Offer offer, uint64_t, uint32_t token) {
            pending = std::move(offer);
            pending->SetRequest([this, token] {
              ++requests;
              if (!worker->Paste(token)) pending->Cancel();
            });
            if (!pending->CanPrefetch() || !pending->Request()) completed.set_value(false);
          }, Transfer::Progress{}, [this](const Transfer::ReceiveProgress& progress) {
            if (progress.status == ft::ReceiveStatus::Completed)
              completed.set_value(true);
          });
    }
    bool Received() {
      auto ready = completed.get_future();
      return ready.wait_for(3s) == std::future_status::ready && ready.get();
    }
  } left, right;
  left.Start(right);
  right.Start(left);
  left.worker->Copy({PathText(image), PathText(note)});
  if (Expect(right.Received(), "small files complete before any OS paste request")) {
    const auto files = right.pending->ReadyFiles();
    Expect(files && files->paths.size() == 2 &&
               ReadFile(crossdesk::PathFromUtf8(files->paths[0])) == pixels &&
               ReadFile(crossdesk::PathFromUtf8(files->paths[1])) == "copied back",
           "the entire prefetched batch is available in copy order");
    Expect(right.pending->Request() && right.requests == 1,
           "a subsequent paste does not redownload cached files");
    right.worker->Copy({PathText(note)});
    if (Expect(left.Received(), "reverse clipboard copy also completes without a paste")) {
      const auto back = left.pending->ReadyFiles();
      Expect(back && back->paths.size() == 1 &&
                 ReadFile(crossdesk::PathFromUtf8(back->paths[0])) == "copied back" &&
                 left.requests == 1, "reverse copy delivers its own cache");
    }
  }
  left.worker->Stop();
  right.worker->Stop();
}

void TestClipboardPasteAfterBlur(bool revoke, bool lan = false, unsigned interrupt_after = 0) {
  using Transfer = crossdesk::ClipboardFileTransfer;
  using Promise = std::shared_ptr<crossdesk::ClipboardFilePromise>;
  using namespace std::chrono_literals;
  TempDir temp("deferred-paste");
  const auto source = temp.path / "report.txt";
  const std::string contents(crossdesk::kFileChunkSize * (lan ? 32 : 2) + 17, 'a');
  LocalStream stream;
  stream.interrupt_after = interrupt_after;
  WriteFile(source, contents);

  std::atomic<bool> focused{true};
  std::atomic<bool> allowed{true};
  std::atomic<uint32_t> published{0};
  std::atomic<unsigned> chunks{0};
  std::promise<Promise> received_offer;
  auto offer = received_offer.get_future();
  std::promise<std::string> ready_message;
  auto ready = ready_message.get_future();
  std::promise<bool> completed;
  auto done = completed.get_future();
  Transfer* sender = nullptr;
  Transfer* receiver = nullptr;
  Transfer destination([&](const std::string& frame) {
    // Hold the paste request until the test checks the blurred admission gate.
    if (frame[0] == 2) ready_message.set_value(frame);
    else sender->Receive(frame.data(), frame.size());
    return true;
  }, [&]() -> std::optional<uint64_t> {
    if (!focused) return {};
    return 1;
  }, [&](Promise pending, uint64_t, uint32_t token) {
    pending->SetRequest([&, token] { receiver->Paste(token); });
    published = token;
    received_offer.set_value(std::move(pending));
  }, {}, [&](const Transfer::ReceiveProgress& progress) {
    if (progress.status == crossdesk::file_transfer::ReceiveStatus::Completed)
      completed.set_value(!revoke && progress.received == contents.size() && progress.completed_files == 1);
    else if (progress.status == crossdesk::file_transfer::ReceiveStatus::Cancelled)
      completed.set_value(revoke && progress.received == 0);
  }, [&] { return allowed.load(); });
  receiver = &destination;
  Transfer origin([&](const std::string& frame) {
    if (!focused) {
      if (!destination.CanContinuePaste(frame.data(), frame.size(), published)) return false;
      ++chunks;
    }
    destination.Receive(frame.data(), frame.size());
    return true;
  }, [] { return std::optional<uint64_t>{}; }, [](Promise pending, uint64_t, uint32_t) {
    pending->Cancel();
  }, {}, {}, {}, [&](const ft::SendState& file, uint32_t token) -> std::shared_ptr<ft::LanSend> {
    if (!lan || !destination.CanReceiveLan(token, file.id, file.total) ||
        destination.CanReceiveLan(token + 1, file.id, file.total) ||
        destination.CanReceiveLan(token, file.id, file.total + 1)) return {};
    return stream.Connect(file, {ft::LanTarget::Paste, token}, [&, token](const char* data, size_t size) {
      return destination.ReceiveLanChunk(token, data, size);
    });
  });
  sender = &origin;
  origin.Copy({PathText(source)});
  if (Expect(offer.wait_for(2s) == std::future_status::ready, "remote clipboard offer received")) {
    const auto pending = offer.get();
    Expect(!destination.CanReceiveLan(published, pending->entries()[0].id, contents.size()),
           "an unrequested clipboard offer cannot open a LAN stream");
    focused = false;
    std::string cancel(5, '\0');
    cancel[0] = 5;
    for (int i = 0; i < 4; ++i) cancel[i + 1] = static_cast<char>(published.load() >> (8 * i));
    const auto admitted = [&](const std::string& packet) {
      return destination.CanContinuePaste(packet.data(), packet.size(), published);
    };
    Expect(!admitted(cancel) && chunks == 0, "metadata alone does not authorize blurred traffic");
    if (Expect(pending->Request() && ready.wait_for(2s) == std::future_status::ready,
               "native paste starts after focus leaves the viewport")) {
      const auto request = ready.get();
      auto stale = cancel;
      stale[1] ^= 1;
      auto unsolicited = cancel;
      unsolicited[0] = 8;
      Expect(admitted(cancel) && !admitted(stale) && !admitted(unsolicited) && !admitted(request),
             "only the requested paste may receive terminal control while blurred");
      if (revoke) {
        allowed = false;
        Expect(done.wait_for(2s) == std::future_status::ready && done.get() &&
                   !pending->valid() && !admitted(cancel) && chunks == 0,
               "permission revocation wakes a waiting paste and closes the grant before any bytes");
      } else {
        origin.Receive(request.data(), request.size());
      }
      if (!revoke && Expect(done.wait_for(2s) == std::future_status::ready && done.get(),
                            "blurred paste completes with the exact byte count")) {
        const auto files = pending->Wait();
        Expect(pending->ReadyFiles() == files, "completed transfer can publish paths without waiting");
        // The clipboard worker publishes completion inside deliver(). The TLS
        // reader only counts the accepted packet after deliver() returns.
        stream.Wait();
        const unsigned total_chunks = lan ? 33u : 3u;
        const unsigned tls_chunks = !lan ? 0u : interrupt_after ? interrupt_after : total_chunks;
        Expect(stream.chunks == tls_chunks, "paste accepts exactly the negotiated TLS chunks");
        Expect(chunks == total_chunks - tls_chunks, "paste resumes with only the remaining RTC chunks");
        Expect(files && files->paths.size() == 1 &&
                   ReadFile(crossdesk::PathFromUtf8(files->paths.front())) == contents,
               "multi-chunk paste delivers the actual copied bytes");
        Expect(!admitted(cancel), "completion ends blurred authorization");
      }
    }
    destination.CancelReceive(published);
    Expect(!destination.Paste(published) && !admitted(cancel), "a cancelled token cannot restart");
  }
  origin.Stop();
  stream.Wait();
  destination.Stop();
}

void TestLanDrop(unsigned interrupt_after = 0) {
  TempDir temp("lan-drop");
  Harness harness(temp.path / "state");
  harness.use_lan = true;
  harness.stream.interrupt_after = interrupt_after;
  const auto source = temp.path / "large.dat";
  const std::string content(32 * crossdesk::kFileChunkSize + 99, 'a');
  WriteFile(source, content);
  fs::create_directories(harness.downloads);
  harness.host_directory = PathText(harness.downloads);
  Expect(harness.viewer->DropLocalFiles("host", {PathText(source)}, 0, .4f, .6f, false),
         "LAN drop accepted");
  for (int attempt = 0; attempt < 2000 && FileCount(harness.downloads) == 0; ++attempt) {
    harness.Pump(1);
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  harness.stream.Wait();
  const auto tls_chunks = interrupt_after ? interrupt_after : 33u;
  Expect(harness.sent_chunks == 33 - tls_chunks && harness.stream.chunks == tls_chunks &&
             ReadFile(harness.downloads / "large.dat") == content && fs::exists(source),
         "LAN drop honors the gesture destination and preserves the source");
}

void TestAppKitPoints() {
  const auto retina = DesktopPointFromAppKit(300.5, 450.25, 900);
  Expect(retina.x == 300.5 && retina.y == 449.75, "Retina coordinates stay in points");
  const auto above_left = DesktopPointFromAppKit(-1210, 1010, 900);
  Expect(above_left.x == -1210 && above_left.y == -110,
         "mixed-DPI displays preserve global offsets above and left of the main screen");
  const auto below = DesktopPointFromAppKit(2050, -310, 900);
  Expect(below.x == 2050 && below.y == 1210, "display below the primary uses its global offset");
}

void TestBatchedDrop(bool revoke) {
  TempDir temp("batch");
  Harness harness(temp.path / "state");
  const auto source = temp.path / "large.dat";
  const std::string content(20 * crossdesk::kFileChunkSize + 99, 'b');
  WriteFile(source, content);
  fs::create_directories(harness.downloads);
  harness.host_directory = PathText(harness.downloads);
  if (revoke) harness.revoke_after = 2;
  Expect(harness.viewer->DropLocalFiles("host", {PathText(source)}, 0, .4f, .6f, false),
         "large import accepted");
  Expect(harness.PumpUntil([&] { return harness.sent_chunks > 0; }, 20),
         "large import starts sending");
  if (revoke) {
    harness.Pump(10);
    Expect(harness.sent_chunks == 2 && FileCount(harness.downloads) == 0,
           "mid-batch authorization loss stops the next chunk");
  } else {
    Expect(harness.sent_chunks > 1 && harness.sent_chunks < 21,
           "one tick sends a bounded batch before yielding");
    Expect(harness.PumpUntil([&] { return FileCount(harness.downloads) == 1; }, 20) &&
           ReadFile(harness.downloads / "large.dat") == content,
           "batched import preserves all bytes through the final partial chunk");
  }
}

void TestFolderDrops() {
  TempDir temp("folders");
  const auto source = temp.path / "source";
  WriteFile(source / "one" / "same.txt", "alpha");
  WriteFile(source / "two" / "same.txt", "beta");
  WriteFile(source / "three.txt", "gamma");
  const std::set<std::string> expected{"alpha", "beta", "gamma"};
  Harness harness(temp.path / "state");
  fs::create_directories(harness.desktop);
  fs::create_directories(harness.downloads);
  harness.host_directory = PathText(harness.downloads);
  Expect(harness.viewer->DropLocalFiles("host", {PathText(source)}, 0, .4f, .6f, false),
         "folder import accepted");
  Expect(harness.PumpUntil([&] {
    return harness.HasNotice(harness.viewer_notices, NoticeCode::kTransferCompleted);
  }) && FileContents(harness.downloads) == expected,
         "a recursive import retains every file despite duplicate basenames");
  Expect(harness.HasNotice(harness.viewer_notices, NoticeCode::kTransferStarted) &&
             harness.viewer_notices.back().message.find("Downloads") != std::string::npos,
         "sender sees the confirmed folder on completion");

  harness.viewer_notices.clear();
  harness.host_files = {PathText(source)};
  const auto gesture = harness.viewer->BeginExport("host", 0, .1f, .2f, false);
  harness.host_controller->Poll();
  Expect(harness.viewer->ExportSource("host", gesture) == SourceHit::Files,
         "ordinary primary-button press on a folder can be exported");
  const auto folder = ResolveDropDirectory({}, [&](UserFolder which) {
    return PathText(which == UserFolder::Desktop ? harness.desktop : harness.downloads);
  });
  Expect(folder == harness.desktop && harness.viewer->FinishExport(
             "host", gesture, PathText(folder), false), "outside drop falls back to Desktop");
  Expect(harness.PumpUntil([&] { return FileCount(harness.desktop) == 3; }) &&
             FileContents(harness.desktop) == expected, "folder export preserves file contents");
  Expect(harness.HasNotice(harness.viewer_notices, NoticeCode::kTransferCompleted) &&
             harness.viewer_notices.back().message.find("Desktop") != std::string::npos,
         "fallback download confirms the actual folder");
}

void TestFolderLimitsAndDenial() {
  TempDir temp("folder-limits");
  Harness harness(temp.path / "state");
  fs::create_directories(harness.desktop);
  const auto folder = temp.path / "source";
  fs::create_directories(folder);
  const auto drop = [&] {
    return harness.viewer->DropLocalFiles("host", {PathText(folder)}, 0, .4f, .6f, true);
  };
  Expect(!drop() && harness.HasNotice(harness.viewer_notices, NoticeCode::kTransferFailed),
         "empty folders report why they cannot be transferred");
  for (std::size_t i = 0; i <= kMaxFiles; ++i) WriteFile(folder / std::to_string(i), "data");
  harness.viewer_notices.clear();
  Expect(!drop() && harness.HasNotice(harness.viewer_notices, NoticeCode::kTransferFailed),
         "an over-limit folder rejects the whole move");
  harness.Pump(3);
  Expect(FileCount(folder) == kMaxFiles + 1 && fs::is_empty(harness.desktop),
         "rejected folder cannot cause a partial move");
#ifndef _WIN32
  const auto unsafe = temp.path / "unsafe";
  WriteFile(unsafe / "ordinary", "copy");
  fs::create_directory_symlink(folder, unsafe / "external");
  Expect(!harness.viewer->DropLocalFiles("host", {PathText(unsafe)}, 0, .2f, .2f, true) &&
             fs::exists(unsafe / "ordinary"), "folder links cannot bring in other trees");
#endif
  harness.watch_only = true;
  Expect(!drop() && harness.HasNotice(harness.viewer_notices, NoticeCode::kTransferDenied),
         "view-only drops surface a permission denial");
}

void TestDropFallbackFolders() {
  TempDir temp("drop-fallback");
  Harness harness(temp.path / "host");
  const auto source = temp.path / "viewer" / "report.txt";
  WriteFile(source, "incoming");
  WriteFile(harness.desktop / "report.txt", "existing");
  fs::create_directories(harness.downloads);

  Expect(harness.viewer->DropLocalFiles("host", {PathText(source)}, 0, .3f, .4f, false),
         "drop over a non-shell window queued");
  Expect(harness.PumpUntil([&] { return FileCount(harness.desktop) == 2; }),
         "an unresolved drop reaches the host Desktop");
  Expect(ReadFile(harness.desktop / "report.txt") == "existing" &&
             FileContents(harness.desktop).count("incoming") &&
             fs::is_empty(harness.downloads) && ReadFile(source) == "incoming",
         "Desktop fallback preserves existing names and leaves the copy source alone");

  // The shell saw a folder that disappeared before the drop was resolved.
  harness.host_directory = PathText(temp.path / "stale");
  harness.desktop = temp.path / "no-desktop";
  Expect(harness.viewer->DropLocalFiles("host", {PathText(source)}, 0, .3f, .4f, true),
         "drop with a missing Desktop queued");
  Expect(harness.PumpUntil([&] { return !fs::exists(source); }) &&
             ReadFile(harness.downloads / "report.txt") == "incoming",
         "Downloads receives a verified move when both preferred folders are missing");
  Expect(!harness.HasNotice(harness.viewer_notices, NoticeCode::kNoHostTarget),
         "successful fallback does not report a missing target");
  Expect(harness.HasNotice(harness.viewer_notices, NoticeCode::kTransferCompleted) &&
             harness.viewer_notices.back().message.find("Downloads") != std::string::npos,
         "the fallback directory is visible to the sender");
}

void TestDropFailureKeepsSource() {
  TempDir temp("drop-failure");
  const auto source = temp.path / "a.txt";
  WriteFile(source, "alpha");
  Harness harness(temp.path / "state");
  WriteFile(harness.desktop, "regular file");
  Expect(harness.viewer->DropLocalFiles("host", {PathText(source)}, 0, 0.2f, 0.3f,
                                        true),
         "drop request queued");
  harness.Pump(40);
  Expect(ReadFile(source) == "alpha" && ReadFile(harness.desktop) == "regular file",
         "a failed move preserves the source and refuses an invalid Desktop");
  Expect(harness.HasNotice(harness.viewer_notices, NoticeCode::kNoHostTarget) &&
             harness.viewer_notices.back().message.find("folder") != std::string::npos,
         "missing fallback directories report the host target error");

  fs::create_directories(harness.downloads);
  harness.map_ok = false;
  harness.viewer_notices.clear();
  Expect(harness.viewer->DropLocalFiles("host", {PathText(source)}, 0, 0.2f, 0.3f,
                                        true),
         "drop is queued before host mapping");
  harness.Pump(40);
  Expect(fs::exists(source) && fs::is_empty(harness.downloads),
         "failed host display validation cannot use a fallback");
  Expect(harness.HasNotice(harness.viewer_notices,
                           NoticeCode::kNoHostTarget),
         "host mapping failure reports no host target");
}

void TestNoBytesBeforeFinish() {
  TempDir temp("gated");
  const auto source = temp.path / "a.txt";
  const auto destination = temp.path / "destination";
  fs::create_directories(destination);
  WriteFile(source, "alpha");
  Harness harness(temp.path / "state");
  harness.host_files = {PathText(source)};

  const auto gesture = harness.viewer->BeginExport("host", 0, 0.25f, 0.5f, false);
  Expect(gesture != 0, "gated begin returns gesture");
  Expect(harness.viewer->ExportSource("host", gesture) == SourceHit::Pending,
         "unanswered source lookup remains pending");
  harness.host_controller->Poll();
  Expect(harness.viewer->ExportSource("host", gesture) == SourceHit::Files,
         "live selection reports a non-empty file set");
  harness.Pump(80);
  Expect(harness.files_at_calls == 1, "begin hit-tests the host selection once");
  Expect(FileCount(destination) == 0, "no bytes before accepted finish");
  Expect(fs::exists(source), "gated begin keeps source");
  Expect(harness.viewer->FinishExport("host", gesture, PathText(destination),
                                      false),
         "gated finish accepted");
  Expect(harness.PumpUntil([&] { return FileCount(destination) == 1; }),
         "transfer starts only after finish");
}

void TestMoveTargetFailureRetainsSource() {
  TempDir temp("target-failure");
  const auto source = temp.path / "a.txt";
  const auto destination = temp.path / "destination";
  fs::create_directories(destination);
  WriteFile(source, "alpha");
  Harness harness(temp.path / "state");
  harness.host_files = {PathText(source)};

  const auto gesture = harness.viewer->BeginExport("host", 0, 0.25f, 0.5f, false);
  Expect(gesture != 0, "target-failure begin");
  Expect(harness.viewer->FinishExport("host", gesture, PathText(destination),
                                      true),
         "target-failure finish");
  std::error_code error;
  fs::remove_all(destination, error);
  Expect(!error, "destination removed before placement");
  Expect(harness.PumpUntil([&] {
           return harness.HasNotice(harness.host_notices,
                                    NoticeCode::kHostSourceRetained);
         }),
         "failed placement keeps host source");
  Expect(fs::exists(source), "host source survives failed target placement");
}

void TestHostRoleRejectsViewerSessionRequests() {
  TempDir temp("role");
  const auto source = temp.path / "a.txt";
  WriteFile(source, "alpha");
  Harness harness(temp.path / "state");
  harness.host_is_viewer_session = true;
  harness.host_files = {PathText(source)};

  Message begin;
  begin.kind = MessageKind::kBegin;
  begin.id = 71;
  begin.display = 0;
  begin.x = 0.5;
  begin.y = 0.5;
  auto wire = EncodeMessage(begin);
  Expect(harness.host_controller->HandleControl(
             harness.b_handler, "viewer", wire.data(), wire.size()),
         "viewer-session begin consumed");
  Message drop;
  drop.kind = MessageKind::kDropBegin;
  drop.id = 72;
  drop.display = 0;
  drop.x = 0.5;
  drop.y = 0.5;
  drop.move = false;
  drop.files = {{31, "a.txt", 5}};
  wire = EncodeMessage(drop);
  Expect(harness.host_controller->HandleControl(
             harness.b_handler, "viewer", wire.data(), wire.size()),
         "viewer-session drop consumed");
  harness.Pump(20);
  Expect(harness.files_at_calls == 0 && harness.directory_at_calls == 0,
         "viewer role never touches host shell");
}

void TestWithdrawLiveHostedMove() {
  TempDir temp("withdraw-move");
  const auto source = temp.path / "source" / "existing.txt";
  const auto target = temp.path / "target";
  WriteFile(source, "source");
  WriteFile(target / "existing.txt", "destination");
  Harness harness(temp.path / "state");
  harness.host_files = {PathText(source)};
  harness.host_directory = PathText(target);
  const auto gesture = harness.viewer->BeginExport("host", 0, .25f, .5f, true);
  harness.host_controller->Poll();
  Expect(harness.viewer->ExportSource("host", gesture) == SourceHit::Files,
         "fixture opened a live export");
  Expect(harness.viewer->FinishExport("host", gesture, PathText(target), true),
         "fixture accepted an explicit move");
  harness.host_allowed = false;
  harness.host_controller->RevokeHosted(harness.b_handler, "viewer");
  harness.host_allowed = true;
  harness.host_controller->SetSupport(harness.b_handler, "viewer", true);
  harness.Pump(20);
  Expect(ReadFile(source) == "source" && ReadFile(target / "existing.txt") == "destination" &&
         FileCount(target) == 1,
         "re-enabling resumed bytes from a revoked gesture or altered a user file");
}

void TestEmptySnapshotSilentUntilFinish() {
  TempDir temp("empty-snapshot");
  const auto destination = temp.path / "destination";
  fs::create_directories(destination);
  Harness harness(temp.path / "state");
  harness.host_files.clear();

  const auto gesture = harness.viewer->BeginExport("host", 0, 0.5f, 0.5f,
                                                   false);
  Expect(gesture != 0, "empty snapshot begin");
  harness.host_controller->Poll();
  harness.Pump(20);
  Expect(harness.viewer_notices.empty(),
         "empty snapshot is silent before an explicit drop");
  Expect(harness.viewer->ExportSource("host", gesture) == SourceHit::NoFiles,
         "empty snapshot reports no live file set");
  Expect(FileCount(destination) == 0, "empty snapshot transfers no bytes");

  Expect(harness.viewer->FinishExport("host", gesture, PathText(destination),
                                      false),
         "explicit empty drop finishes");
  harness.Pump(5);
  Expect(harness.HasNotice(harness.viewer_notices,
                           NoticeCode::kNoHostTarget),
         "explicit empty drop reports no host target");
  Expect(FileCount(destination) == 0, "empty snapshot writes nothing");
}

}  // namespace

int main() {
  TestProtocol();
  TestCommitAndPlacement();
  TestExportCopy();
  TestExportMoveSourceReplacement();
  TestCancel();
  TestWrongSession();
  TestDropSameNameMultiFile();
  TestClipboardPrefetchLimits();
  TestClipboardEagerCopy();
  TestClipboardPasteAfterBlur(false);
  TestClipboardPasteAfterBlur(true);
  TestClipboardPasteAfterBlur(false, true);
  TestClipboardPasteAfterBlur(false, true, 5);
  TestLanDrop();
  TestLanDrop(5);
  TestAppKitPoints();
  TestBatchedDrop(false);
  TestBatchedDrop(true);
  TestFolderDrops();
  TestFolderLimitsAndDenial();
  TestDropFallbackFolders();
  TestDropFailureKeepsSource();
  TestNoBytesBeforeFinish();
  TestMoveTargetFailureRetainsSource();
  TestHostRoleRejectsViewerSessionRequests();
  TestWithdrawLiveHostedMove();
  TestEmptySnapshotSilentUntilFinish();
  if (failures) {
    std::cerr << failures << " shell drag test(s) failed\n";
    return 1;
  }
  std::cout << "shell drag tests passed\n";
  return 0;
}
