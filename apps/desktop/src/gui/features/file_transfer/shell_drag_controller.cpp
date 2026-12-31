#include "gui/features/file_transfer/shell_drag_controller.h"

#include <file_transfer_core.h>
#include <file_transfer_format.h>
#include <stream_names.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <thread>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

#include "gui/features/file_transfer/shell_drag_commit.h"
#include "gui/features/file_transfer/shell_drag_protocol.h"

namespace crossdesk::shell_drag {
namespace {

using Clock = std::chrono::steady_clock;
namespace fs = std::filesystem;

constexpr auto kGestureTimeout = std::chrono::minutes(10);
constexpr auto kCommitWait = std::chrono::seconds(30);
constexpr std::size_t kMaxGestures = 32;
constexpr std::size_t kMaxResolveJobs = 32;
constexpr std::size_t kMaxRoutes = 8192;
constexpr std::size_t kMaxTombstones = 4096;
constexpr std::size_t kMaxTombstoneSessions = 64;

struct HostKey {
  PeerEventHandler* handler = nullptr;
  std::string remote;
  uint32_t id = 0;

  bool operator<(const HostKey& other) const {
    return std::tie(handler, remote, id) <
           std::tie(other.handler, other.remote, other.id);
  }
};

struct SessionKey {
  PeerEventHandler* handler = nullptr;
  std::string remote;
  bool incoming = false;

  bool operator<(const SessionKey& other) const {
    return std::tie(handler, remote, incoming) <
           std::tie(other.handler, other.remote, other.incoming);
  }
};

fs::path PathFromUtf8(const std::string& text) {
#if defined(__cpp_char8_t)
  return fs::path(std::u8string(text.begin(), text.end()));
#else
  return fs::u8path(text);
#endif
}

std::string Utf8(const fs::path& path) {
  const auto text = path.u8string();
  return {text.begin(), text.end()};
}

bool ValidAbsoluteDirectory(const std::string& text, fs::path* path) {
  if (text.empty() || text.find('\0') != std::string::npos) return false;
  auto candidate = PathFromUtf8(text);
  if (!candidate.is_absolute()) return false;
  std::error_code error;
  const auto status = fs::status(candidate, error);
  if (error || !fs::is_directory(status)) return false;
  *path = std::move(candidate);
  return true;
}

bool ValidAbsoluteFilePath(const std::string& text, fs::path* path) {
  if (text.empty() || text.find('\0') != std::string::npos) return false;
  auto candidate = PathFromUtf8(text);
  if (!candidate.is_absolute()) return false;
  *path = std::move(candidate);
  return true;
}

std::string DestinationLabel(const fs::path& path) {
  auto name = Utf8(path.has_filename() ? path.filename() : path.parent_path().filename());
  if (!ValidDestinationName(name)) name.clear();
  return name;
}

bool ReadFileId(const char* data, std::size_t size, uint32_t* id) {
  if (!data || !id || size < sizeof(FileChunkHeader)) return false;
  FileChunkHeader header{};
  std::memcpy(&header, data, sizeof(header));
  if (header.magic != kFileChunkMagic || !header.file_id) return false;
  *id = header.file_id;
  return true;
}

struct SourceFile {
  fs::path path;
  FileFingerprint fingerprint;
  uint32_t id = 0;
  std::string name;
  uint64_t size = 0;
  bool completed = false;
};

// The file stream transports basenames only. Expand each selected directory
// as one bounded batch, retaining the receiver's collision-safe naming. Refuse
// the whole batch on an unsafe entry or limit rather than moving a subset.
const char* SnapshotSources(const std::vector<std::string>& paths,
                            std::vector<SourceFile>& sources) {
  constexpr int kMaxDepth = 16;
  constexpr std::size_t kMaxEntries = 512;
  if (paths.empty()) return "empty";
  if (paths.size() > kMaxFiles) return "too_many_files";
  std::set<fs::path> seen;
  std::size_t visited = 0;
  sources.reserve(paths.size());
  const auto collect = [&](const auto& self, const fs::path& path, int depth) -> const char* {
    if (++visited > kMaxEntries || depth > kMaxDepth) return "folder_too_large";
    std::error_code ec;
    const auto status = fs::symlink_status(path, ec);
    if (ec) return "source_unavailable";
    if (fs::is_directory(status)) {
      fs::directory_iterator it(path, ec), end;
      while (!ec && it != end) {
        if (const auto* error = self(self, it->path(), depth + 1)) return error;
        it.increment(ec);
      }
      return ec ? "folder_unreadable" : nullptr;
    }
    if (!fs::is_regular_file(status)) return "unsupported_source";
    if (sources.size() == kMaxFiles) return "too_many_files";
    if (!seen.insert(path.lexically_normal()).second) return "duplicate_source";
    SourceFile source;
    source.name = Utf8(path.filename());
    if (!ValidFileName(source.name)) return "invalid_file_name";
    if (!CaptureFingerprint(path, &source.fingerprint) || !std::ifstream(path, std::ios::binary))
      return "source_unavailable";
    source.path = path;
    source.size = source.fingerprint.size;
    sources.push_back(std::move(source));
    return nullptr;
  };
  for (const auto& text : paths) {
    fs::path path;
    if (!ValidAbsoluteFilePath(text, &path)) return "invalid_source";
    // A trailing separator makes symlink_status follow a directory symlink.
    if (!path.has_filename()) path = path.parent_path();
    const auto before = sources.size();
    if (const auto* error = collect(collect, path, 0)) return error;
    if (sources.size() == before) return "empty_folder";
  }
  return nullptr;
}

struct Gesture {
  enum class Kind { kViewerExport, kHostExport, kViewerImport, kHostImport };

  Kind kind = Kind::kViewerExport;
  uint32_t id = 0;
  std::string remote;
  PeerEventHandler* handler = nullptr;
  Clock::time_point deadline;
  std::atomic<bool> cancelled{false};
  std::atomic<bool> finished{false};
  std::atomic<bool> accepted{false};
  bool secondary = false;
  std::atomic<bool> move{false};
  std::atomic<bool> failed{false};
  std::string error;

  std::vector<FileEntry> files;
  std::vector<SourceFile> sources;

  // Sender side (host export or viewer import).
  std::unique_ptr<file_transfer::Session> sender;
  std::shared_ptr<file_transfer::LanSend> link;  // Sender worker only.
  std::size_t send_index = 0;
  bool sender_finished = false;
  std::atomic<bool> start_pending{false};
  std::atomic<bool> ready{false};
  std::atomic<bool> commit_requested{false};
  bool commit_move = false;
  bool commit_local_ok = true;
  Clock::time_point commit_deadline;

  // Receiver side (viewer export or host import).
  fs::path staging;
  fs::path destination;
  std::unique_ptr<file_transfer::Session> receiver;
  std::set<uint32_t> pending_receive;
  std::map<uint32_t, fs::path> published;
  std::atomic<bool> prepare_pending{false};
  std::atomic<bool> reply_ok{false};
  bool finish_sent = false;
  std::atomic<bool> reply_sent{false};
  std::atomic<bool> ready_sent{false};
  std::atomic<bool> finalize_pending{false};
  std::atomic<bool> finalize_running{false};
  std::atomic<bool> commit_sent{false};
  std::string remote_destination_name;
  std::atomic<bool> destination_confirmed{false};
  std::atomic<bool> result_pending{false};
  std::atomic<bool> result_sent{false};
};

struct Route {
  PeerEventHandler* handler = nullptr;
  std::string remote;
  uint32_t id = 0;
  std::weak_ptr<Gesture> gesture;
};

struct Tombstones {
  std::set<uint32_t> ids;
  std::deque<uint32_t> order;
};

struct Support {
  PeerEventHandler* handler = nullptr;
  bool supported = false;
};

struct ResolveJob {
  Gesture::Kind kind = Gesture::Kind::kHostExport;
  HostKey key;
  float normalized_x = 0.0f;
  float normalized_y = 0.0f;
  int display = 0;
  bool secondary = false;
  bool move = false;
  std::vector<FileEntry> files;
};

bool IsReceiver(Gesture::Kind kind) {
  return kind == Gesture::Kind::kViewerExport ||
         kind == Gesture::Kind::kHostImport;
}

bool IsSender(Gesture::Kind kind) {
  return kind == Gesture::Kind::kHostExport ||
         kind == Gesture::Kind::kViewerImport;
}

std::vector<uint32_t> GestureFileIds(const Gesture& gesture) {
  std::vector<uint32_t> ids;
  if (!gesture.files.empty()) {
    ids.reserve(gesture.files.size());
    for (const auto& file : gesture.files)
      if (file.id) ids.push_back(file.id);
  } else {
    ids.reserve(gesture.sources.size());
    for (const auto& source : gesture.sources)
      if (source.id) ids.push_back(source.id);
  }
  return ids;
}

}  // namespace

fs::path ResolveDropDirectory(
    const std::string& shell_directory,
    const std::function<std::string(UserFolder)>& user_folder) {
  fs::path destination;
  if (!ValidAbsoluteDirectory(shell_directory, &destination) && user_folder) {
    for (const auto folder : {UserFolder::Desktop, UserFolder::Downloads}) {
      if (ValidAbsoluteDirectory(user_folder(folder), &destination)) break;
    }
  }
  return destination;
}

struct Controller::Impl {
  explicit Impl(Callbacks callbacks, bool start_worker)
      : callbacks(std::move(callbacks)), manual(!start_worker) {
    if (start_worker) worker = std::thread([this] { Run(); });
  }

  ~Impl() { Stop(); }

  void Poll() {
    if (manual) {
      if (!stopping_.load()) Tick();
      return;
    }
    // UI ticks must not create idle worker wakeups. Only nudge the worker
    // while there is immediate work (active sender, pending resolve, deadline
    // action); RTC callbacks already Wake on every state transition.
    bool immediate = false;
    bool has_work = false;
    Clock::time_point next = Clock::time_point::max();
    {
      std::lock_guard lock(mutex);
      WorkStateLocked(&immediate, &has_work, &next);
    }
    (void)has_work;
    (void)next;
    if (immediate) Wake();
  }

  void Wake() {
    wake_generation_.fetch_add(1, std::memory_order_release);
    wake.notify_one();
  }

  void Stop() {
    if (stopping_.exchange(true)) return;
    wake_generation_.fetch_add(1, std::memory_order_release);
    wake.notify_all();
    if (worker.joinable()) worker.join();
    std::vector<std::shared_ptr<Gesture>> gestures;
    {
      std::lock_guard lock(mutex);
      for (auto& [_, gesture] : viewer_exports) gestures.push_back(gesture);
      for (auto& [_, gesture] : viewer_imports) gestures.push_back(gesture);
      for (auto& [_, gesture] : host_exports) gestures.push_back(gesture);
      for (auto& [_, gesture] : host_imports) gestures.push_back(gesture);
      viewer_exports.clear();
      viewer_imports.clear();
      host_exports.clear();
      host_imports.clear();
      outgoing_routes.clear();
      incoming_routes.clear();
      tombstones.clear();
      resolve_jobs.clear();
      support.clear();
    }
    for (const auto& gesture : gestures) CancelSessions(gesture);
    for (const auto& gesture : gestures) RemoveStaging(gesture);
  }

