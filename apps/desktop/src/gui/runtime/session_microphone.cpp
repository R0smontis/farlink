// SPDX-License-Identifier: GPL-3.0-only
#include "runtime/gui_runtime.h"

#include <SDL3/SDL_audio.h>
#include <SDL3/SDL_timer.h>

#include <SDL3/SDL_stdinc.h>
#include <array>
#include <cstdint>
#include <string_view>
#include <utility>
#ifdef _WIN32
#include <windows.h>
#include "features/devices/virtual_microphone_win.h"
#endif

namespace crossdesk {
#ifdef __APPLE__
bool MacMicrophoneForeground();
bool MacMicrophoneAuthorized(bool may_request);
#endif

namespace {

constexpr SDL_AudioSpec kVoiceMono{SDL_AUDIO_S16, 1, 48000};
constexpr SDL_AudioSpec kVoiceStereo{SDL_AUDIO_S16, 2, 48000};
constexpr int kMonoFrameBytes = 960;
constexpr uint64_t kVoiceTimeoutMs = 3000;
constexpr uint64_t kReportIntervalMs = 1000;

const char* CaptureForegroundUnavailable() {
#ifdef __APPLE__
  return MacMicrophoneForeground() ? nullptr : "microphone_foreground_required";
#elif defined(_WIN32)
  DWORD pid = 0;
  const auto focused = GetForegroundWindow();
  if (focused) GetWindowThreadProcessId(focused, &pid);
  return pid == GetCurrentProcessId() ? nullptr : "microphone_foreground_required";
#else
  return "microphone_foreground_unavailable";
#endif
}

bool HasAudioDevice(bool recording) {
  int count = 0;
  auto* devices = recording ? SDL_GetAudioRecordingDevices(&count)
                            : SDL_GetAudioPlaybackDevices(&count);
  SDL_free(devices);
  return count > 0;
}

#ifdef _WIN32
SDL_AudioDeviceID CableDevice(bool recording) {
  int count = 0;
  auto* list = recording ? SDL_GetAudioRecordingDevices(&count)
                         : SDL_GetAudioPlaybackDevices(&count);
  SDL_AudioDeviceID result = 0;
  for (int i = 0; i < count; ++i) {
    const char* name = SDL_GetAudioDeviceName(list[i]);
    if (!name || !voice::CableEndpoint(std::string_view(name), recording)) continue;
    if (result) { result = 0; break; }  // ambiguous route
    result = list[i];
  }
  SDL_free(list);
  return result;
}
#endif

SDL_AudioDeviceID VoiceDestination() {
#ifdef _WIN32
  return CableDevice(true) ? CableDevice(false) : 0;
#else
  return HasAudioDevice(false) ? SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK : 0;
#endif
}

bool HasPhysicalAudio() {
  const char* driver = SDL_GetCurrentAudioDriver();
  return driver && std::string_view(driver) != "dummy" &&
         std::string_view(driver) != "disk";
}

const char* MicrophoneReplyError(MicrophoneReply reply) {
  switch (reply) {
    case MicrophoneReply::no_output: return "host_no_speaker";
    case MicrophoneReply::cable_input_silent: return "host_cable_input_silent";
    case MicrophoneReply::cable_output_silent: return "host_cable_output_silent";
    case MicrophoneReply::cable_app_silent: return "host_cable_app_silent";
    case MicrophoneReply::disabled: return "host_microphone_disabled";
    case MicrophoneReply::busy: return "host_microphone_busy";
    case MicrophoneReply::not_allowed: return "microphone_not_allowed";
    case MicrophoneReply::off: return "host_microphone_stopped";
    default: return "";
  }
}

bool CanSendMicrophone(const gui_detail::RemoteSession& session) {
  return !session.closing_ &&
         session.connection_status_ == MiniRtcConnectionConnected &&
         !session.watch_only_ && !session.view_only_locked_ &&
         session.net_traffic_stats_.AudioDataSrtpActive();
}

}  // namespace

bool GuiRuntime::MicrophonePlaybackSupported() const {
  return !unattended_host_ && HasPhysicalAudio();
}

const char* GuiRuntime::MicrophonePlaybackUnavailable() const {
  if (!MicrophonePlaybackSupported()) return "host_playback_unavailable";
#ifdef _WIN32
  if (!VoiceDestination()) return "host_virtual_microphone_missing";
#else
  if (!VoiceDestination()) return "host_no_speaker";
#endif
  return nullptr;
}

const char* GuiRuntime::MicrophoneInputUnavailable([[maybe_unused]] bool may_request) {
  if (may_request) {
    if (const auto* reason = CaptureForegroundUnavailable()) return reason;
  }
#ifdef __APPLE__
  // Only the visible UI requests permission; FFI calls and delayed readiness
  // must never open an unapproved recording device.
  if (may_request) {
    // The foreground UI only needs a hint to enable the microphone button.
    // Starting capture and opening the audio device always make a fresh check.
    mac_microphone_probe_requested_ = true;
    if (!mac_microphone_can_request_) return "microphone_permission";
  } else if (!MacMicrophoneAuthorized(false)) {
    return "microphone_permission";
  }
#endif
  if (!HasPhysicalAudio()) return "microphone_audio_unavailable";
  if (!HasAudioDevice(true)) return "no_microphone";
  return nullptr;
}

int GuiRuntime::SendMicrophoneControl(RemoteSession& session, uint32_t id, bool enabled) {
  RemoteAction action{};
  action.type = ControlType::microphone_request;
  action.microphone = {id, enabled, MicrophoneReply::off};
  const auto wire = action.to_json();
  std::shared_lock lock(remote_sessions_mutex_);
  if (session.closing_ || !session.peer_ || !session.peer_events_ ||
      !session.peer_events_->IsActive() || !session.peer_events_->DataAllowed()) return -1;
  const auto target = session.peer_events_->WireId(session.remote_id_);
  return PeerSendReliableDataFrameToPeer(session.peer_, wire.data(), wire.size(),
      session.control_data_label_.c_str(), target.data(), target.size());
}

void GuiRuntime::SendMicrophoneStatus(const std::string& id, uint32_t request,
                                      MicrophoneReply status) {
  RemoteAction action{};
  action.type = ControlType::microphone_status;
  action.microphone = {request, false, status};
  const auto wire = action.to_json();
  SendControllerData(id, wire.data(), wire.size(), control_data_label_.c_str());
}

const char* GuiRuntime::SetSessionMicrophone(const std::shared_ptr<RemoteSession>& session,
                                             bool enabled) {
  if (!enabled) {
    StopSessionMicrophone(*session, true);
    return nullptr;
  }
  if (!CanSendMicrophone(*session)) return "microphone_not_allowed";
  if (!session->supports_microphone_playback_) return "host_playback_unavailable";
  if (!session->host_microphone_allowed_) return "host_microphone_disabled";
  // Require foreground for the explicit opt-in, not for an ongoing
  // encrypted stream. Opening the device still rechecks OS permission.
  if (const auto* error = CaptureForegroundUnavailable()) return error;
  if (const auto* error = MicrophoneInputUnavailable()) return error;
  uint32_t request;
  {
    std::lock_guard lock(microphone_mutex_);
    if (const auto active = microphone_capture_.session.lock())
      return active == session ? nullptr : "microphone_in_use";
    if (microphone_playback_.stream) return "microphone_in_use";
    request = ++microphone_next_request_;
    if (request == 0) request = ++microphone_next_request_;
    microphone_capture_ = {session, nullptr, request, SDL_GetTicks() + kVoiceTimeoutMs, false};
    session->microphone_error_ = "";
    session->microphone_pending_ = true;
  }
  if (SendMicrophoneControl(*session, request, true) == 0) return nullptr;
  StopSessionMicrophone(*session, false, "send_failed");
  return "send_failed";
}

void GuiRuntime::StopSessionMicrophone(RemoteSession& session, bool notify_peer,
                                        const char* reason) {
  uint32_t request = 0;
  {
    std::lock_guard lock(microphone_mutex_);
    if (microphone_capture_.session.lock().get() == &session) {
      if (microphone_capture_.stream) SDL_DestroyAudioStream(microphone_capture_.stream);
      request = microphone_capture_.request;
      microphone_capture_ = {};
      session.microphone_pending_ = false;
      session.microphone_active_ = false;
      session.microphone_error_ = reason;
    }
  }
  if (request && notify_peer) SendMicrophoneControl(session, request, false);
}

void GuiRuntime::HandleMicrophoneStatus(RemoteSession& session, MicrophoneMessage message) {
  std::lock_guard lock(microphone_mutex_);
  auto& capture = microphone_capture_;
  if (message.id != capture.request || capture.session.lock().get() != &session) return;
  switch (message.reply) {
    case MicrophoneReply::ready:
      if (!capture.received_ready) {
        capture.received_ready = true;
        capture.deadline_ms = SDL_GetTicks() + kVoiceTimeoutMs;
      }
      return;
    case MicrophoneReply::playing:
      if (!capture.sent_probe) return;
      capture.receiver_played = true;
      if (capture.sent_capture) {
        session.microphone_pending_ = false;
        session.microphone_active_ = true;
        capture.deadline_ms = SDL_GetTicks() + kVoiceTimeoutMs;
      }
      return;
    default:
      if (capture.stream) SDL_DestroyAudioStream(capture.stream);
      capture = {};
      session.microphone_pending_ = false;
      session.microphone_active_ = false;
      session.microphone_error_ = MicrophoneReplyError(message.reply);
  }
}

#ifdef _WIN32
const char* GuiRuntime::CableWarning() const {
  switch (microphone_cable_warning_.load()) {
    case voice::CableBlock::input_muted: return "host_cable_input_muted";
    case voice::CableBlock::input: return "host_cable_input_silent";
    case voice::CableBlock::output: return "host_cable_output_silent";
    case voice::CableBlock::application: return "host_cable_app_silent";
    default: return nullptr;
  }
}

bool GuiRuntime::UnmuteCableInputFromSettings() {
  if (!microphone_playback_allowed_ || unattended_host_ || managed_host_frontend_ ||
      microphone_cable_warning_.load() != voice::CableBlock::input_muted ||
      !VoiceDestination() || !voice::UnmuteCableInput()) return false;
  std::lock_guard lock(microphone_mutex_);
  microphone_cable_warning_.store(voice::CableBlock::none);
  microphone_cable_.Begin();
  return true;
}
#endif

void GuiRuntime::PollSessionMicrophone() {
#ifdef _WIN32
  {
    std::unique_lock lock(microphone_mutex_);
    auto& playback = microphone_playback_;
    if (microphone_playback_allowed_ && !unattended_host_ &&
        (playback.stream || microphone_cable_warning_.load() != voice::CableBlock::none)) {
      const auto block = microphone_cable_.Poll(SDL_GetTicks(), voice::CheckCableLevels);
      if (microphone_cable_.Checked()) {
        const auto latest = microphone_cable_.Last();
        if (microphone_cable_warning_.exchange(latest) != latest) microphone_cable_dirty_ = true;
      }
      if (playback.stream && block != voice::CableBlock::none) {
        const auto id = playback.id;
        const auto request = playback.request;
        const auto reply = block == voice::CableBlock::input || block == voice::CableBlock::input_muted
                               ? MicrophoneReply::cable_input_silent :
                           block == voice::CableBlock::output ? MicrophoneReply::cable_output_silent :
                           MicrophoneReply::cable_app_silent;
        SDL_DestroyAudioStream(playback.stream);
        playback = {};
        lock.unlock();
        SendMicrophoneStatus(id, request, reply);
        return;
      }
    }
  }
#endif
  std::shared_ptr<RemoteSession> session;
  const char* error = nullptr;
  {
    // Teardown never needs to drain a capture callback. Read only the newest
    // few complete 10 ms frames, and stop rather than buffer during failure.
    std::lock_guard lock(microphone_mutex_);
    auto& playback = microphone_playback_;
    if (playback.stream && SDL_GetTicks() >= playback.deadline_ms) {
      SDL_DestroyAudioStream(playback.stream);
      playback = {};
    }
    auto& capture = microphone_capture_;
    session = capture.session.lock();
    if (!session) {
      if (capture.stream) SDL_DestroyAudioStream(capture.stream);
      capture = {};
      return;
    }
    if (!CanSendMicrophone(*session)) {
      error = "microphone_not_allowed";
    } else if (!session->host_microphone_allowed_) {
      error = "host_microphone_disabled";
    } else if (SDL_GetTicks() >= capture.deadline_ms) {
      error = capture.received_ready ? "microphone_no_audio" : "host_microphone_no_reply";
    } else if (capture.receiver_played && !capture.stream) {
      error = MicrophoneInputUnavailable();
      if (!error) {
        capture.stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_RECORDING,
                                                   &kVoiceStereo, nullptr, nullptr);
        if (!capture.stream || !SDL_ResumeAudioStreamDevice(capture.stream))
          error = "microphone_open_failed";
      }
    }
  }
  if (error) {
    StopSessionMicrophone(*session, true, error);
    return;
  }
  {
    // Pin the peer against UI and transport teardown while the samples are lent.
    std::shared_lock peer_lock(remote_sessions_mutex_);
    std::lock_guard lock(microphone_mutex_);
    auto& capture = microphone_capture_;
    if (capture.session.lock() != session || !capture.received_ready || !session->peer_ || !session->peer_events_ ||
        !session->peer_events_->DataAllowed() || !CanSendMicrophone(*session)) return;
    const auto target = session->peer_events_->WireId(session->remote_id_);
    constexpr int kFrameBytes = 2 * kMonoFrameBytes;
    const auto send = [&](const int16_t* samples) {
      MiniRtcAudioFrame frame{reinterpret_cast<const char*>(samples), kFrameBytes, 0};
      return MiniRtcSendAudioFrameToPeer(session->peer_, &frame, kMicrophoneStream,
                                        target.data(), target.size()) == 0;
    };
    if (!capture.stream) {
      // Prove the encrypted audio stream reaches the host's running output.
      // Input stays closed throughout this silence-only probe.
      static constexpr std::array<int16_t, kFrameBytes / sizeof(int16_t)> silence{};
      const auto now = SDL_GetTicks();
      if (now < capture.next_probe_ms) return;
      capture.next_probe_ms = now + 10;
      if (send(silence.data())) capture.sent_probe = true;
      else error = "microphone_send_failed";
    } else {
      int available = SDL_GetAudioStreamAvailable(capture.stream);
      if (available > 10 * kFrameBytes) {
        SDL_ClearAudioStream(capture.stream);
        return;
      }
      if (available < 0) error = "microphone_open_failed";
      std::array<int16_t, kFrameBytes / sizeof(int16_t)> pcm;
      while (available >= kFrameBytes && CanSendMicrophone(*session)) {
        if (SDL_GetAudioStreamData(capture.stream, pcm.data(), kFrameBytes) != kFrameBytes) break;
        if (!send(pcm.data())) {
          error = "microphone_send_failed";
          break;
        }
        capture.sent_capture = true;
        available -= kFrameBytes;
      }
    }
  }
  if (error) StopSessionMicrophone(*session, true, error);
}

