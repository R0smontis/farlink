// SPDX-License-Identifier: GPL-3.0-only
// Environmental owner fixture for the real session_microphone.cpp. Audio APIs,
// authorization decisions and microphone state transitions are not replaced.
#ifndef _GUI_RUNTIME_H_
#define _GUI_RUNTIME_H_
#include <SDL3/SDL_audio.h>
#include <atomic>
#ifdef _WIN32
#include "features/devices/virtual_microphone.h"
#endif
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <shared_mutex>
#include <string>
#include <vector>
#include "minirtc.h"
#include "remote_action.h"
namespace crossdesk {
inline constexpr char kMicrophoneStream[] = "microphone";
class PeerEventHandler {
 public:
  bool IsDirect() const { return true; }
  bool IsActive() const { return true; }
  bool DataAllowed() const { return true; }
  std::string WireId(const std::string& id) const { return id; }
};
namespace gui_detail {
struct RemoteSession {
  bool closing_ = false, watch_only_ = false, view_only_locked_ = false;
  MiniRtcConnectionStatus connection_status_ = MiniRtcConnectionConnected;
  struct Stats { bool AudioDataSrtpActive() const { return true; } } net_traffic_stats_;
  bool supports_microphone_playback_ = true, host_microphone_allowed_ = true;
  bool microphone_pending_ = false, microphone_active_ = false;
  const char* microphone_error_ = "";
  MiniRtcPeerPtr* peer_ = nullptr;
  std::shared_ptr<PeerEventHandler> peer_events_;
  std::string remote_id_, control_data_label_ = "control";
};
}
class GuiRuntime {
 public:
  using RemoteSession = gui_detail::RemoteSession;
  bool unattended_host_ = false, managed_host_frontend_ = false, assistance_allowed = true;
  std::set<std::string> authorized;
  std::map<std::string, std::shared_ptr<PeerEventHandler>> controllers;
  std::vector<MicrophoneMessage> replies;
  bool IsAuthorizedController(const std::string& id) const { return authorized.count(id) != 0; }
  bool IncomingAssistanceAllowed() const { return assistance_allowed; }
  std::shared_ptr<PeerEventHandler> ControllerEvents(const std::string& id) {
    const auto it = controllers.find(id);
    return it == controllers.end() ? nullptr : it->second;
  }
  std::vector<std::string> ConnectedControllers() const { return {}; }
  void AnnounceHostCapabilities(const std::string&) {}
  int SendControllerData(const std::string&, const char* data, size_t size, const char*) {
    RemoteAction action;
    if (!action.from_json(std::string(data, size))) return -1;
    replies.push_back(action.microphone);
    return 0;
  }
  const char* SetSessionMicrophone(const std::shared_ptr<RemoteSession>&, bool);
  void StopSessionMicrophone(RemoteSession&, bool, const char* = "");
  void PollSessionMicrophone();
  void HandleMicrophoneStatus(RemoteSession&, MicrophoneMessage);
  void HandleMicrophoneRequest(const std::string&, PeerEventHandler*, MicrophoneMessage);
  void ReceiveMicrophone(const std::string&, PeerEventHandler*, const char*, size_t);
  void NoteMicrophoneRoute(const std::string&, PeerEventHandler*, bool);
  void WithdrawMicrophonePlayback(const std::string& = {}, PeerEventHandler* = nullptr);
  void SetMicrophonePlaybackAllowed(bool);
  bool MicrophonePlaybackSupported() const;
  bool video = true, watch_only = false;
  bool CanReceiveVoice(const std::string&) { return video && !watch_only; }
  bool SuppressSystemAudioForVoice() const;
  const char* MicrophonePlaybackUnavailable() const;
  const char* MicrophoneInputUnavailable(bool = false);
#ifdef __APPLE__
  bool mac_microphone_probe_requested_ = false;
  bool mac_microphone_can_request_ = false;
#endif
  int SendMicrophoneControl(RemoteSession&, uint32_t, bool);
  void SendMicrophoneStatus(const std::string&, uint32_t, MicrophoneReply);
  std::shared_mutex remote_sessions_mutex_;
  std::mutex microphone_mutex_;
  struct MicrophoneCapture {
    std::weak_ptr<RemoteSession> session;
    SDL_AudioStream* stream = nullptr;
    uint32_t request = 0;
    uint64_t deadline_ms = 0;
    bool received_ready = false, sent_probe = false, receiver_played = false, sent_capture = false;
    uint64_t next_probe_ms = 0;
  } microphone_capture_;
  uint32_t microphone_next_request_ = 0;
  struct MicrophonePlayback {
    std::string id;
    std::shared_ptr<PeerEventHandler> source;
    SDL_AudioStream* stream = nullptr;
    uint32_t request = 0;
    uint64_t deadline_ms = 0, last_report_ms = 0;
    int last_queued = 0;
#ifdef _WIN32
    uint32_t destination = 0;
    uint64_t next_check_ms = 0;
#endif
  } microphone_playback_;
#ifdef _WIN32
  voice::CableMonitor microphone_cable_;
  std::atomic<voice::CableBlock> microphone_cable_warning_{voice::CableBlock::none};
  std::atomic<bool> microphone_cable_dirty_{false};
  const char* CableWarning() const;
  bool UnmuteCableInputFromSettings();
#endif
  std::map<std::string, std::weak_ptr<PeerEventHandler>> microphone_secure_routes_;
  std::atomic<bool> microphone_playback_allowed_{false};
  std::atomic<uint64_t> suppress_system_audio_until_ms_{0};
  std::string control_data_label_ = "control";
};
// No capture path is exercised: a visible UI authorization is never fabricated.
#ifdef __APPLE__
inline bool MacMicrophoneForeground() { return false; }
inline bool MacMicrophoneAuthorized(bool) { return false; }
#endif
inline int PeerSendReliableDataFrameToPeer(MiniRtcPeerPtr*, const char*, size_t,
                                          const char*, const char*, size_t) { return -1; }
}
#endif