  void SetSupport(PeerEventHandler* handler, const std::string& remote,
                  bool supported) {
    std::vector<std::shared_ptr<Gesture>> cancelled;
    {
      std::lock_guard lock(mutex);
      auto& entry = support[remote];
      if (entry.handler != handler && entry.handler != nullptr) {
        TakeRemoteGestures(remote, entry.handler, &cancelled);
      }
      if (!supported) TakeRemoteGestures(remote, handler, &cancelled);
      entry.handler = handler;
      entry.supported = supported;
    }
    for (const auto& gesture : cancelled) {
      NotifyInterrupted(gesture, NoticeCode::kTransferDenied);
      CancelSessions(gesture);
      RemoveStaging(gesture);
    }
    if (!cancelled.empty()) Wake();
  }

  bool Supported(const std::string& remote) {
    std::lock_guard lock(mutex);
    const auto found = support.find(remote);
    return found != support.end() && found->second.supported;
  }

  bool SupportedBy(PeerEventHandler* handler, const std::string& remote) {
    std::lock_guard lock(mutex);
    const auto found = support.find(remote);
    return found != support.end() && found->second.supported &&
           found->second.handler == handler;
  }

  uint32_t BeginExport(const std::string& remote, int display, float x,
                       float y, bool secondary) {
    if (stopping_.load() || !callbacks.events || !callbacks.authorized) {
      return 0;
    }
    auto handler = callbacks.events(remote);
    if (!handler || !SupportedBy(handler, remote) ||
        !callbacks.authorized(handler, remote) ||
        (callbacks.watch_only && callbacks.watch_only(remote))) {
      return 0;
    }
    if (!std::isfinite(x) || !std::isfinite(y) || x < 0.0f || y < 0.0f ||
        x > 1.0f || y > 1.0f) {
      return 0;
    }
    uint32_t id = 0;
    auto gesture = std::make_shared<Gesture>();
    gesture->kind = Gesture::Kind::kViewerExport;
    gesture->remote = remote;
    gesture->handler = handler;
    gesture->deadline = Clock::now() + kGestureTimeout;
    gesture->move = false;
    gesture->secondary = secondary;
    {
      std::lock_guard lock(mutex);
      if (viewer_exports.size() + viewer_imports.size() + host_exports.size() +
              host_imports.size() >= kMaxGestures) {
        return 0;
      }
      id = AllocateGestureIdLocked();
      gesture->id = id;
      viewer_exports.emplace(id, gesture);
    }
    Message message;
    message.kind = MessageKind::kBegin;
    message.id = id;
    message.display = display;
    message.x = x;
    message.y = y;
    message.secondary = secondary;
    if (!SendControl(handler, remote, message)) {
      EraseGesture(gesture, true, true);
      return 0;
    }
    return id;
  }

  bool FinishExport(const std::string& remote, uint32_t id,
                    const std::string& local_directory, bool move) {
    std::shared_ptr<Gesture> gesture;
    PeerEventHandler* handler = callbacks.events ? callbacks.events(remote) : nullptr;
    {
      std::lock_guard lock(mutex);
      const auto found = viewer_exports.find(id);
      if (found == viewer_exports.end() || found->second->remote != remote ||
          found->second->handler != handler) {
        return false;
      }
      gesture = found->second;
      if (gesture->commit_sent || gesture->finished) return false;
    }
    if (local_directory.empty()) {
      CancelViewerExport(gesture, "cancelled");
      return true;
    }
    if (!callbacks.authorized(handler, remote) || !SupportedBy(handler, remote) ||
        (callbacks.watch_only && callbacks.watch_only(remote))) {
      Notify(gesture, "", "denied", NoticeCode::kTransferDenied, false);
      CancelViewerExport(gesture, "denied");
      return false;
    }
    fs::path destination;
    if (!ValidAbsoluteDirectory(local_directory, &destination)) {
      Notify(gesture, "", "invalid_destination", NoticeCode::kTransferFailed,
             false);
      CancelViewerExport(gesture, "invalid_destination");
      return true;
    }
    bool failed = false;
    std::string failure;
    {
      std::lock_guard lock(mutex);
      if (gesture->cancelled || gesture->commit_sent) return false;
      gesture->finished = true;
      gesture->accepted = true;
      gesture->move = move && gesture->secondary;
      gesture->destination = std::move(destination);
      failed = gesture->failed;
      failure = gesture->error;
    }
    if (failed) {
      if (failure != "empty") {
        Message cancel;
        cancel.kind = MessageKind::kCancel;
        cancel.id = gesture->id;
        SendControl(gesture->handler, gesture->remote, cancel);
      }
      Notify(gesture, "", failure, NoticeCodeFor(failure), false);
      EraseGesture(gesture, true, true);
      return true;
    }
    Message finish;
    finish.kind = MessageKind::kFinish;
    finish.id = gesture->id;
    finish.ok = true;
    finish.move = gesture->move;
    if (!SendControl(gesture->handler, gesture->remote, finish)) {
      Notify(gesture, "", "send_failed", NoticeCode::kTransferFailed, false);
      EraseGesture(gesture, true, true);
      return false;
    }
    {
      std::lock_guard lock(mutex);
      gesture->finish_sent = true;
      if (gesture->reply_ok) gesture->prepare_pending = true;
    }
    Wake();
    return true;
  }

  SourceHit ExportSource(const std::string& remote, uint32_t id) {
    PeerEventHandler* handler =
        callbacks.events ? callbacks.events(remote) : nullptr;
    std::lock_guard lock(mutex);
    const auto found = viewer_exports.find(id);
    if (found == viewer_exports.end() || !handler ||
        found->second->remote != remote || found->second->handler != handler) {
      return SourceHit::NoFiles;
    }
    const auto& gesture = *found->second;
    if (gesture.failed || gesture.cancelled) return SourceHit::NoFiles;
    if (!gesture.reply_ok) return SourceHit::Pending;
    return gesture.files.empty() ? SourceHit::NoFiles : SourceHit::Files;
  }

  bool DropLocalFiles(const std::string& remote,
                      const std::vector<std::string>& paths, int display,
                      float x, float y, bool move) {
    if (stopping_.load() || !callbacks.events || !callbacks.authorized) return false;
    auto handler = callbacks.events(remote);
    if (!handler || !SupportedBy(handler, remote) ||
        !callbacks.authorized(handler, remote) ||
        (callbacks.watch_only && callbacks.watch_only(remote))) {
      StandaloneNotice(remote, NoticeCode::kTransferDenied, "denied");
      return false;
    }
    if (!std::isfinite(x) || !std::isfinite(y) || x < 0.0f || y < 0.0f ||
        x > 1.0f || y > 1.0f) {
      StandaloneNotice(remote, NoticeCode::kNoHostTarget, "point_unavailable");
      return false;
    }

    std::vector<SourceFile> sources;
    if (const auto* error = SnapshotSources(paths, sources)) {
      StandaloneNotice(remote, NoticeCodeFor(error), error);
      return false;
    }
    std::vector<FileEntry> files;
    files.reserve(sources.size());

    auto gesture = std::make_shared<Gesture>();
    gesture->kind = Gesture::Kind::kViewerImport;
    gesture->remote = remote;
    gesture->handler = handler;
    gesture->deadline = Clock::now() + kGestureTimeout;
    gesture->move = move;
    gesture->start_pending = false;
    gesture->sources = std::move(sources);
    uint32_t id = 0;
    bool aborted = false;
    {
      std::unique_lock lock(mutex);
      if (viewer_exports.size() + viewer_imports.size() + host_exports.size() +
              host_imports.size() >= kMaxGestures) {
        lock.unlock();
        StandaloneNotice(remote, NoticeCode::kBusy, "busy");
        return false;
      }
      id = AllocateGestureIdLocked();
      gesture->id = id;
      for (std::size_t index = 0; index < gesture->sources.size(); ++index) {
        const auto file_id = AllocateFileIdLocked(handler, remote, false);
        if (!file_id) {
          aborted = true;
          break;
        }
        auto& source = gesture->sources[index];
        source.id = file_id;
        files.push_back({file_id, source.name, source.size});
      }
      if (!aborted) {
        for (const auto& source : gesture->sources)
          RegisterRouteLocked(gesture, false, source.id);
        gesture->files = std::move(files);
        viewer_imports.emplace(id, gesture);
      }
    }
    if (aborted) {
      Notify(gesture, "", "busy", NoticeCode::kBusy, false);
      EraseGesture(gesture, false, false);
      return false;
    }
    Message message;
    message.kind = MessageKind::kDropBegin;
    message.id = id;
    message.display = display;
    message.x = x;
    message.y = y;
    message.move = move;
    message.files = gesture->files;
    if (!SendControl(handler, remote, message)) {
      Notify(gesture, "", "send_failed", NoticeCode::kTransferFailed, false);
      EraseGesture(gesture, true, false);
      return false;
    }
    return true;
  }

  bool HandleControl(PeerEventHandler* handler, const std::string& remote,
                     const char* data, std::size_t size) {
    if (!LooksLikeShellDrag(data, size)) return false;
    if (stopping_.load()) return true;
    Message message;
    std::string error;
    if (!ParseMessage(data, size, &message, &error)) return true;
    if (!callbacks.authorized || !callbacks.authorized(handler, remote)) return true;
    switch (message.kind) {
      case MessageKind::kBegin: OnBegin(handler, remote, message); break;
      case MessageKind::kBeginReply:
        OnBeginReply(handler, remote, message);
        break;
      case MessageKind::kReady: OnReady(handler, remote, message); break;
      case MessageKind::kFinish: OnFinish(handler, remote, message); break;
      case MessageKind::kCommit: OnCommit(handler, remote, message); break;
      case MessageKind::kCommitReply:
        OnCommitReply(handler, remote, message);
        break;
      case MessageKind::kCancel: OnCancel(handler, remote, message.id); break;
      case MessageKind::kDropBegin:
        OnDropBegin(handler, remote, message);
        break;
      case MessageKind::kDropReply:
        OnDropReply(handler, remote, message);
        break;
      case MessageKind::kDropResult:
        OnDropResult(handler, remote, message);
        break;
      case MessageKind::kDropCancel:
        OnDropCancel(handler, remote, message.id);
        break;
      case MessageKind::kInvalid:
        break;
    }
    return true;
  }

  file_transfer::Deliver LanReceiver(PeerEventHandler* handler, const std::string& remote,
                                      uint32_t token, uint32_t id, uint64_t total) {
    std::lock_guard lock(mutex);
    const auto route = incoming_routes.find({handler, remote, id});
    if (route == incoming_routes.end()) return {};
    auto gesture = route->second.lock();
    if (!gesture || gesture->id != token || !gesture->receiver || gesture->cancelled ||
        !gesture->pending_receive.count(id) ||
        !(gesture->kind == Gesture::Kind::kViewerExport ? gesture->ready_sent : gesture->reply_sent))
      return {};
    const auto file = std::find_if(gesture->files.begin(), gesture->files.end(),
        [id](const FileEntry& entry) { return entry.id == id; });
    if (file == gesture->files.end() || file->size != total) return {};
    return [this, gesture, name = file->name](const char* bytes, size_t size) {
      if (stopping_ || gesture->cancelled || !Active(gesture) ||
          !callbacks.authorized(gesture->handler, gesture->remote)) return false;
      FileChunkView chunk;
      return DecodeFileChunk(bytes, size, &chunk) &&
             (!(chunk.header.flags & 1) || chunk.file_name == name) &&
             gesture->receiver->Receive(bytes, size);
    };
  }