void GuiRuntime::NoteMicrophoneRoute(const std::string& id, PeerEventHandler* source, bool secure) {
  if (!secure) {
    WithdrawMicrophonePlayback(id, source);
    return;
  }
  if (!IsAuthorizedController(id)) return;
  const auto events = ControllerEvents(id);
  if (events.get() != source) return;
  std::lock_guard lock(microphone_mutex_);
  microphone_secure_routes_[id] = events;
}

void GuiRuntime::SetMicrophonePlaybackAllowed(bool enabled) {
  microphone_playback_allowed_ = enabled;
#ifdef _WIN32
  {
    std::lock_guard lock(microphone_mutex_);
    microphone_cable_warning_.store(voice::CableBlock::none);
    microphone_cable_.Begin();
  }
#endif
  if (!enabled) WithdrawMicrophonePlayback();
  for (const auto& id : ConnectedControllers()) AnnounceHostCapabilities(id);
}

void GuiRuntime::HandleMicrophoneRequest(const std::string& id, PeerEventHandler* source,
                                          MicrophoneMessage message) {
  if ((managed_host_frontend_ && !source->IsDirect()) || unattended_host_ ||
      !IncomingAssistanceAllowed() || !IsAuthorizedController(id)) return;
  const auto events = ControllerEvents(id);
  if (events.get() != source || (message.enable && !CanReceiveVoice(id))) return;
  MicrophoneReply reply = MicrophoneReply::off;
  {
    std::lock_guard lock(microphone_mutex_);
    auto& playback = microphone_playback_;
    const auto now = SDL_GetTicks();
    if (playback.stream && playback.deadline_ms <= now) {
      SDL_DestroyAudioStream(playback.stream);
      playback = {};
    }
    // A replacement transport with the same display ID cannot inherit the
    // old transport's output reservation or block its fresh consent request.
    if (playback.stream && playback.id == id && playback.source != events) {
      SDL_DestroyAudioStream(playback.stream);
      playback = {};
    }
    if (!message.enable) {
      if (playback.id != id || playback.source.get() != source || playback.request != message.id)
        return;
      SDL_DestroyAudioStream(playback.stream);
      playback = {};
    } else if (!microphone_playback_allowed_) {
      reply = MicrophoneReply::disabled;
    } else if (const auto route = microphone_secure_routes_.find(id);
               route == microphone_secure_routes_.end() || route->second.lock() != events) {
      reply = MicrophoneReply::not_allowed;
    } else if (playback.stream || !microphone_capture_.session.expired()) {
      reply = MicrophoneReply::busy;
    } else if (MicrophonePlaybackUnavailable()) {
      reply = MicrophoneReply::no_output;
    } else {
      const auto destination = VoiceDestination();
      auto* stream = destination ? SDL_OpenAudioDeviceStream(
          destination, &kVoiceStereo, nullptr, nullptr) : nullptr;
      if (stream && SDL_ResumeAudioStreamDevice(stream)) {
        playback = {id, events, stream, message.id, SDL_GetTicks() + kVoiceTimeoutMs, 0};
#ifdef _WIN32
        playback.destination = destination;
        playback.next_check_ms = SDL_GetTicks() + 500;
        microphone_cable_.Begin();
#endif
        reply = MicrophoneReply::ready;
      } else {
        if (stream) SDL_DestroyAudioStream(stream);
        reply = MicrophoneReply::no_output;
      }
    }
  }
  SendMicrophoneStatus(id, message.id, reply);
}

