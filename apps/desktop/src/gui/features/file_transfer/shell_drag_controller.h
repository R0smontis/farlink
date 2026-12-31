#ifndef CROSSDESK_GUI_FEATURES_FILE_TRANSFER_SHELL_DRAG_CONTROLLER_H_
#define CROSSDESK_GUI_FEATURES_FILE_TRANSFER_SHELL_DRAG_CONTROLLER_H_

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "shell_drag_folders.h"
#include "lan_file_link.h"
#include "shell_drag_notice.h"
#include "platform/shell_file_drag.h"

namespace crossdesk {

class PeerEventHandler;

namespace shell_drag {

enum class SourceHit { Pending, NoFiles, Files };

// AppKit and Quartz share global point units, including on mixed-DPI displays.
constexpr Point DesktopPointFromAppKit(double x, double y, double primary_height) {
  return {x, primary_height - y};
}

// Called only for a confirmed outside drop or an authorized host hit-test.
// An empty FinishExport destination remains an explicit cancellation.
std::filesystem::path ResolveDropDirectory(
    const std::string& shell_directory,
    const std::function<std::string(UserFolder)>& user_folder);

// Adapter-neutral shell drag state machine. Native shell access, transport,
// authorization, clocks and persistence are injected by FileTransferManager.
// The control protocol never carries paths; FilesAt/DirectoryAt resolve them
// locally on the endpoint that owns the shell.
class Controller {
 public:
  struct Callbacks {
    std::function<PeerEventHandler*(const std::string& remote)> events;
    std::function<bool(PeerEventHandler* handler, const std::string& remote)>
        authorized;
    // Host endpoints only: file-manager access is unavailable to a service or
    // unattended session that has no interactive desktop.
    std::function<bool()> host_shell_allowed;
    std::function<bool(const std::string& remote)> watch_only;
    std::function<std::filesystem::path()> staging_root;
    // Tests inject a private trash directory. Production leaves this empty and
    // uses the platform trash.
    std::function<std::filesystem::path()> trash_root;
    // Host endpoints only: convert the wire's normalized coordinates on the
    // viewer-selected display into this host's capture/desktop point.
    std::function<bool(const std::string& remote, int display, float x,
                       float y, Point* point)>
        map_point;
    // True when remote_id is an outgoing viewer session in this process. Such
    // a session may ask the peer host to expose its shell, but it must never
    // accept peer-originated shell requests itself.
    std::function<bool(const std::string& remote)> is_viewer_session;
    std::function<bool(PeerEventHandler* handler, const std::string& remote,
                       const std::string& wire)>
        send_control;
    std::function<int(PeerEventHandler* handler, const std::string& remote,
                      const char* label, const char* data, std::size_t size)>
        send_file;
    std::function<std::shared_ptr<file_transfer::LanSend>(PeerEventHandler*, const std::string&,
        const file_transfer::SendState&, uint32_t)> open_lan;
    std::function<std::vector<std::string>(Point point)> files_at;
    std::function<std::string(Point point)> directory_at;
    std::function<std::string(UserFolder)> user_folder;
    std::function<void(const Notice& notice)> notice;
    std::function<std::shared_ptr<file_transfer::FilePacer>(PeerEventHandler*, const std::string&)> pacer;
  };

  explicit Controller(Callbacks callbacks, bool start_worker = true);
  ~Controller();
  Controller(const Controller&) = delete;
  Controller& operator=(const Controller&) = delete;

  void SetSupport(PeerEventHandler* handler, const std::string& remote,
                  bool supported);
  bool Supported(const std::string& remote);

  // Viewer-side entry points. x/y are normalized [0,1] in the viewer-selected
  // display; the host performs the only screen-coordinate mapping. Begin
  // returns zero unless the peer advertised shell drag and the session is
  // authorized. File bytes are withheld until an accepted Finish.
  uint32_t BeginExport(const std::string& remote, int display, float x,
                       float y, bool secondary);
  bool FinishExport(const std::string& remote, uint32_t gesture,
                    const std::string& local_directory, bool move);
  // Pending keeps native input deferred while the host hit-tests the press.
  SourceHit ExportSource(const std::string& remote, uint32_t gesture);
  bool DropLocalFiles(const std::string& remote,
                      const std::vector<std::string>& paths, int display,
                      float x, float y, bool move);

  bool HandleControl(PeerEventHandler* handler, const std::string& remote,
                     const char* data, std::size_t size);
  bool HandleFileData(PeerEventHandler* handler, const std::string& remote,
                      const char* data, std::size_t size);
  file_transfer::Deliver LanReceiver(PeerEventHandler* handler, const std::string& remote,
                                      uint32_t gesture, uint32_t file_id, uint64_t total);
  bool HandleAck(PeerEventHandler* handler, const std::string& remote,
                 const char* data, std::size_t size);
  void Disconnect(PeerEventHandler* handler, const std::string& remote);
  void RevokeHosted(PeerEventHandler* handler, const std::string& remote);

  // Queues one tick. With a worker this only wakes it; manual controllers run
  // one deterministic tick on the calling thread.
  void Poll();
  void Stop();

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace shell_drag
}  // namespace crossdesk

#endif  // CROSSDESK_GUI_FEATURES_FILE_TRANSFER_SHELL_DRAG_CONTROLLER_H_