  bool HandleFileData(PeerEventHandler* handler, const std::string& remote,
                      const char* data, std::size_t size) {
    uint32_t id = 0;
    if (!ReadFileId(data, size, &id)) return false;
    std::shared_ptr<Gesture> gesture;
    file_transfer::Session* receiver = nullptr;
    {
      std::lock_guard lock(mutex);
      const auto route = incoming_routes.find(HostKey{handler, remote, id});
      if (route != incoming_routes.end()) {
        gesture = route->second.lock();
        if (!gesture) {
          incoming_routes.erase(route);
          RememberTombstoneLocked(handler, remote, id, true);
        } else {
          receiver = gesture->receiver.get();
        }
      } else {
        return HasTombstoneLocked(handler, remote, id, true);
      }
    }
    if (!receiver || !callbacks.authorized || !callbacks.authorized(handler, remote)) return true;
    try {
      receiver->Receive(data, size);
    } catch (...) {
      // A malformed packet must not escape the transport callback.
    }
    return true;
  }

  bool HandleAck(PeerEventHandler* handler, const std::string& remote,
                 const char* data, std::size_t size) {
    FileTransferAck ack{};
    if (!DecodeFileTransferAck(data, size, &ack) || !ack.file_id) return false;
    std::shared_ptr<Gesture> gesture;
    file_transfer::Session* sender = nullptr;
    {
      std::lock_guard lock(mutex);
      const auto route =
          outgoing_routes.find(HostKey{handler, remote, ack.file_id});
      if (route != outgoing_routes.end()) {
        gesture = route->second.lock();
        if (!gesture) {
          outgoing_routes.erase(route);
          RememberTombstoneLocked(handler, remote, ack.file_id, false);
        } else {
          sender = gesture->sender.get();
        }
      } else {
        return HasTombstoneLocked(handler, remote, ack.file_id, false);
      }
    }
    if (!sender || !callbacks.authorized || !callbacks.authorized(handler, remote)) return true;
    sender->Ack(data, size);
    Wake();
    return true;
  }

  void Disconnect(PeerEventHandler* handler, const std::string& remote) {
    std::vector<std::shared_ptr<Gesture>> cancelled;
    {
      std::lock_guard lock(mutex);
      EraseMatchingLocked(handler, remote, &cancelled);
      resolve_jobs.erase(std::remove_if(resolve_jobs.begin(), resolve_jobs.end(),
          [&](const ResolveJob& job) {
            return job.key.handler == handler &&
                   (remote.empty() || job.key.remote == remote);
          }), resolve_jobs.end());
      for (auto it = support.begin(); it != support.end();) {
        if (it->second.handler == handler &&
            (remote.empty() || it->first == remote)) {
          it = support.erase(it);
        } else {
          ++it;
        }
      }
    }
    for (const auto& gesture : cancelled) {
      NotifyInterrupted(gesture, NoticeCode::kTransferFailed);
      CancelSessions(gesture);
      RemoveStaging(gesture);
    }
    Wake();
  }

  void RevokeHosted(PeerEventHandler* handler, const std::string& remote) {
    // Wait out a publication or trash operation that already started. On
    // return no old gesture can commit, even if the policy is re-enabled.
    std::lock_guard tick(tick_mutex);
    Disconnect(handler, remote);
  }

  void Run() {
    bool lan_progress = false;
    while (!stopping_.load()) {
      bool immediate = false;
      bool has_work = false;
      Clock::time_point next = Clock::time_point::max();
      uint64_t observed = 0;
      {
        std::unique_lock wake_lock(wake_mutex);
        observed = wake_generation_.load(std::memory_order_acquire);
        {
          std::lock_guard lock(mutex);
          WorkStateLocked(&immediate, &has_work, &next);
        }
        if (stopping_.load()) break;
        const auto changed = [this, observed] {
          return stopping_.load() ||
                 wake_generation_.load(std::memory_order_acquire) != observed;
        };
        if (immediate) {
          // TCP already paces successful writes. Still wait for control work
          // or ACKs when there is no more data ready to send.
          if (!lan_progress) wake.wait_for(wake_lock, std::chrono::milliseconds(2), changed);
        } else if (has_work) {
          // A live gesture without sendable work is fed by RTC callbacks and
          // only needs its expiry/commit deadline.
          wake.wait_until(wake_lock, next, changed);
        } else {
          // Fully idle: no timer, no spin.
          wake.wait(wake_lock, changed);
        }
      }
      if (stopping_.load()) break;
      lan_progress = false;
      try {
        lan_progress = Tick();
      } catch (...) {
        // A bad packet or filesystem race must not kill the only worker.
      }
    }
  }

  void WorkStateLocked(bool* immediate, bool* has_work,
                       Clock::time_point* next) {
    const auto now = Clock::now();
    *immediate = !resolve_jobs.empty();
    const auto consider = [next](Clock::time_point deadline) {
      if (deadline != Clock::time_point{} && deadline < *next)
        *next = deadline;
    };
    const auto scan = [&](const auto& gestures) {
      for (const auto& [_, gesture] : gestures) {
        *has_work = true;
        if (gesture->cancelled || gesture->prepare_pending ||
            gesture->start_pending || gesture->finalize_pending ||
            gesture->result_pending ||
            (gesture->commit_requested && gesture->sender_finished)) {
          *immediate = true;
        }
        if (gesture->sender && !gesture->sender_finished) *immediate = true;
        if (gesture->receiver && !gesture->pending_receive.empty() &&
            (gesture->kind == Gesture::Kind::kHostImport ||
             gesture->ready_sent)) {
          // Only a receiver that may already be fed by the peer needs its
          // timeout/retransmit pump; a prepared-but-not-finished drag is idle.
          consider(now + std::chrono::seconds(1));
        }
        if (gesture->kind == Gesture::Kind::kViewerExport &&
            gesture->finished && gesture->accepted && gesture->reply_ok &&
            gesture->receiver && !gesture->ready_sent) {
          *immediate = true;
        }
        consider(gesture->deadline);
        if (gesture->commit_sent || gesture->commit_requested)
          consider(gesture->commit_deadline);
      }
    };
    scan(viewer_exports);
    scan(viewer_imports);
    scan(host_exports);
    scan(host_imports);
    if (*has_work && !*immediate && *next == Clock::time_point::max())
      *next = Clock::now() + std::chrono::seconds(1);
  }

  bool Tick() {
    std::lock_guard tick(tick_mutex);
    if (stopping_.load()) return false;
    bool lan_progress = false;
    ResolveJob job;
    bool has_job = false;
    std::vector<std::shared_ptr<Gesture>> gestures;
    {
      std::lock_guard lock(mutex);
      if (!resolve_jobs.empty()) {
        job = std::move(resolve_jobs.front());
        resolve_jobs.pop_front();
        has_job = true;
      }
      for (const auto& [_, gesture] : viewer_exports) gestures.push_back(gesture);
      for (const auto& [_, gesture] : viewer_imports) gestures.push_back(gesture);
      for (const auto& [_, gesture] : host_exports) gestures.push_back(gesture);
      for (const auto& [_, gesture] : host_imports) gestures.push_back(gesture);
    }
    if (has_job) Resolve(job);
    for (const auto& gesture : gestures) {
      if (!callbacks.authorized || !callbacks.authorized(gesture->handler, gesture->remote)) {
        if (Active(gesture)) NotifyInterrupted(gesture, NoticeCode::kTransferDenied);
        EraseGesture(gesture, true, true);
        continue;
      }
      if (!Active(gesture) || gesture->cancelled) continue;
      if (gesture->prepare_pending) PrepareViewerExport(gesture);
      if (!Active(gesture) || gesture->cancelled) continue;
      if (gesture->kind == Gesture::Kind::kViewerExport) MaybeSendReady(gesture);
      if (!Active(gesture) || gesture->cancelled) continue;
      if (gesture->start_pending && !gesture->sender) StartSender(gesture);
      if (!Active(gesture) || gesture->cancelled) continue;
      lan_progress |= Pump(gesture);
      CheckSender(gesture);
      if (gesture->kind == Gesture::Kind::kViewerImport && gesture->sender_finished &&
          gesture->destination_confirmed && !gesture->failed && Active(gesture)) {
        FinishViewerImport(gesture);
        continue;
      }
      if (!Active(gesture) || gesture->cancelled) continue;
      if (gesture->finalize_pending) FinalizeViewerExport(gesture);
      if (!Active(gesture) || gesture->cancelled) continue;
      if (gesture->result_pending) FinishHostImport(gesture);
      if (gesture->kind == Gesture::Kind::kHostExport &&
          gesture->commit_requested && !gesture->cancelled) {
        TryCommitHostExport(gesture);
      }
    }
    Expire();
    return lan_progress;
  }
  // ---- host-side control handlers ----------------------------------------

  void OnBegin(PeerEventHandler* handler, const std::string& remote,
               const Message& message) {
    if (callbacks.is_viewer_session && callbacks.is_viewer_session(remote)) return;
    if (!callbacks.host_shell_allowed || !callbacks.host_shell_allowed() ||
        !SupportedBy(handler, remote)) {
      ReplyUnsupported(handler, remote, message.id, "denied");
      return;
    }
    HostKey key{handler, remote, message.id};
    auto gesture = std::make_shared<Gesture>();
    gesture->kind = Gesture::Kind::kHostExport;
    gesture->id = message.id;
    gesture->remote = remote;
    gesture->secondary = message.secondary;
    gesture->handler = handler;
    gesture->deadline = Clock::now() + kGestureTimeout;
    bool busy = false;
    {
      std::lock_guard lock(mutex);
      if (host_exports.count(key) || host_imports.count(key) ||
          host_exports.size() + host_imports.size() +
                  viewer_exports.size() + viewer_imports.size() >=
              kMaxGestures ||
          resolve_jobs.size() >= kMaxResolveJobs) {
        busy = true;
      } else {
        host_exports.emplace(key, gesture);
        ResolveJob job;
        job.kind = Gesture::Kind::kHostExport;
        job.key = key;
        job.normalized_x = static_cast<float>(message.x);
        job.normalized_y = static_cast<float>(message.y);
        job.display = message.display;
        job.secondary = message.secondary;
        resolve_jobs.push_back(std::move(job));
      }
    }
    if (busy) {
      ReplyUnsupported(handler, remote, message.id, "busy");
      return;
    }
    Wake();
  }

  void OnReady(PeerEventHandler* handler, const std::string& remote,
               const Message& message) {
    std::shared_ptr<Gesture> gesture;
    {
      std::lock_guard lock(mutex);
      const auto found = host_exports.find(HostKey{handler, remote, message.id});
      if (found == host_exports.end() || found->second->handler != handler ||
          found->second->cancelled || found->second->ready ||
          !found->second->reply_sent || !found->second->finished ||
          !found->second->accepted) {
        return;
      }
      gesture = found->second;
      gesture->ready = true;
      gesture->start_pending = true;
    }
    Wake();
  }

  void OnFinish(PeerEventHandler* handler, const std::string& remote,
                const Message& message) {
    std::shared_ptr<Gesture> gesture;
    {
      std::lock_guard lock(mutex);
      const auto found = host_exports.find(HostKey{handler, remote, message.id});
      if (found == host_exports.end() || found->second->handler != handler)
        return;
      gesture = found->second;
      gesture->finished = true;
      gesture->accepted = message.ok;
      gesture->move = message.move && gesture->secondary;
    }
    if (!message.ok) {
      CancelHostExport(gesture, "cancelled");
    } else {
      Wake();
    }
  }

