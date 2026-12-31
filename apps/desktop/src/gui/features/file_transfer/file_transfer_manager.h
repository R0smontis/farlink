#ifndef CROSSDESK_GUI_FILE_TRANSFER_MANAGER_H_
#define CROSSDESK_GUI_FILE_TRANSFER_MANAGER_H_

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "file_transfer.h"
#include "lan_file_link.h"
#include <file_browser.h>
#include "runtime/remote_session.h"
#include "shell_drag_notice.h"

namespace crossdesk {

class GuiRuntime;
class PeerEventHandler;
namespace shell_drag {
class Controller;
enum class SourceHit;
}  // namespace shell_drag

class FileTransferManager {
 public:
  using FileTransferState = gui_detail::FileTransferState;
  using RemoteSession = gui_detail::RemoteSession;
  explicit FileTransferManager(GuiRuntime& owner);
  ~FileTransferManager();
  FileTransferState& global_state();
  FileTransferState& received_state();
  FileTransferState& state_for(const std::shared_ptr<RemoteSession>& props);
  // A reserved ID keeps a DeskHub notification stable while waiting for a slot.
  bool ProcessSelectedFile(const std::string& path, const std::shared_ptr<RemoteSession>& props,
                           const std::string& file_label, const std::string& remote_id = "",
                           uint32_t file_id = 0, uint64_t host_ticket = 0);
  void HandleAck(const char* data, size_t size, PeerEventHandler* handler, const std::string& remote);
  void Receive(const char* data, size_t size, PeerEventHandler* handler, const std::string& remote);
  void Connected(PeerEventHandler* handler, const std::string& remote);
  void Cancel(PeerEventHandler* handler, const std::string& remote = "");
  void RevokeHosted(const std::string& remote);
  void SetControllerWatchOnly(const std::string& remote, const FileBrowser::Json& enabled);
  bool CancelSend(uint32_t file_id);
  void Poll();
  void Shutdown();
  FileBrowser& browser() { return browser_; }
  bool OpenBrowser(const std::string& remote);
  void SetBrowserSupport(PeerEventHandler* handler, const std::string& remote,
                         bool supported, bool pause_supported, std::optional<bool> lan_stream);
  std::shared_ptr<file_transfer::LanSend> OpenScopedSend(
      PeerEventHandler* handler, const std::string& remote,
      const file_transfer::SendState& file, file_transfer::LanTarget target);
  std::shared_ptr<file_transfer::FilePacer> PacerFor(PeerEventHandler* handler,
                                                    const std::string& remote);
  void NoteLanRoute(PeerEventHandler* handler, const std::string& remote,
                    std::string_view local, std::string_view peer, bool encrypted = true);
  bool HandleLanControl(const char* data, size_t size, PeerEventHandler* handler,
                        const std::string& remote);
  bool PauseSupported(const std::string& remote);
  bool PauseBrowserTransfer(const std::string& remote, uint32_t file_id, bool paused);
  bool BrowserSupported(const std::string& remote);
  bool BrowserConnected(const std::string& remote);
  bool HandleBrowser(const char* data, size_t size, PeerEventHandler* handler,
                     const std::string& remote);
  // One browser event carries every thumbnail in request order, misses
  // included. Returns its event ID.
  uint32_t RequestThumbnails(const std::string& remote, const std::vector<std::string>& paths,
                             int size, bool local);
  // Shell drag. Both directions are gesture-scoped and use the existing
  // reliable control/file streams; wire messages never carry paths.
  void SetShellDragSupport(PeerEventHandler* handler, const std::string& remote,
                           bool supported);
  bool ShellDragSupported(const std::string& remote);
  // x/y are normalized [0,1] on the viewer-selected display. The host maps
  // them through ShellDragScreenPoint; the viewer never sends desktop pixels.
  bool DropLocalFiles(const std::string& remote,
                      const std::vector<std::string>& paths, int display,
                      float x, float y, bool move);
  uint32_t BeginShellDrag(const std::string& remote, int display, float x,
                          float y, bool secondary);
  bool FinishShellDrag(const std::string& remote, uint32_t gesture,
                       const std::string& local_directory, bool move);
  shell_drag::SourceHit ShellExportSource(const std::string& remote, uint32_t gesture);
  std::vector<shell_drag::Notice> TakeShellDragNotices();
  std::vector<FileTransferState::FileTransferInfo> BrowserTransfers(const std::string& remote);
  bool CancelBrowserTransfer(const std::string& remote, uint32_t file_id);