void GuiRuntime::ReceiveMicrophone(const std::string& id, PeerEventHandler* source,
                                    const char* pcm, size_t size) {
  if (!microphone_playback_allowed_ || !IncomingAssistanceAllowed() ||
      (size != kMonoFrameBytes && size != 2 * kMonoFrameBytes) ||
      !IsAuthorizedController(id) || !CanReceiveVoice(id)) return;
  uint32_t request = 0;
  auto reply = MicrophoneReply::playing;
  {
    std::lock_guard lock(microphone_mutex_);
    auto& playback = microphone_playback_;
    if (!playback.stream || playback.source.get() != source || playback.id != id) return;
    const auto now = SDL_GetTicks();
    const auto route = microphone_secure_routes_.find(id);
    if (playback.deadline_ms <= now || !microphone_playback_allowed_ ||
        route == microphone_secure_routes_.end() || route->second.lock().get() != source) return;
    SDL_AudioSpec input{};
    const auto& spec = size == kMonoFrameBytes ? kVoiceMono : kVoiceStereo;
    const bool bound = SDL_GetAudioStreamFormat(playback.stream, &input, nullptr) &&
        (input.channels == spec.channels || SDL_SetAudioStreamFormat(playback.stream, &spec, nullptr));
    const int queued = SDL_GetAudioStreamQueued(playback.stream);
    bool drained = queued >= 0 && queued < playback.last_queued;
#ifdef _WIN32
    // The initial probe contains silence only. Don't tell the controller
    // to open its real microphone until this cable has passed its check.
    drained = drained && microphone_cable_.Checked();
#endif
    bool connected = true;
#ifdef _WIN32
    if (now >= playback.next_check_ms) {
      connected = playback.destination == VoiceDestination();
      playback.next_check_ms = now + 500;
    }
#endif
    if (!connected || !bound || queued < 0 || !HasPhysicalAudio() ||
        SDL_AudioDevicePaused(SDL_GetAudioStreamDevice(playback.stream)) ||
        queued > 30 * static_cast<int>(size) ||
        !SDL_PutAudioStreamData(playback.stream, pcm, static_cast<int>(size))) {
      request = playback.request;
      SDL_DestroyAudioStream(playback.stream);
      playback = {};
      reply = MicrophoneReply::no_output;
    } else {
      playback.last_queued = queued + static_cast<int>(size);
      playback.deadline_ms = now + kVoiceTimeoutMs;
#ifndef _WIN32
      // Loopback capture can include playback from our own process. Do not
      // echo it back to the sender or leak it to other connected viewers.
      suppress_system_audio_until_ms_ = now + 500;
#endif
      if (drained && (!playback.last_report_ms || now - playback.last_report_ms >= kReportIntervalMs)) {
        playback.last_report_ms = now;
        request = playback.request;
      }
    }
  }
  if (request) SendMicrophoneStatus(id, request, reply);
}

void GuiRuntime::WithdrawMicrophonePlayback(const std::string& id, PeerEventHandler* source) {
  std::lock_guard lock(microphone_mutex_);
  if (id.empty()) microphone_secure_routes_.clear();
  else if (const auto route = microphone_secure_routes_.find(id);
           route != microphone_secure_routes_.end() &&
           (!source || route->second.lock().get() == source)) microphone_secure_routes_.erase(route);
  if (!microphone_playback_.stream || (!id.empty() && microphone_playback_.id != id) ||
      (source && microphone_playback_.source.get() != source)) return;
  SDL_DestroyAudioStream(microphone_playback_.stream);
  microphone_playback_ = {};
}

bool GuiRuntime::SuppressSystemAudioForVoice() const {
  return SDL_GetTicks() < suppress_system_audio_until_ms_.load();
}

}  // namespace crossdesk