  void OnCommit(PeerEventHandler* handler, const std::string& remote,
                const Message& message) {
    std::shared_ptr<Gesture> gesture;
    {
      std::lock_guard lock(mutex);
      const auto found = host_exports.find(HostKey{handler, remote, message.id});
      if (found == host_exports.end() || found->second->handler != handler)
        return;
      gesture = found->second;
      if (!gesture->finished || !gesture->accepted || gesture->commit_requested)
        return;
      gesture->commit_requested = true;
      gesture->commit_move = message.move && gesture->move && gesture->secondary;
      gesture->commit_local_ok = message.ok;
      gesture->commit_deadline = Clock::now() + kCommitWait;
    }
    if (!message.ok) {
      Message reply;
      reply.kind = MessageKind::kCommitReply;
      reply.id = message.id;
      reply.ok = false;
      reply.retained = true;
      reply.error = message.error.empty() ? "local_finalize_failed"
                                          : message.error;
      SendControl(gesture->handler, gesture->remote, reply);
      Notify(gesture, "", "Destination finalization failed; original retained",
             NoticeCode::kHostSourceRetained, true);
      EraseGesture(gesture, true, false);
      return;
    }
    // Filesystem verification and any trash operation stay on the worker.
    Wake();
  }

  void OnCommitReply(PeerEventHandler* handler, const std::string& remote,
                     const Message& message) {
    std::shared_ptr<Gesture> gesture;
    {
      std::lock_guard lock(mutex);
      const auto found = viewer_exports.find(message.id);
      if (found == viewer_exports.end() ||
          found->second->handler != handler ||
          found->second->remote != remote) {
        return;
      }
      gesture = found->second;
    }
    if (message.retained || !message.ok) {
      Notify(gesture, "", message.error.empty() ? "Source retained"
                                                : message.error,
             NoticeCode::kHostSourceRetained, true);
    }
    EraseGesture(gesture, true, false);
  }

  void OnCancel(PeerEventHandler* handler, const std::string& remote,
                uint32_t id) {
    std::shared_ptr<Gesture> host_gesture;
    std::shared_ptr<Gesture> viewer_gesture;
    {
      std::lock_guard lock(mutex);
      const auto found = host_exports.find(HostKey{handler, remote, id});
      if (found != host_exports.end() && found->second->handler == handler)
        host_gesture = found->second;
      const auto viewer = viewer_exports.find(id);
      if (viewer != viewer_exports.end() &&
          viewer->second->handler == handler &&
          viewer->second->remote == remote) {
        viewer_gesture = viewer->second;
      }
    }
    if (host_gesture) CancelHostExport(host_gesture, "cancelled");
    if (viewer_gesture) {
      NotifyInterrupted(viewer_gesture, NoticeCode::kTransferFailed);
      EraseGesture(viewer_gesture, true, true);
    }
  }

  void OnDropBegin(PeerEventHandler* handler, const std::string& remote,
                   const Message& message) {
    if (callbacks.is_viewer_session && callbacks.is_viewer_session(remote)) return;
    if (!callbacks.host_shell_allowed || !callbacks.host_shell_allowed() ||
        !SupportedBy(handler, remote)) {
      ReplyDropUnsupported(handler, remote, message.id, "denied");
      return;
    }
    HostKey key{handler, remote, message.id};
    auto gesture = std::make_shared<Gesture>();
    gesture->kind = Gesture::Kind::kHostImport;
    gesture->id = message.id;
    gesture->remote = remote;
    gesture->handler = handler;
    gesture->deadline = Clock::now() + kGestureTimeout;
    gesture->files = message.files;
    gesture->move = message.move;
    for (const auto& file : gesture->files) gesture->pending_receive.insert(file.id);
    std::string reject;
    {
      std::lock_guard lock(mutex);
      if (host_exports.count(key) || host_imports.count(key) ||
          host_exports.size() + host_imports.size() +
                  viewer_exports.size() + viewer_imports.size() >=
              kMaxGestures ||
          resolve_jobs.size() >= kMaxResolveJobs) {
        reject = "busy";
      } else {
        for (const auto& file : gesture->files) {
          if (incoming_routes.count(HostKey{handler, remote, file.id}) ||
              HasTombstoneLocked(handler, remote, file.id, true)) {
            reject = "duplicate_file_id";
            break;
          }
        }
      }
      if (!reject.empty()) {
        // The reply is sent after releasing the state lock.
      } else {
        host_imports.emplace(key, gesture);
        ResolveJob job;
        job.kind = Gesture::Kind::kHostImport;
        job.key = key;
        job.normalized_x = static_cast<float>(message.x);
        job.normalized_y = static_cast<float>(message.y);
        job.display = message.display;
        job.move = message.move;
        job.files = message.files;
        resolve_jobs.push_back(std::move(job));
      }
    }
    if (!reject.empty()) {
      ReplyDropUnsupported(handler, remote, message.id, reject);
      return;
    }
    Wake();
  }

  void OnDropReply(PeerEventHandler* handler, const std::string& remote,
                   const Message& message) {
    std::shared_ptr<Gesture> gesture;
    {
      std::lock_guard lock(mutex);
      const auto found = viewer_imports.find(message.id);
      if (found == viewer_imports.end() ||
          found->second->handler != handler ||
          found->second->remote != remote ||
          found->second->reply_ok) {
        return;
      }
      gesture = found->second;
      if (!message.ok) {
        gesture->failed = true;
        gesture->error = message.error.empty() ? "drop_rejected" : message.error;
      } else {
        gesture->reply_ok = true;
        gesture->start_pending = true;
      }
    }
    if (!message.ok) {
      std::string failure;
      {
        std::lock_guard lock(mutex);
        failure = gesture->error;
      }
      Notify(gesture, "", failure, NoticeCodeFor(failure), false);
      EraseGesture(gesture, true, false);
      return;
    }
    Wake();
  }

  void OnDropResult(PeerEventHandler* handler, const std::string& remote,
                    const Message& message) {
    std::shared_ptr<Gesture> gesture;
    {
      std::lock_guard lock(mutex);
      const auto found = viewer_imports.find(message.id);
      if (found == viewer_imports.end() ||
          found->second->handler != handler ||
          found->second->remote != remote) {
        return;
      }
      gesture = found->second;
      if (gesture->destination_confirmed || !gesture->reply_ok) return;
      if (message.ok) gesture->remote_destination_name = message.destination_name;
      gesture->destination_confirmed = message.ok;
      if (!message.ok) {
        gesture->failed = true;
        gesture->error = message.error.empty() ? "receive_failed" : message.error;
      }
    }
    if (!message.ok) {
      std::string failure;
      {
        std::lock_guard lock(mutex);
        failure = gesture->error;
      }
      CancelSessions(gesture);
      Notify(gesture, "", failure, NoticeCode::kTransferFailed, false);
      EraseGesture(gesture, true, false);
    } else {
      Wake();
    }
  }

  void OnDropCancel(PeerEventHandler* handler, const std::string& remote,
                    uint32_t id) {
    std::shared_ptr<Gesture> host_gesture;
    std::shared_ptr<Gesture> viewer_gesture;
    {
      std::lock_guard lock(mutex);
      const auto found = host_imports.find(HostKey{handler, remote, id});
      if (found != host_imports.end() && found->second->handler == handler)
        host_gesture = found->second;
      const auto viewer = viewer_imports.find(id);
      if (viewer != viewer_imports.end() &&
          viewer->second->handler == handler &&
          viewer->second->remote == remote) {
        viewer_gesture = viewer->second;
      }
    }
    if (host_gesture) EraseGesture(host_gesture, true, true);
    if (viewer_gesture) {
      NotifyInterrupted(viewer_gesture, NoticeCode::kTransferFailed);
      EraseGesture(viewer_gesture, true, false);
    }
  }

  // ---- resolve worker -----------------------------------------------------

  void Resolve(const ResolveJob& job) {
    std::shared_ptr<Gesture> gesture;
    {
      std::lock_guard lock(mutex);
      if (job.kind == Gesture::Kind::kHostExport) {
        const auto found = host_exports.find(job.key);
        if (found != host_exports.end()) gesture = found->second;
      } else {
        const auto found = host_imports.find(job.key);
        if (found != host_imports.end()) gesture = found->second;
      }
    }
    if (!gesture || gesture->cancelled) return;
    if (!Active(gesture) || !callbacks.authorized ||
        !callbacks.authorized(gesture->handler, gesture->remote)) return;
    if (job.kind == Gesture::Kind::kHostExport)
      ResolveHostExport(gesture, job);
    else
      ResolveHostImport(gesture, job);
  }

  void ResolveHostExport(const std::shared_ptr<Gesture>& gesture,
                         const ResolveJob& job) {
    if (!callbacks.files_at || !callbacks.host_shell_allowed ||
        !callbacks.host_shell_allowed()) {
      ReplyUnsupported(gesture->handler, gesture->remote, gesture->id,
                       "unsupported");
      EraseGesture(gesture, true, false);
      return;
    }
    Point point;
    if (!callbacks.map_point ||
        !callbacks.map_point(gesture->remote, job.display, job.normalized_x,
                             job.normalized_y, &point)) {
      ReplyUnsupported(gesture->handler, gesture->remote, gesture->id,
                       "point_unavailable");
      EraseGesture(gesture, true, false);
      return;
    }
    std::vector<SourceFile> sources;
    if (const auto* error = SnapshotSources(callbacks.files_at(point), sources)) {
      ReplyUnsupported(gesture->handler, gesture->remote, gesture->id, error);
      EraseGesture(gesture, true, false);
      return;
    }
    Message reply;
    reply.kind = MessageKind::kBeginReply;
    reply.id = gesture->id;
    reply.ok = true;
    bool aborted = false;
    {
      std::lock_guard lock(mutex);
      if (!ActiveLocked(gesture) || gesture->cancelled) return;
      reply.files.reserve(sources.size());
      for (auto& source : sources) {
        source.id = AllocateFileIdLocked(gesture->handler, gesture->remote, false);
        if (!source.id) {
          aborted = true;
          break;
        }
        reply.files.push_back({source.id, source.name, source.size});
      }
      if (!aborted) {
        for (const auto& source : sources) RegisterRouteLocked(gesture, false, source.id);
        gesture->sources = std::move(sources);
        gesture->files = reply.files;
        gesture->reply_sent = true;
      }
    }
    if (aborted) {
      ReplyUnsupported(gesture->handler, gesture->remote, gesture->id, "busy");
      EraseGesture(gesture, true, false);
      return;
    }
    if (!SendControl(gesture->handler, gesture->remote, reply)) {
      EraseGesture(gesture, true, false);
    }
  }