 private:
  struct Sender {
    std::shared_ptr<file_transfer::Session> session;
    std::shared_ptr<file_transfer::LanSend> link;
    std::shared_ptr<PeerEventHandler> handler;
    std::string remote;
    uint64_t host_ticket = 0;
  };
  struct Receiver {
    std::shared_ptr<FileReceiver> session;
    std::shared_ptr<PeerEventHandler> handler;
    std::filesystem::path default_directory;
    uint64_t host_ticket = 0;
  };
  struct BrowserPeer {
    std::shared_ptr<PeerEventHandler> events;
    uint64_t host_ticket = 0;
  };
  BrowserPeer BrowserConnection(const std::string& remote, uint64_t generation);
  void BindBrowserPeer(const std::string& remote, const BrowserPeer& peer);
  bool PauseSend(const std::string& remote, uint32_t id, bool paused, bool hosted);
  void ProcessQueue(std::shared_ptr<RemoteSession> props);
  std::shared_ptr<FileReceiver> ReceiverFor(PeerEventHandler* handler, const std::string& remote,
                                            uint64_t host_ticket);
  bool SendBrowser(const std::string& remote, const FileBrowser::Json& message);
  bool CanTransfer(PeerEventHandler* handler, const std::string& remote,
                   uint64_t host_ticket = 0);
  bool SendBrowserFrame(PeerEventHandler& events, const std::shared_ptr<RemoteSession>& props,
                        const std::string& remote, const FileBrowser::Json& message,
                        uint64_t host_ticket = 0);
  void CancelPeer(PeerEventHandler* handler, const std::string& remote, bool revoke_host);
  std::unique_ptr<shell_drag::Controller> MakeShellDragController();
  bool ShellDragAuthorized(PeerEventHandler* handler, const std::string& remote);
  bool SendShellControl(PeerEventHandler* handler, const std::string& remote,
                        const std::string& message);
  int SendShellFileFrame(PeerEventHandler* handler, const std::string& remote,
                         const char* label, const char* data, size_t size);
  void PushShellNotice(const shell_drag::Notice& notice);
  std::filesystem::path ShellDragStagingRoot();
  void UpdateProgress(FileTransferState& state,
                      const file_transfer::SendState& progress,
                      uint32_t rate);
  void UpdateReceiveProgress(const file_transfer::ReceiveState& progress,
                             std::unordered_map<uint32_t, size_t>& notifications,
                             const std::string& remote_id);
  struct ReceiveRateSample {
    std::chrono::steady_clock::time_point updated;
    uint64_t bytes = 0;
  };
  std::mutex workers_mutex_, sessions_mutex_, wake_mutex_;
  std::condition_variable wake_;
  std::vector<std::future<void>> workers_;
  std::atomic<bool> stopping_{false};
  std::unordered_map<uint32_t, Sender> senders_;
  struct RouteState {
    std::shared_ptr<file_transfer::FilePacer> pacer = std::make_shared<file_transfer::FilePacer>();
    file_transfer::LanNegotiation negotiation;
    std::chrono::steady_clock::time_point retry_after{};
    // The slot survives a disconnect until its worker exits. A replacement
    // session may already be receiving the same numeric ID by then.
    struct Reader { std::weak_ptr<file_transfer::LanFileStream> stream; };
    std::map<uint32_t, std::shared_ptr<Reader>> readers;
    struct Writer { std::weak_ptr<file_transfer::LanSend> link; uint64_t ticket; };
    std::map<uint32_t, Writer> writers;
  };
  using RouteKey = std::pair<PeerEventHandler*, std::string>;
  std::map<RouteKey, RouteState> routes_;  // sessions_mutex_
  std::condition_variable route_ready_;
  void StartLanSend(const BrowserPeer& peer, const std::string& remote,
                    const std::shared_ptr<file_transfer::LanSend>& link,
                    const file_transfer::SendState& file, file_transfer::LanTarget target = {});
  void StopStreamsLocked(PeerEventHandler* handler, const std::string& remote);
  void StartLanReader(const file_transfer::LanOffer& offer, const BrowserPeer& peer,
                      const std::string& remote, const std::shared_ptr<RemoteSession>& props);
  std::unordered_map<PeerEventHandler*, std::unordered_map<std::string, Receiver>> receivers_;
  std::unordered_map<PeerEventHandler*, std::set<std::string>> disconnected_;
  std::set<std::string> pending_clipboard_resets_;
  GuiRuntime& owner_;
  FileTransferState global_state_;
  // Keep received files separate from outgoing queues.
  FileTransferState received_state_;
  // Guarded by received_state_.file_transfer_list_mutex_.
  std::unordered_map<uint32_t, ReceiveRateSample> receive_rate_samples_;
  std::mutex browser_mutex_;
  std::map<std::string, BrowserPeer> browser_peers_;
  std::set<std::string> browser_opened_;
  std::set<std::string> browser_supported_, pause_supported_;
  FileBrowser browser_;
  std::unique_ptr<shell_drag::Controller> shell_drag_;
  std::mutex shell_notice_mutex_;
  std::vector<shell_drag::Notice> shell_notices_;
};

}  // namespace crossdesk

#endif
