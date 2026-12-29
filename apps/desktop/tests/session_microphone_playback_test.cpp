// SPDX-License-Identifier: GPL-3.0-only
#include "runtime/gui_runtime.h"
#include <SDL3/SDL_init.h>
#include <SDL3/SDL_timer.h>
#include <array>
#include <cstdio>
#include <cstdlib>
// This target has no transport or recording device. Outbound capture calls
// fail closed; inbound audio is the explicit synthetic PCM below.
extern "C" int MiniRtcSendAudioFrameToPeer(MiniRtcPeerPtr*, const MiniRtcAudioFrame*,
                                         const char*, const char*, size_t) { return -1; }
namespace {
void Check(bool ok, const char* reason) {
  if (ok) return;
  std::fprintf(stderr, "FAIL: %s (%s)\n", reason, SDL_GetError());
  std::exit(1);
}
}
int main() {
  using namespace crossdesk;
  Check(SDL_Init(SDL_INIT_AUDIO), "initialize real SDL audio");
  GuiRuntime runtime;
  Check(runtime.MicrophonePlaybackSupported(), "physical output driver, not dummy/disk");
  const std::string id = "silent-local-controller";
  auto first = std::make_shared<PeerEventHandler>();
  runtime.controllers[id] = first;
  const MicrophoneMessage request{17, true, MicrophoneReply::off};
  std::array<int16_t, 960> silence{};
  const auto receive = [&](PeerEventHandler* source) {
    runtime.ReceiveMicrophone(id, source, reinterpret_cast<const char*>(silence.data()), sizeof(silence));
  };
  runtime.SetMicrophonePlaybackAllowed(true);
  runtime.HandleMicrophoneRequest(id, first.get(), request);
  receive(first.get());
  Check(!runtime.microphone_playback_.stream && runtime.replies.empty(),
        "unauthorized controller cannot reserve output or queue PCM");
  runtime.authorized.insert(id);
  runtime.video = false;
  runtime.HandleMicrophoneRequest(id, first.get(), request);
  runtime.video = true;
  runtime.watch_only = true;
  runtime.HandleMicrophoneRequest(id, first.get(), request);
  Check(runtime.replies.empty() && !runtime.microphone_playback_.stream,
        "data-only and watch-only requests cannot start a voice stream");
  runtime.watch_only = false;
  runtime.HandleMicrophoneRequest(id, first.get(), request);
  Check(runtime.replies.back().reply == MicrophoneReply::not_allowed &&
        !runtime.microphone_playback_.stream, "encryption route required before playback");
  runtime.NoteMicrophoneRoute(id, first.get(), true);
  runtime.HandleMicrophoneRequest(id, first.get(), request);
  Check(runtime.microphone_playback_.stream && runtime.replies.back().reply == MicrophoneReply::ready,
        "authorized encrypted request reserves physical output");
  for (int i = 0; i < 12; ++i) {
    runtime.PollSessionMicrophone();
    receive(first.get());
    SDL_Delay(10);
  }
  bool played = false;
  for (const auto& reply : runtime.replies) played |= reply.reply == MicrophoneReply::playing;
#ifdef _WIN32
  Check(played && !runtime.SuppressSystemAudioForVoice(),
        "virtual microphone must not suppress ordinary system audio");
#else
  Check(played && runtime.SuppressSystemAudioForVoice(),
        "playing acknowledgement requires observed SDL queue consumption and suppresses echo");
#endif
  Check(runtime.microphone_playback_.stream && runtime.microphone_playback_.last_queued > 0,
        "known silent PCM reached the output queue");
  SDL_Delay(120);
  Check(SDL_GetAudioStreamQueued(runtime.microphone_playback_.stream) == 0,
        "physical speaker output consumed silence queue");
  runtime.SetMicrophonePlaybackAllowed(false);
  receive(first.get());
  Check(!runtime.microphone_playback_.stream && runtime.microphone_secure_routes_.empty(),
        "withdrawal destroys output and rejects later PCM");

  runtime.SetMicrophonePlaybackAllowed(true);
  runtime.NoteMicrophoneRoute(id, first.get(), true);
  runtime.HandleMicrophoneRequest(id, first.get(), request);
  Check(runtime.microphone_playback_.stream, "first session resumes with explicit fresh request");
  auto second = std::make_shared<PeerEventHandler>();
  runtime.controllers[id] = second;
  runtime.HandleMicrophoneRequest(id, second.get(), {18, true, MicrophoneReply::off});
  Check(!runtime.microphone_playback_.stream && runtime.replies.back().reply == MicrophoneReply::not_allowed,
        "same-ID replacement cannot inherit encrypted-route proof or old output");
  runtime.NoteMicrophoneRoute(id, first.get(), true);
  runtime.HandleMicrophoneRequest(id, second.get(), {18, true, MicrophoneReply::off});
  Check(!runtime.microphone_playback_.stream, "late old route report cannot authorize replacement");
  runtime.NoteMicrophoneRoute(id, second.get(), true);
  runtime.HandleMicrophoneRequest(id, second.get(), {18, true, MicrophoneReply::off});
  Check(runtime.microphone_playback_.stream, "new session establishes fresh route and request");
  runtime.WithdrawMicrophonePlayback(id, first.get());
  runtime.NoteMicrophoneRoute(id, first.get(), false);
  Check(runtime.microphone_playback_.stream && runtime.microphone_playback_.source == second,
        "old disconnect or insecure-route callback cannot retire successor");
  receive(first.get());
  Check(runtime.microphone_playback_.last_queued == 0, "old transport PCM is rejected");
  receive(second.get());
  Check(runtime.microphone_playback_.last_queued > 0, "replacement PCM reaches only fresh output");
  runtime.WithdrawMicrophonePlayback(id, second.get());
  Check(!runtime.microphone_playback_.stream, "current transport withdrawal retires output");
  SDL_Quit();
  std::puts("session_microphone_playback_test passed: authorization, real SDL drain, withdrawal, same-ID isolation; no input device opened");
}