  void ResolveHostImport(const std::shared_ptr<Gesture>& gesture,
                         const ResolveJob& job) {
    Point point;
    if (!callbacks.map_point ||
        !callbacks.map_point(gesture->remote, job.display, job.normalized_x,
                             job.normalized_y, &point)) {
      ReplyDropUnsupported(gesture->handler, gesture->remote, gesture->id,
                           "point_unavailable");
      EraseGesture(gesture, true, false);
      return;
    }
    // Mapping also verifies that this session may address the selected
    // interactive display. Only a shell hit-test miss may use a fallback.
    if (!callbacks.host_shell_allowed || !callbacks.host_shell_allowed()) {
      ReplyDropUnsupported(gesture->handler, gesture->remote, gesture->id,
                           "unsupported");
      EraseGesture(gesture, true, false);
      return;
    }
    const auto destination = ResolveDropDirectory(
        callbacks.directory_at ? callbacks.directory_at(point) : std::string{},
        callbacks.user_folder);
    // Finder/UIA can block while the host locks or revokes this session.
    if (destination.empty() || !callbacks.host_shell_allowed() ||
        !callbacks.authorized(gesture->handler, gesture->remote)) {
      ReplyDropUnsupported(gesture->handler, gesture->remote, gesture->id,
                           "directory_unavailable");
      EraseGesture(gesture, true, false);
      return;
    }
    fs::path staging;
    if (!CreateStagingDirectory(gesture->id, &staging)) {
      ReplyDropUnsupported(gesture->handler, gesture->remote, gesture->id,
                           "staging_unavailable");
      EraseGesture(gesture, true, false);
      return;
    }
    auto receiver = MakeReceiver(gesture);
    if (!receiver) {
      RemoveDirectory(staging);
      ReplyDropUnsupported(gesture->handler, gesture->remote, gesture->id,
                           "busy");
      EraseGesture(gesture, true, false);
      return;
    }
    receiver->SetDirectory(staging);
    std::vector<uint32_t> ids;
    for (const auto& file : gesture->files) ids.push_back(file.id);
    for (const auto id : ids) {
      if (!receiver->ReserveDirectory(id, staging)) {
        receiver->Cancel();
        RemoveDirectory(staging);
        ReplyDropUnsupported(gesture->handler, gesture->remote, gesture->id,
                             "destination_unavailable");
        EraseGesture(gesture, true, false);
        return;
      }
    }
    bool aborted = false;
    bool inactive = false;
    {
      std::lock_guard lock(mutex);
      if (!ActiveLocked(gesture) || gesture->cancelled) {
        inactive = true;
      } else {
        gesture->receiver = std::move(receiver);
        gesture->staging = staging;
        gesture->destination = destination;
        gesture->pending_receive.clear();
      }
    }
    if (inactive) {
      receiver->Cancel();
      RemoveDirectory(staging);
      return;
    }
    {
      std::lock_guard lock(mutex);
      if (!ActiveLocked(gesture) || gesture->cancelled) {
        aborted = true;
      }
      if (!aborted) {
        for (const auto id : ids) {
          if (incoming_routes.count(
                  HostKey{gesture->handler, gesture->remote, id})) {
            aborted = true;
            break;
          }
          gesture->pending_receive.insert(id);
          RegisterRouteLocked(gesture, true, id);
        }
        if (!aborted) gesture->reply_sent = true;
      }
    }
    if (aborted) {
      ReplyDropUnsupported(gesture->handler, gesture->remote, gesture->id,
                           "busy");
      EraseGesture(gesture, true, true);
      return;
    }
    Message reply;
    reply.kind = MessageKind::kDropReply;
    reply.id = gesture->id;
    reply.ok = true;
    if (!SendControl(gesture->handler, gesture->remote, reply)) {
      Notify(gesture, "", "send_failed", NoticeCode::kTransferFailed, false);
      EraseGesture(gesture, true, true);
    } else {
      NotifyTransfer(gesture, NoticeCode::kTransferStarted, DestinationLabel(destination));
    }
  }

  // ---- viewer-side reply handling ----------------------------------------

  void OnBeginReply(PeerEventHandler* handler, const std::string& remote,
                    const Message& message) {
    std::shared_ptr<Gesture> gesture;
    {
      std::lock_guard lock(mutex);
      const auto found = viewer_exports.find(message.id);
      if (found == viewer_exports.end() ||
          found->second->handler != handler ||
          found->second->remote != remote) {
        return;
      }
      gesture = found->second;
      if (gesture->reply_ok || gesture->failed || gesture->cancelled || gesture->commit_sent)
        return;
      if (!message.ok) {
        gesture->failed = true;
        gesture->error =
            message.error.empty() ? "begin_rejected" : message.error;
      } else {
        for (const auto& file : message.files) {
          if (incoming_routes.count(
                  HostKey{handler, remote, file.id}) ||
              HasTombstoneLocked(handler, remote, file.id, true)) {
            gesture->failed = true;
            gesture->error = "duplicate_file_id";
            break;
          }
        }
        if (!gesture->failed) {
          gesture->files = message.files;
          gesture->reply_ok = true;
          gesture->prepare_pending = gesture->finish_sent;
        }
      }
    }
    bool failed = false;
    bool explicit_finish = false;
    std::string failure;
    if (gesture->failed) {
      std::lock_guard lock(mutex);
      failed = true;
      failure = gesture->error;
      explicit_finish = gesture->finished && gesture->accepted;
    }
    if (failed) {
      if (failure != "empty") {
        // The host may still hold a gesture for a malformed/duplicate reply.
        Message cancel;
        cancel.kind = MessageKind::kCancel;
        cancel.id = gesture->id;
        SendControl(gesture->handler, gesture->remote, cancel);
      }
      if (explicit_finish) {
        // Only an explicit outside drop turns an empty/failed snapshot into a
        // user-visible no-target notice. Ordinary intra-view gestures stay
        // silent until the pointer is released.
        Notify(gesture, "", failure, NoticeCodeFor(failure), false);
        EraseGesture(gesture, true, true);
      }
      return;
    }
    Wake();
  }

  void PrepareViewerExport(const std::shared_ptr<Gesture>& gesture) {
    fs::path staging;
    {
      std::lock_guard lock(mutex);
      if (!ActiveLocked(gesture) || gesture->cancelled || !gesture->reply_ok ||
          gesture->ready_sent) {
        return;
      }
      if (gesture->finished && !gesture->accepted) return;
    }
    if (!CreateStagingDirectory(gesture->id, &staging)) {
      FailViewerExport(gesture, "staging_unavailable");
      return;
    }
    auto receiver = MakeReceiver(gesture);
    if (!receiver) {
      RemoveDirectory(staging);
      FailViewerExport(gesture, "receiver_unavailable");
      return;
    }
    receiver->SetDirectory(staging);
    for (const auto& file : gesture->files) {
      if (!receiver->ReserveDirectory(file.id, staging)) {
        receiver->Cancel();
        RemoveDirectory(staging);
        FailViewerExport(gesture, "reservation_failed");
        return;
      }
    }
    bool aborted = false;
    {
      std::lock_guard lock(mutex);
      if (!ActiveLocked(gesture) || gesture->cancelled ||
          (gesture->finished && !gesture->accepted)) {
        aborted = true;
      } else {
        gesture->staging = staging;
        gesture->receiver = std::move(receiver);
        gesture->pending_receive.clear();
        for (const auto& file : gesture->files) {
          if (incoming_routes.count(
                  HostKey{gesture->handler, gesture->remote, file.id})) {
            aborted = true;
            break;
          }
          gesture->pending_receive.insert(file.id);
          RegisterRouteLocked(gesture, true, file.id);
        }
        if (!aborted) gesture->prepare_pending = false;
      }
    }
    if (aborted) {
      RemoveDirectory(staging);
      if (gesture->finished && !gesture->accepted) {
        EraseGesture(gesture, true, true);
        return;
      }
      Message cancel;
      cancel.kind = MessageKind::kCancel;
      cancel.id = gesture->id;
      SendControl(gesture->handler, gesture->remote, cancel);
      Notify(gesture, "", "route_conflict", NoticeCode::kTransferFailed, false);
      EraseGesture(gesture, true, true);
    }
  }

  void MaybeSendReady(const std::shared_ptr<Gesture>& gesture) {
    bool send = false;
    {
      std::lock_guard lock(mutex);
      if (ActiveLocked(gesture) && !gesture->cancelled && gesture->reply_ok &&
          gesture->receiver && gesture->finished && gesture->accepted &&
          !gesture->ready_sent) {
        gesture->ready_sent = true;
        send = true;
      }
    }
    if (!send) return;
    NotifyTransfer(gesture, NoticeCode::kTransferStarted, DestinationLabel(gesture->destination));
    Message ready;
    ready.kind = MessageKind::kReady;
    ready.id = gesture->id;
    if (!SendControl(gesture->handler, gesture->remote, ready)) {
      // No file bytes have been sent yet. A failed handshake cannot be
      // finalized by the receiver, so cancel instead of waiting for expiry.
      Notify(gesture, "", "send_failed", NoticeCode::kTransferFailed, false);
      CancelViewerExport(gesture, "send_failed");
    }
  }

  // ---- receive progress ---------------------------------------------------

  void OnReceiveProgress(const std::shared_ptr<Gesture>& gesture,
                         const file_transfer::ReceiveState& state) {
    if (!gesture) return;
    {
      std::lock_guard lock(mutex);
      if (gesture->cancelled) return;
      if (state.status == file_transfer::ReceiveStatus::Completed) {
        if (!gesture->pending_receive.erase(state.id)) return;
        fs::path path;
        if (!state.path.empty() &&
            ValidAbsoluteFilePath(state.path, &path)) {
          gesture->published[state.id] = std::move(path);
        } else {
          gesture->failed = true;
          gesture->error = "publish_failed";
        }
        if (gesture->pending_receive.empty()) {
          if (gesture->kind == Gesture::Kind::kViewerExport)
            gesture->finalize_pending = true;
          else
            gesture->result_pending = true;
        }
      } else if (state.status == file_transfer::ReceiveStatus::Failed ||
                 state.status == file_transfer::ReceiveStatus::Cancelled) {
        if (!gesture->pending_receive.erase(state.id)) return;
        gesture->failed = true;
        gesture->error = state.status == file_transfer::ReceiveStatus::Failed
                             ? "receive_failed"
                             : "receive_cancelled";
        if (gesture->pending_receive.empty() ||
            state.status == file_transfer::ReceiveStatus::Cancelled) {
          if (gesture->kind == Gesture::Kind::kViewerExport)
            gesture->finalize_pending = true;
          else
            gesture->result_pending = true;
        }
      }
    }
    Wake();
  }

  std::unique_ptr<file_transfer::Session> MakeReceiver(
      const std::shared_ptr<Gesture>& gesture) {
    if (!gesture || !callbacks.send_file) return nullptr;
    const auto handler = gesture->handler;
    const auto remote = gesture->remote;
    std::weak_ptr<Gesture> weak = gesture;
    auto send = [this, handler, remote](const char* label, const char* data,
                                        std::size_t size) {
      if (stopping_.load() || !callbacks.send_file) return -1;
      return callbacks.send_file(handler, remote, label, data, size);
    };
    auto progress = [this, weak](const file_transfer::ReceiveState& state) {
      if (auto gesture = weak.lock()) OnReceiveProgress(gesture, state);
    };
    return std::make_unique<file_transfer::Session>(
        std::move(send), file_transfer::Session::Progress{},
        file_transfer::Options{}, std::move(progress));
  }

  // ---- sender pump --------------------------------------------------------

  void StartSender(const std::shared_ptr<Gesture>& gesture) {
    std::unique_ptr<file_transfer::Session> session;
    {
      std::lock_guard lock(mutex);
      if (!ActiveLocked(gesture) || gesture->cancelled || gesture->sender ||
          gesture->sources.empty()) {
        return;
      }
      const auto handler = gesture->handler;
      const auto remote = gesture->remote;
      session = std::make_unique<file_transfer::Session>(
          [this, handler, remote, weak = std::weak_ptr<Gesture>(gesture)](const char*, const char* data,
                                  std::size_t size) {
            if (stopping_.load() || !callbacks.send_file) return -1;
            const auto current = weak.lock();
            if (!current || current->cancelled) return -1;
            if (current->link && current->link->Write(data, size)) return 0;
            return callbacks.send_file(handler, remote, kFileStream, data,
                                       size);
          },
          file_transfer::Session::Progress{});
      gesture->sender = std::move(session);
      gesture->start_pending = false;
    }
    NotifyTransfer(gesture, NoticeCode::kTransferStarted, {});
    StartNext(gesture);
  }

  void StartNext(const std::shared_ptr<Gesture>& gesture) {
    std::size_t index = 0;
    SourceFile source;
    file_transfer::Session* sender = nullptr;
    {
      std::lock_guard lock(mutex);
      if (!ActiveLocked(gesture) || gesture->cancelled || !gesture->sender) return;
      index = gesture->send_index;
      if (index >= gesture->sources.size()) return;
      source = gesture->sources[index];
      sender = gesture->sender.get();
    }
    if (!FingerprintMatches(source.path, source.fingerprint)) {
      FailSender(gesture, "source_changed");
      return;
    }
    if (callbacks.pacer) sender->SetPacer(callbacks.pacer(gesture->handler, gesture->remote));
    if (!sender->Start(source.path, source.name, Clock::now(), source.id)) {
      FailSender(gesture, "open_failed");
    } else if (callbacks.open_lan && source.size >= file_transfer::LanFileStream::kMinBytes &&
               source.name.size() <= file_transfer::LanFileStream::kMaxNameBytes) {
      gesture->link = callbacks.open_lan(gesture->handler, gesture->remote,
                                         sender->Snapshot(), gesture->id);
    }
  }

  bool Pump(const std::shared_ptr<Gesture>& gesture) {
    file_transfer::Session* sender = nullptr;
    file_transfer::Session* receiver = nullptr;
    {
      std::lock_guard lock(mutex);
      sender = gesture->sender.get();
      receiver = gesture->receiver.get();
      if (gesture->cancelled) return false;
    }
    // One chunk per 2 ms tick caps a drop at ~31 MiB/s even on a fast LAN.
    // Yield after 512 KiB so other gestures and pending control work run.
    bool lan_progress = false;
    if (sender) {
      for (int i = 0; i < 8; ++i) {
        if (stopping_.load() || gesture->cancelled || !Active(gesture) ||
            !callbacks.authorized(gesture->handler, gesture->remote)) break;
        if (!(gesture->link ? gesture->link->Pump(*sender, send_packet, false)
                            : sender->PumpWithBuffer(send_packet))) break;
        lan_progress |= gesture->link && gesture->link->Active();
      }
    }
    if (receiver) receiver->Pump();
    return lan_progress;
  }

  void CheckSender(const std::shared_ptr<Gesture>& gesture) {
    if (!IsSender(gesture->kind) || gesture->sender_finished) return;
    file_transfer::Session* sender = nullptr;
    std::size_t index = 0;
    {
      std::lock_guard lock(mutex);
      if (!ActiveLocked(gesture) || gesture->cancelled || !gesture->sender) return;
      sender = gesture->sender.get();
      index = gesture->send_index;
    }
    const auto snapshot = sender->Snapshot();
    if (snapshot.status == file_transfer::Status::Sending ||
        snapshot.status == file_transfer::Status::Idle) {
      return;
    }
    gesture->link.reset();
    if (snapshot.status != file_transfer::Status::Completed) {
      FailSender(gesture, "transfer_failed");
      return;
    }
    bool start_next = false;
    bool all_done = false;
    {
      std::lock_guard lock(mutex);
      if (!ActiveLocked(gesture) || gesture->cancelled || gesture->sender_finished)
        return;
      if (index < gesture->sources.size())
        gesture->sources[index].completed = true;
      ++gesture->send_index;
      if (gesture->send_index < gesture->sources.size())
        start_next = true;
      else {
        gesture->sender_finished = true;
        all_done = true;
      }
    }
    if (start_next) {
      StartNext(gesture);
    } else if (all_done) {
      OnAllSent(gesture);
    }
  }

  void OnAllSent(const std::shared_ptr<Gesture>& gesture) {
    if (gesture->kind == Gesture::Kind::kHostExport && gesture->commit_requested)
      TryCommitHostExport(gesture);
    Wake();
  }

  void FailSender(const std::shared_ptr<Gesture>& gesture,
                  const std::string& error) {
    {
      std::lock_guard lock(mutex);
      if (gesture->cancelled || gesture->failed) return;
      gesture->failed = true;
      gesture->error = error;
    }
    CancelSender(gesture);
    if (gesture->kind == Gesture::Kind::kViewerImport) {
      Message cancel;
      cancel.kind = MessageKind::kDropCancel;
      cancel.id = gesture->id;
      SendControl(gesture->handler, gesture->remote, cancel);
      Notify(gesture, "", error, NoticeCode::kTransferFailed, false);
      EraseGesture(gesture, true, false);
      return;
    }
    Message cancel;
    cancel.kind = MessageKind::kCancel;
    cancel.id = gesture->id;
    SendControl(gesture->handler, gesture->remote, cancel);
    Notify(gesture, "", error, NoticeCode::kTransferFailed, false);
    EraseGesture(gesture, true, false);
  }

  void FinishViewerImport(const std::shared_ptr<Gesture>& gesture) {
    std::vector<fs::path> retained;
    std::string reason;
    if (gesture->move) {
      for (const auto& source : gesture->sources) {
        if (gesture->cancelled || !Active(gesture)) return;
        const auto result = CommitSource(
            source.path, source.fingerprint,
            callbacks.trash_root ? callbacks.trash_root() : fs::path{});
        if (result != SourceCommit::kRelinquished) {
          retained.push_back(source.path);
          reason = SourceCommitName(result);
        }
      }
    }
    NotifyTransfer(gesture, NoticeCode::kTransferCompleted, gesture->remote_destination_name);
    for (const auto& path : retained)
      Notify(gesture, Utf8(path.filename()), reason,
             NoticeCode::kLocalSourceRetained, true);
    EraseGesture(gesture, true, false);
  }

  // ---- host commit --------------------------------------------------------

  void TryCommitHostExport(const std::shared_ptr<Gesture>& gesture) {
    bool ready = false;
    bool local_ok = true;
    bool move = false;
    {
      std::lock_guard lock(mutex);
      if (!ActiveLocked(gesture) || gesture->cancelled || !gesture->commit_requested)
        return;
      local_ok = gesture->commit_local_ok;
      move = gesture->commit_move;
      ready = gesture->sender_finished;
    }
    if (!local_ok || !ready) return;
    bool retained_any = false;
    std::string reason;
    if (move) {
      for (const auto& source : gesture->sources) {
        if (gesture->cancelled || !Active(gesture) ||
            !callbacks.authorized(gesture->handler, gesture->remote)) return;
        const auto result = CommitSource(
            source.path, source.fingerprint,
            callbacks.trash_root ? callbacks.trash_root() : fs::path{});
        if (result != SourceCommit::kRelinquished) {
          retained_any = true;
          reason = SourceCommitName(result);
          Notify(gesture, source.name, reason,
                 NoticeCode::kHostSourceRetained, true);
        }
      }
    }
    Message reply;
    reply.kind = MessageKind::kCommitReply;
    reply.id = gesture->id;
    reply.ok = !retained_any;
    reply.retained = retained_any;
    if (retained_any) reply.error = reason;
    SendControl(gesture->handler, gesture->remote, reply);
    NotifyTransfer(gesture, NoticeCode::kTransferCompleted, {});
    if (retained_any)
      Notify(gesture, "", "Source retained after move",
             NoticeCode::kHostSourceRetained, true);
    EraseGesture(gesture, true, false);
  }

  // ---- finalize viewer export --------------------------------------------

  void FinalizeViewerExport(const std::shared_ptr<Gesture>& gesture) {
    bool should_finalize = false;
    bool failed = false;
    std::string error;
    fs::path destination;
    bool move = false;
    std::vector<StagedFile> staged;
    {
      std::lock_guard lock(mutex);
      if (!ActiveLocked(gesture) || gesture->cancelled || gesture->commit_sent ||
          gesture->finalize_running) {
        return;
      }
      failed = gesture->failed;
      error = gesture->error;
      if (!gesture->finished || !gesture->accepted) return;
      if (!failed && (!gesture->reply_ok || gesture->files.empty() ||
                      gesture->published.size() != gesture->files.size()))
        return;
      destination = gesture->destination;
      move = gesture->move;
      if (!failed) {
        for (const auto& file : gesture->files) {
          const auto found = gesture->published.find(file.id);
          if (found == gesture->published.end()) {
            failed = true;
            error = "missing_received_file";
            break;
          }
          // Session::SafeName may normalize names for a different platform
          // (for example Windows-invalid punctuation). Publish the actual
          // received basename rather than reintroducing the wire spelling.
          staged.push_back({found->second, ""});
        }
      }
      gesture->finalize_running = true;
      should_finalize = true;
    }
    if (!should_finalize) return;
    PlacementReport placement;
    if (!failed) {
      placement = PlaceStagedFiles(staged, destination);
      if (!placement.ok) {
        failed = true;
        error = placement.error.empty() ? "destination_failed" : placement.error;
      }
    }
    Message commit;
    commit.kind = MessageKind::kCommit;
    commit.id = gesture->id;
    commit.ok = !failed;
    commit.move = move;
    if (failed) commit.error = error;
    bool active = false;
    {
      std::lock_guard lock(mutex);
      if (ActiveLocked(gesture) && !gesture->cancelled) {
        gesture->commit_sent = true;
        gesture->finalize_pending = false;
        gesture->commit_deadline = Clock::now() + kCommitWait;
        active = true;
      }
    }
    if (active && !failed)
      NotifyTransfer(gesture, NoticeCode::kTransferCompleted, DestinationLabel(destination));
    if (active) SendControl(gesture->handler, gesture->remote, commit);
    if (failed)
      Notify(gesture, "", error, NoticeCode::kTransferFailed, false);
    CancelReceiver(gesture);
    RemoveStaging(gesture);
    if (!active) EraseGesture(gesture, true, false);
  }

  void FailViewerExport(const std::shared_ptr<Gesture>& gesture,
                        const std::string& error) {
    // Preparation runs only after release. No bytes have been requested yet.
    if (!Active(gesture)) return;
    Notify(gesture, "", error, NoticeCode::kTransferFailed, false);
    CancelViewerExport(gesture, error);
  }

  void CancelViewerExport(const std::shared_ptr<Gesture>& gesture,
                          const std::string& error) {
    {
      std::lock_guard lock(mutex);
      if (gesture->cancelled) return;
      gesture->cancelled = true;
      gesture->error = error;
    }
    CancelReceiver(gesture);
    Message cancel;
    cancel.kind = MessageKind::kCancel;
    cancel.id = gesture->id;
    SendControl(gesture->handler, gesture->remote, cancel);
    EraseGesture(gesture, true, true);
  }

  void CancelHostExport(const std::shared_ptr<Gesture>& gesture,
                        const std::string& error) {
    {
      std::lock_guard lock(mutex);
      gesture->cancelled = true;
      gesture->error = error;
    }
    CancelSender(gesture);
    EraseGesture(gesture, true, false);
  }

  void FinishHostImport(const std::shared_ptr<Gesture>& gesture) {
    if (!callbacks.authorized(gesture->handler, gesture->remote)) return;
    bool ok = false;
    std::string error;
    fs::path destination;
    std::vector<StagedFile> staged;
    {
      std::lock_guard lock(mutex);
      if (!ActiveLocked(gesture) || gesture->result_sent) return;
      ok = !gesture->failed && gesture->pending_receive.empty();
      error = gesture->error;
      destination = gesture->destination;
      if (ok && (gesture->files.size() != gesture->published.size() ||
                 destination.empty())) {
        ok = false;
        error = "missing_received_file";
      }
      if (ok) {
        staged.reserve(gesture->files.size());
        for (const auto& file : gesture->files) {
          const auto found = gesture->published.find(file.id);
          if (found == gesture->published.end()) {
            ok = false;
            error = "missing_received_file";
            break;
          }
          staged.push_back({found->second, ""});
        }
      }
      gesture->result_sent = true;
    }
    if (ok) {
      const auto placement = PlaceStagedFiles(staged, destination);
      if (!placement.ok) {
        ok = false;
        error = placement.error.empty() ? "destination_failed" : placement.error;
      }
    }
    Message result;
    result.kind = MessageKind::kDropResult;
    result.id = gesture->id;
    result.ok = ok;
    if (ok) {
      result.destination_name = DestinationLabel(destination);
      NotifyTransfer(gesture, NoticeCode::kTransferCompleted, result.destination_name);
    } else {
      result.error = error.empty() ? "receive_failed" : error;
      Notify(gesture, "", result.error, NoticeCode::kTransferFailed, false);
    }
    SendControl(gesture->handler, gesture->remote, result);
    CancelReceiver(gesture);
    EraseGesture(gesture, true, true);
  }

  // ---- state helpers ------------------------------------------------------

  uint32_t AllocateGestureIdLocked() {
    for (;;) {
      const auto id = next_gesture_id_++;
      if (!id) continue;
      if (!viewer_exports.count(id) && !viewer_imports.count(id)) return id;
    }
  }

  uint32_t AllocateFileIdLocked(PeerEventHandler* handler,
                                const std::string& remote, bool incoming) {
    if ((incoming ? incoming_routes.size() : outgoing_routes.size()) >=
        kMaxRoutes) {
      return 0;
    }
    for (;;) {
      const auto id = file_transfer::Session::NextFileId();
      const HostKey key{handler, remote, id};
      if (incoming ? incoming_routes.count(key) : outgoing_routes.count(key))
        continue;
      if ((incoming ? HasTombstoneLocked(handler, remote, id, true)
                    : HasTombstoneLocked(handler, remote, id, false))) {
        continue;
      }
      return id;
    }
  }

  void RegisterRouteLocked(const std::shared_ptr<Gesture>& gesture,
                           bool incoming, uint32_t id) {
    auto& routes = incoming ? incoming_routes : outgoing_routes;
    routes[HostKey{gesture->handler, gesture->remote, id}] = gesture;
    // A fresh registration supersedes a tombstone from an older gesture only
    // after Disconnect cleared it; within a session IDs are never reused.
  }

  void RememberTombstoneLocked(PeerEventHandler* handler,
                               const std::string& remote, uint32_t id,
                               bool incoming) {
    auto& sessions = tombstones;
    const SessionKey key{handler, remote, incoming};
    if (sessions.size() >= kMaxTombstoneSessions && !sessions.count(key)) {
      sessions.erase(sessions.begin());
    }
    auto& entry = sessions[key];
    if (!entry.ids.insert(id).second) return;
    entry.order.push_back(id);
    if (entry.order.size() > kMaxTombstones) {
      entry.ids.erase(entry.order.front());
      entry.order.pop_front();
    }
  }

  bool HasTombstoneLocked(PeerEventHandler* handler,
                          const std::string& remote, uint32_t id,
                          bool incoming) {
    const auto found =
        tombstones.find(SessionKey{handler, remote, incoming});
    return found != tombstones.end() && found->second.ids.count(id) != 0;
  }

  bool Active(const std::shared_ptr<Gesture>& gesture) {
    std::lock_guard lock(mutex);
    return ActiveLocked(gesture);
  }

  bool ActiveLocked(const std::shared_ptr<Gesture>& gesture) {
    switch (gesture->kind) {
      case Gesture::Kind::kViewerExport: {
        const auto found = viewer_exports.find(gesture->id);
        return found != viewer_exports.end() && found->second == gesture;
      }
      case Gesture::Kind::kViewerImport: {
        const auto found = viewer_imports.find(gesture->id);
        return found != viewer_imports.end() && found->second == gesture;
      }
      case Gesture::Kind::kHostExport: {
        const HostKey key{gesture->handler, gesture->remote, gesture->id};
        const auto found = host_exports.find(key);
        return found != host_exports.end() && found->second == gesture;
      }
      case Gesture::Kind::kHostImport: {
        const HostKey key{gesture->handler, gesture->remote, gesture->id};
        const auto found = host_imports.find(key);
        return found != host_imports.end() && found->second == gesture;
      }
    }
    return false;
  }

  void EraseGesture(const std::shared_ptr<Gesture>& gesture, bool cancel_sessions,
                    bool remove_staging) {
    {
      std::lock_guard lock(mutex);
      gesture->cancelled = true;
      switch (gesture->kind) {
        case Gesture::Kind::kViewerExport: {
          const auto found = viewer_exports.find(gesture->id);
          if (found != viewer_exports.end() && found->second == gesture)
            viewer_exports.erase(found);
          break;
        }
        case Gesture::Kind::kViewerImport: {
          const auto found = viewer_imports.find(gesture->id);
          if (found != viewer_imports.end() && found->second == gesture)
            viewer_imports.erase(found);
          break;
        }
        case Gesture::Kind::kHostExport: {
          host_exports.erase(
              HostKey{gesture->handler, gesture->remote, gesture->id});
          break;
        }
        case Gesture::Kind::kHostImport: {
          host_imports.erase(
              HostKey{gesture->handler, gesture->remote, gesture->id});
          break;
        }
      }
      for (const auto id : GestureFileIds(*gesture)) {
        const HostKey key{gesture->handler, gesture->remote, id};
        (IsReceiver(gesture->kind) ? incoming_routes : outgoing_routes).erase(key);
        RememberTombstoneLocked(gesture->handler, gesture->remote, id,
                                IsReceiver(gesture->kind));
      }
    }
    if (cancel_sessions) CancelSessions(gesture);
    if (remove_staging) RemoveStaging(gesture);
    Wake();
  }

  struct SessionPointers {
    file_transfer::Session* sender = nullptr;
    file_transfer::Session* receiver = nullptr;
  };

  SessionPointers Sessions(const std::shared_ptr<Gesture>& gesture) {
    std::lock_guard lock(mutex);
    return {gesture->sender.get(), gesture->receiver.get()};
  }

  void CancelSessions(const std::shared_ptr<Gesture>& gesture) {
    const auto sessions = Sessions(gesture);
    if (sessions.sender) sessions.sender->Cancel();
    if (sessions.receiver) sessions.receiver->Cancel();
  }

  void CancelSender(const std::shared_ptr<Gesture>& gesture) {
    if (const auto session = Sessions(gesture).sender) session->Cancel();
  }

  void CancelReceiver(const std::shared_ptr<Gesture>& gesture) {
    if (const auto session = Sessions(gesture).receiver) session->Cancel();
  }

  void EraseMatchingLocked(PeerEventHandler* handler, const std::string& remote,
                           std::vector<std::shared_ptr<Gesture>>* output) {
    const auto matches = [&](const std::shared_ptr<Gesture>& gesture) {
      return gesture->handler == handler &&
             (remote.empty() || gesture->remote == remote);
    };
    for (auto it = viewer_exports.begin(); it != viewer_exports.end();) {
      if (matches(it->second)) {
        it->second->cancelled = true;
        output->push_back(it->second);
        it = viewer_exports.erase(it);
      } else {
        ++it;
      }
    }
    for (auto it = viewer_imports.begin(); it != viewer_imports.end();) {
      if (matches(it->second)) {
        it->second->cancelled = true;
        output->push_back(it->second);
        it = viewer_imports.erase(it);
      } else {
        ++it;
      }
    }
    for (auto it = host_exports.begin(); it != host_exports.end();) {
      if (matches(it->second)) {
        it->second->cancelled = true;
        output->push_back(it->second);
        it = host_exports.erase(it);
      } else {
        ++it;
      }
    }
    for (auto it = host_imports.begin(); it != host_imports.end();) {
      if (matches(it->second)) {
        it->second->cancelled = true;
        output->push_back(it->second);
        it = host_imports.erase(it);
      } else {
        ++it;
      }
    }
    for (const auto& gesture : *output) {
      for (const auto id : GestureFileIds(*gesture)) {
        const HostKey key{gesture->handler, gesture->remote, id};
        const bool incoming = IsReceiver(gesture->kind);
        (incoming ? incoming_routes : outgoing_routes).erase(key);
        RememberTombstoneLocked(gesture->handler, gesture->remote, id,
                                incoming);
      }
    }
  }

  void TakeRemoteGestures(const std::string& remote, PeerEventHandler* handler,
                          std::vector<std::shared_ptr<Gesture>>* output) {
    for (auto it = viewer_exports.begin(); it != viewer_exports.end();) {
      if (it->second->handler == handler && it->second->remote == remote) {
        it->second->cancelled = true;
        output->push_back(it->second);
        it = viewer_exports.erase(it);
      } else {
        ++it;
      }
    }
    for (auto it = viewer_imports.begin(); it != viewer_imports.end();) {
      if (it->second->handler == handler && it->second->remote == remote) {
        it->second->cancelled = true;
        output->push_back(it->second);
        it = viewer_imports.erase(it);
      } else {
        ++it;
      }
    }
    for (auto it = host_exports.begin(); it != host_exports.end();) {
      if (it->second->handler == handler && it->second->remote == remote) {
        it->second->cancelled = true;
        output->push_back(it->second);
        it = host_exports.erase(it);
      } else {
        ++it;
      }
    }
    for (auto it = host_imports.begin(); it != host_imports.end();) {
      if (it->second->handler == handler && it->second->remote == remote) {
        it->second->cancelled = true;
        output->push_back(it->second);
        it = host_imports.erase(it);
      } else {
        ++it;
      }
    }
    for (const auto& gesture : *output) {
      for (const auto id : GestureFileIds(*gesture)) {
        (IsReceiver(gesture->kind) ? incoming_routes : outgoing_routes).erase(
            HostKey{gesture->handler, gesture->remote, id});
        RememberTombstoneLocked(gesture->handler, gesture->remote, id,
                                IsReceiver(gesture->kind));
      }
    }
  }

  bool CreateStagingDirectory(uint32_t gesture_id, fs::path* output) {
    if (!callbacks.staging_root) return false;
    const auto root = callbacks.staging_root();
    if (root.empty()) return false;
    std::error_code error;
    fs::create_directories(root, error);
    if (error) return false;
    const auto stamp = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    for (std::size_t attempt = 0; attempt < 100; ++attempt) {
      auto candidate = root / ("farlink-shell-" + std::to_string(gesture_id) +
                               "-" + std::to_string(stamp) + "-" +
                               std::to_string(attempt));
      error.clear();
      if (fs::create_directory(candidate, error) && !error) {
        *output = std::move(candidate);
        return true;
      }
    }
    return false;
  }

  void RemoveStaging(const std::shared_ptr<Gesture>& gesture) {
    fs::path staging;
    std::vector<fs::path> published;
    {
      std::lock_guard lock(mutex);
      staging = gesture->staging;
      published.reserve(gesture->published.size());
      for (const auto& [_, path] : gesture->published)
        published.push_back(path);
    }
    if (staging.empty()) return;
    std::error_code error;
    for (const auto& path : published) {
      fs::remove(path, error);
      error.clear();
    }
    fs::remove(staging, error);
  }

  void RemoveDirectory(const fs::path& directory) {
    if (directory.empty()) return;
    std::error_code error;
    fs::remove(directory, error);
  }

  bool SendControl(PeerEventHandler* handler, const std::string& remote,
                   const Message& message) {
    if (stopping_.load() || !callbacks.send_control || !handler) return false;
    const auto wire = EncodeMessage(message);
    if (wire.empty()) return false;
    return callbacks.send_control(handler, remote, wire);
  }

  void ReplyUnsupported(PeerEventHandler* handler, const std::string& remote,
                        uint32_t id, const std::string& error) {
    if (stopping_.load()) return;
    Message reply;
    reply.kind = MessageKind::kBeginReply;
    reply.id = id;
    reply.ok = false;
    reply.error = error.substr(0, kMaxErrorBytes);
    SendControl(handler, remote, reply);
  }

  void ReplyDropUnsupported(PeerEventHandler* handler,
                            const std::string& remote, uint32_t id,
                            const std::string& error) {
    if (stopping_.load()) return;
    Message reply;
    reply.kind = MessageKind::kDropReply;
    reply.id = id;
    reply.ok = false;
    reply.error = error.substr(0, kMaxErrorBytes);
    SendControl(handler, remote, reply);
  }

  NoticeCode NoticeCodeFor(const std::string& error) {
    if (error == "denied" || error == "drop_rejected" || error == "unsupported" ||
        error == "begin_rejected") return NoticeCode::kTransferDenied;
    if (error == "empty" || error == "no_files" ||
        error == "directory_unavailable" || error == "point_unavailable" ||
        error == "invalid_destination") {
      return NoticeCode::kNoHostTarget;
    }
    if (error == "busy" || error == "duplicate_file_id")
      return NoticeCode::kBusy;
    return NoticeCode::kTransferFailed;
  }

  void NotifyInterrupted(const std::shared_ptr<Gesture>& gesture, NoticeCode code) {
    // A press is only a probe until the user commits an outside drop.
    if (gesture->kind == Gesture::Kind::kViewerImport ||
        (gesture->kind == Gesture::Kind::kViewerExport && gesture->accepted && !gesture->commit_sent))
      Notify(gesture, "", "interrupted", code, false);
  }

  void NotifyTransfer(const std::shared_ptr<Gesture>& gesture, NoticeCode code,
                      const std::string& folder) {
    if (!callbacks.notice) return;
    const auto count = gesture->files.size();
    const bool receiving = IsReceiver(gesture->kind);
    const bool starting = code == NoticeCode::kTransferStarted;
    std::string text = starting ? (receiving ? "Receiving " : "Sending ")
                                : (receiving ? "Saved " : "Sent ");
    text += std::to_string(count) + (count == 1 ? " file" : " files");
    if (!folder.empty()) text += " to " + folder;
    Notify(gesture, count == 1 ? gesture->files.front().name : "", text, code, false);
  }

  static std::string NoticeText(NoticeCode code, const std::string& reason) {
    if (code == NoticeCode::kTransferStarted || code == NoticeCode::kTransferCompleted ||
        code == NoticeCode::kTimeout || code == NoticeCode::kStatusUnknown) return reason;
    if (code == NoticeCode::kTransferDenied) return "File transfers are disabled for this session.";
    if (reason == "interrupted") return "File transfer interrupted. Check the connection and try again.";
    if (code == NoticeCode::kBusy) return "Too many transfers are in progress. Try again shortly.";
    if (code == NoticeCode::kHostSourceRetained || code == NoticeCode::kLocalSourceRetained)
      return "The original file was kept because the move could not be verified.";
    if (reason == "empty" || reason == "no_files") return "No file was found at the drag position.";
    if (reason == "empty_folder") return "The selected folder contains no files to transfer.";
    if (reason == "too_many_files")
      return "Select at most " + std::to_string(kMaxFiles) + " files, including folder contents.";
    if (reason == "folder_too_large") return "This folder has too many entries or nested folders.";
    if (reason == "unsupported_source") return "The selection contains a link or special file.";
    if (reason == "source_unavailable" || reason == "folder_unreadable" || reason == "open_failed")
      return "A selected file or folder could not be read.";
    if (reason == "source_changed") return "A selected file changed before it could be transferred.";
    if (reason == "point_unavailable") return "The selected remote display is unavailable.";
    if (reason == "directory_unavailable" || reason == "invalid_destination" ||
        reason == "destination_unavailable") return "The destination folder is unavailable.";
    if (reason == "send_failed") return "Could not contact the other device to transfer files.";
    return "File transfer failed. Check the connection and folder permissions.";
  }

  void Notify(const std::shared_ptr<Gesture>& gesture,
              const std::string& file_name, const std::string& message,
              NoticeCode code, bool source_retained) {
    if (!callbacks.notice) return;
    Notice notice;
    notice.code = code;
    notice.remote = gesture->remote;
    notice.file_name = file_name;
    notice.message = NoticeText(code, message);
    notice.source_retained = source_retained;
    callbacks.notice(notice);
  }

  void StandaloneNotice(const std::string& remote, NoticeCode code,
                        const std::string& message) {
    if (!callbacks.notice) return;
    Notice notice;
    notice.code = code;
    notice.remote = remote;
    notice.message = NoticeText(code, message);
    callbacks.notice(notice);
  }

  static std::string SourceCommitName(SourceCommit result) {
    switch (result) {
      case SourceCommit::kRelinquished: return "relinquished";
      case SourceCommit::kRetainedChanged: return "source_changed";
      case SourceCommit::kRetainedUnsupported: return "source_unsupported";
      case SourceCommit::kRetainedTrashFailed: return "trash_failed";
      case SourceCommit::kNotRequested: return "not_requested";
    }
    return "source_retained";
  }

  void Expire() {
    const auto now = Clock::now();
    std::vector<std::shared_ptr<Gesture>> expired;
    {
      std::lock_guard lock(mutex);
      const auto collect = [&](auto& map) {
        for (auto it = map.begin(); it != map.end();) {
          auto& gesture = it->second;
          bool remove = now >= gesture->deadline || gesture->cancelled;
          if (gesture->commit_sent && gesture->commit_deadline !=
                                           Clock::time_point{} &&
              now >= gesture->commit_deadline) {
            remove = true;
          }
          if (gesture->commit_requested &&
              !gesture->sender_finished &&
              gesture->commit_deadline != Clock::time_point{} &&
              now >= gesture->commit_deadline) {
            remove = true;
          }
          if (remove) {
            gesture->cancelled = true;
            expired.push_back(gesture);
            it = map.erase(it);
          } else {
            ++it;
          }
        }
      };
      collect(viewer_exports);
      collect(viewer_imports);
      collect(host_exports);
      collect(host_imports);
      for (const auto& gesture : expired) {
        for (const auto id : GestureFileIds(*gesture)) {
          outgoing_routes.erase(
              HostKey{gesture->handler, gesture->remote, id});
          incoming_routes.erase(
              HostKey{gesture->handler, gesture->remote, id});
            RememberTombstoneLocked(gesture->handler, gesture->remote, id,
                                  IsReceiver(gesture->kind));
        }
      }
    }
    for (const auto& gesture : expired) {
      CancelSessions(gesture);
      RemoveStaging(gesture);
      if (gesture->kind == Gesture::Kind::kHostExport) {
        if (gesture->commit_requested) {
          Message reply;
          reply.kind = MessageKind::kCommitReply;
          reply.id = gesture->id;
          reply.ok = false;
          reply.retained = true;
          reply.error = "timeout";
          SendControl(gesture->handler, gesture->remote, reply);
          Notify(gesture, "", "Timed out; source retained",
                 NoticeCode::kTimeout, true);
        } else {
          Message cancel;
          cancel.kind = MessageKind::kCancel;
          cancel.id = gesture->id;
          SendControl(gesture->handler, gesture->remote, cancel);
        }
      } else if (gesture->kind == Gesture::Kind::kHostImport) {
        Message result;
        result.kind = MessageKind::kDropResult;
        result.id = gesture->id;
        result.ok = false;
        result.error = "timeout";
        SendControl(gesture->handler, gesture->remote, result);
      } else if (gesture->kind == Gesture::Kind::kViewerExport) {
        if (!gesture->commit_sent) {
          if (gesture->accepted)
            Notify(gesture, "", "File download timed out", NoticeCode::kTimeout, false);
          Message cancel;
          cancel.kind = MessageKind::kCancel;
          cancel.id = gesture->id;
          SendControl(gesture->handler, gesture->remote, cancel);
        } else {
          Notify(gesture, "", "Source status unknown",
                 NoticeCode::kStatusUnknown, false);
        }
      } else if (gesture->kind == Gesture::Kind::kViewerImport) {
        Message cancel;
        cancel.kind = MessageKind::kDropCancel;
        cancel.id = gesture->id;
        SendControl(gesture->handler, gesture->remote, cancel);
        Notify(gesture, "", "Timed out; source retained",
                 NoticeCode::kTimeout, true);
      }
    }
  }

  Callbacks callbacks;
  mutable std::mutex mutex;
  std::mutex tick_mutex;
  std::vector<char> send_packet;  // Only used under tick_mutex.
  std::condition_variable wake;
  std::mutex wake_mutex;
  std::thread worker;
  std::atomic<bool> stopping_{false};
  std::atomic<uint64_t> wake_generation_{0};
  bool manual = true;
  uint32_t next_gesture_id_ = 1;

  std::map<uint32_t, std::shared_ptr<Gesture>> viewer_exports;
  std::map<uint32_t, std::shared_ptr<Gesture>> viewer_imports;
  std::map<HostKey, std::shared_ptr<Gesture>> host_exports;
  std::map<HostKey, std::shared_ptr<Gesture>> host_imports;
  std::map<HostKey, std::weak_ptr<Gesture>> outgoing_routes;
  std::map<HostKey, std::weak_ptr<Gesture>> incoming_routes;
  std::map<SessionKey, Tombstones> tombstones;
  std::map<std::string, Support> support;
  std::deque<ResolveJob> resolve_jobs;
};

Controller::Controller(Callbacks callbacks, bool start_worker)
    : impl_(std::make_unique<Impl>(std::move(callbacks), start_worker)) {}

Controller::~Controller() = default;

void Controller::SetSupport(PeerEventHandler* handler,
                            const std::string& remote, bool supported) {
  impl_->SetSupport(handler, remote, supported);
}

bool Controller::Supported(const std::string& remote) {
  return impl_->Supported(remote);
}

uint32_t Controller::BeginExport(const std::string& remote, int display,
                                 float x, float y, bool secondary) {
  return impl_->BeginExport(remote, display, x, y, secondary);
}

bool Controller::FinishExport(const std::string& remote, uint32_t gesture,
                              const std::string& local_directory, bool move) {
  return impl_->FinishExport(remote, gesture, local_directory, move);
}

SourceHit Controller::ExportSource(const std::string& remote, uint32_t gesture) {
  return impl_->ExportSource(remote, gesture);
}

bool Controller::DropLocalFiles(const std::string& remote,
                                const std::vector<std::string>& paths,
                                int display, float x, float y, bool move) {
  return impl_->DropLocalFiles(remote, paths, display, x, y, move);
}

bool Controller::HandleControl(PeerEventHandler* handler,
                               const std::string& remote, const char* data,
                               std::size_t size) {
  return impl_->HandleControl(handler, remote, data, size);
}

bool Controller::HandleFileData(PeerEventHandler* handler,
                                const std::string& remote, const char* data,
                                std::size_t size) {
  return impl_->HandleFileData(handler, remote, data, size);
}

file_transfer::Deliver Controller::LanReceiver(PeerEventHandler* handler, const std::string& remote,
                                              uint32_t gesture, uint32_t file_id, uint64_t total) {
  return impl_->LanReceiver(handler, remote, gesture, file_id, total);
}

bool Controller::HandleAck(PeerEventHandler* handler, const std::string& remote,
                           const char* data, std::size_t size) {
  return impl_->HandleAck(handler, remote, data, size);
}

void Controller::Disconnect(PeerEventHandler* handler,
                            const std::string& remote) {
  impl_->Disconnect(handler, remote);
}

void Controller::RevokeHosted(PeerEventHandler* handler, const std::string& remote) {
  impl_->RevokeHosted(handler, remote);
}

void Controller::Poll() { impl_->Poll(); }

void Controller::Stop() { impl_->Stop(); }

}  // namespace crossdesk::shell_drag
