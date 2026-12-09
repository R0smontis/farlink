# Fork Changes

**Farlink** is a modified version of **CrossDesk** (<https://github.com/kunkundi/crossdesk>),
forked at upstream base commit `0551055` (`[fix] migrate legacy autostart settings on upgrade, refs #242`).
Fork modification date range: **2026-11-25 – 2026-11-30**.

This file is the prominent notice of modification required by the GNU General Public
License v3 §5(a) (and, for the bundled `deps/submodules/minirtc`, the GNU Lesser General
Public License v3 §5(a), which inherits the same clause). It records that this work has
been modified relative to the upstream project, gives the relevant dates, and summarizes
the nature of the changes. The authoritative, line-level detail is the git history of this
repository (fork commits are prefixed `[feat]` / `[fix]` / `[chore]` / `[test]`).

The bundled media library `deps/submodules/minirtc` is itself a modified version of
<https://github.com/kunkundi/minirtc>; see `deps/submodules/minirtc/docs/FORK_CHANGES.md`.

## Desktop distribution and recent connections

- Release notes live on GitHub. The clients no longer download an announcement catalog or open a release bulletin after installation.
- IP mode now shows saved device cards below Recent Connections. The discovered hostnames and addresses beside the heading have been removed.
- Saved IP connections compare the saved endpoint with a discovered physical route after checking the candidate's TLS certificate. Advanced settings can disable this comparison or set the Device ID connection policy. A manually entered IP is used as supplied.
- Desktop connection failures offer Retry and Cancel. Password prompts are reserved for authentication.
- Paired desktop peers can exchange quick-connect entries through an authenticated session. Each device can disable discovery. A shortcut still requires the target's usual credentials.
- Windows setup installs under `%LOCALAPPDATA%\Programs\Farlink` with a stable Inno Setup AppId, a Start menu shortcut, an optional desktop shortcut and a current-user uninstall entry. Upgrades and uninstall preserve `data`, `logs` and older versioned folders. Service registration and driver installation are separate steps.

## Desktop session controls

- Controllers and compatible hosts negotiate Smart, Controller or Host Mouse while the stream runs. Relative clicks preserve the host cursor position.
- The control center offers a live receive-side stall compensation switch, per-device Windows/macOS keyboard settings, a lockable network overlay, and a local zoom and pan mode with remote input disabled.
- Advanced settings store the initial network-overlay visibility, named layouts, stall compensation and default pointer and bitrate modes. Login starts can keep the main window in the tray. Interactive launches show the window.
- With stall compensation enabled, interactive desktop sessions on a capable host also reduce the encoded long edge to 1920 then 1280 pixels after sustained video loss. Fifteen healthy reports restore one step. The desktop keeps its display mode.
- The watch button in the session title bar and beside the fullscreen control switches input mode without reconnecting. The network overlay shows the negotiated direct or relayed connection mode.
- Disconnecting no longer locks the host desktop. Manual lock commands and operating-system policies are unchanged.
- In overlay edit mode, drag the body to move or drag any edge or corner to resize while keeping the opposite edge fixed. Mouse-mode values and submenu arrows have separate space.
- On compatible Windows and macOS desktops, drag files between the stream window and Explorer or Finder. A regular drag copies. A secondary drag offers Copy, Move and Cancel. The sender waits for the selected files to arrive before moving the originals.
- Windows DXGI and WGC capture FP16 scRGB on supported HDR displays and convert to SDR before cursor composition and encoding. The conversion uses the SDR white level of the selected monitor.

## Stream scheduling and statistics

- HUD RTT uses a median of three valid reports and expires after three seconds without a new sample. Raw RTT and frame-gap diagnostics are unchanged.
- The bundled MiniRTC applies bitrate changes with the next encoded frame rather than competing with frame admission. Receive bitrate counts each video RTP arrival once.
- macOS presents through the render queue by default. Set `FARLINK_METAL_PACING=displaylink` to use vsync-driven drawable acquisition; that path now stays active through brief gaps and pauses after 75 ms of inactivity.
- macOS keeps a second decoded frame in the existing Metal slots during short bursts. It presents fresh frames in arrival order, favors the newer frame once the older one has waited over 12 ms, and never overwrites a frame in use by the GPU.
- `FARLINK_FRAME_DIAGNOSTICS=1` includes five-second decode arrival, drawable wait and presentation timing windows in the controller's release log.
- Session metrics include the mean time from a clock-mapped capture to actual presentation and the number of calibrated samples. Missing clock calibration leaves this value unavailable.
- The Windows portable executable embeds the current-user manifest and UTF-8 active code page. The release test inspects the activation contexts of the built application and session helper.

## Operational decoupling from upstream (2026-11-28)

A dedicated wave on 2026-11-28 removed all upstream operational wiring:

- **Upstream self-update channel removed** — the `updater/` and `version_checker/`
  source trees, the `crossdesk_updater` xmake target, the `CROSSDESK_ENABLE_UPDATER`
  and `CROSSDESK_UPDATE_PUBLIC_KEY` options, the slint update UI (check/install/retry
  dialogs, about-panel banner, menu badges), and the legacy NSIS installer and
  unattended-upgrade path were deleted. No configuration reaches
  `version.crossdesk.cn` or `downloads.crossdesk.cn`.
  Mobile update checks (Android/iOS/HarmonyOS) no longer perform network requests.
  Starting in `v1.7.7-beta.6`, desktop clients check this fork’s GitHub Releases and open the matching release page on request.
- **Default signalling server emptied** — fresh profiles no longer register with
  upstream's `api.crossdesk.cn:9099`. The fork operates no infrastructure; users
  configure a self-hosted server in Settings or use serverless LAN direct connect.
- **Product naming unified to Farlink** — binaries, xmake targets (`farlink`,
  `farlink_service`, …), the Windows service (`FarlinkService`) with its pipes,
  kernel objects and registry keys, packaging (Windows installer, deb/pkg), XDG ids, log file
  names, OS-visible strings and the automation protocol token are renamed.
  Internal identifiers (`namespace crossdesk`, datachannel wire tokens) are
  unchanged; upstream copyright attribution is retained throughout.

## Summary of modifications

The fork extends upstream CrossDesk across these independent areas:

- **High frame-rate capture/encode** — frame-rate tiers beyond 60 fps (30/60/90/120/144)
  negotiated via a new `supports_high_fps` wire capability, a GPU-native CVPixelBuffer
  scaler, encoder-throughput-driven adaptation, and per-cause frame-drop accounting.
- **macOS HEVC true color** — the stream-window `4:4:4` switch persists the host's
  capture preference. New peers negotiate chroma at connection time; ScreenCaptureKit
  can change format without restarting. Metal samples 8- and 10-bit 4:4:4 frames
  directly; they have no CPU NV12 preview or fallback. The default remains 4:2:0.
- **Game / relative-mouse input mode** — a captured-mouse mode for remote gaming with
  relative-mouse injection, negotiated via a new `supports_relative_mouse` wire capability.
- **Bounded audio jitter buffer** — a receive-side jitter buffer with reorder absorption
  and output trimming for the audio path.
- **Stereo audio (D11)** — 48 kHz stereo Opus capture/playback with backward-compatible
  SDP negotiation, mono legacy fallback, mono downmix fan-out for mixed-peer sessions,
  and DTX; proven by an in-process stereo round-trip test.
- **Adaptive video playout (D4)** — a jitter-buffered video playout path in the bundled
  minirtc that smooths inter-presentation timing under jitter; the live target delays are
  surfaced in the stream stats overlay.
- **Static-screenshare power saving (D5)** — an allocation-free 0 Hz frame detector in the
  bundled minirtc that idles the encoder on static screens and wakes on change.
- **Loss-aware congestion recovery (D3)** — binary-band RTX duplicate suppression with a
  per-packet cap, a continuous 1%-quantized FEC protection curve with a 35% heavy ceiling,
  and a FIR minimum-interval throttle in the bundled minirtc.
- **Host screen-lock awareness** — the host pauses video forwarding while its screen is
  locked and forces an IDR on unlock so the viewer recovers immediately.
- **Live QoE overlay and redacted diagnostic export (D8)** — the stream stats overlay now
  renders the live D8 quality-of-experience metrics, and the diagnostic bundle export is
  redacted with a live session summary and a stream-window action.
- **macOS input ergonomics** — side-aware modifier tracking, modifier tap recovery, a
  shortcut policy, and a chord-leak fix for the macOS input path.
- **Session observability and encoder cold-start priming** — machine-readable session
  metrics (per-second fps histogram, resolution series, network samples, session-cumulative
  inter-presentation gap), a non-interactive `--lan-connect` direct-connect entry that keeps
  the password out of the command line, and hardware encoder priming in the bundled minirtc
  (see its own `docs/FORK_CHANGES.md`).
- **LAN discovery (D7b)** uses UDP broadcasts and multicast beacons in the portable LAN layer (`network/lan/lan_discovery`) with Windows (`Ws2_32`/`Iphlpapi`) and POSIX backends.
- **4 MiB UDP socket buffers (D7a)** — the bundled minirtc's libnice is patched to request
  4 MiB UDP send/receive buffers (best-effort, clamped by the OS ceiling), reducing
  kernel-level packet drops on high-bitrate high-frame-rate sessions.
- **Dynamic high-FPS degradation ladder (D6a)** — when bandwidth or encoder pressure
  forces degradation, the bundled minirtc now steps the per-stream frame-rate cap down
  (toward 96/60/48) *before* lowering spatial resolution, preserving razor-sharp native
  pixels on high-FPS screen content; see `deps/submodules/minirtc/docs/FORK_CHANGES.md`.
- **macOS hardware HEVC 4:4:4 10-bit true color (D10)** — end-to-end 4:4:4 10-bit HEVC on
  Apple Silicon: ScreenCaptureKit captures `xf44`, a Metal RG16 full-range shader renders
  it without a CPU NV12 fallback, and a `Color 4:2:0 / 4:4:4` toggle in the stream window
  persists the host preference. Chroma is negotiated at connection time
  (`a=x-minirtc-video-444:1`); peers that do not advertise it fall back to 4:2:0. Default
  remains 4:2:0.
- **Discreet wallpaper privacy cover (W3D)** — the privacy screen can now imitate the
  host's own desktop picture instead of an obvious branded/black cover, so bystanders
  see nothing unusual while ScreenCaptureKit keeps capturing the real desktop for the
  remote controller (the cover windows stay excluded exactly as before). A new
  cross-platform `PrivacyCoverStyle` (`branded` / `black` / `wallpaper`) persists in
  `config.ini` as `privacy_cover_style`; pre-style profiles carrying only
  `privacy_black_screen` migrate exactly, and the legacy boolean stays in sync for
  downgraded builds. On macOS the per-screen wallpaper loads through the public
  `NSWorkspace` API with aspect-fill center-crop scaling matching the macOS desktop and
  a calm dark-slate gradient fallback; the instant local `Control+Option+Shift+Esc`
  recovery chord is untouched and works identically in every style. Windows keeps its
  high-band cover and maps the wallpaper choice to the branded fallback; Linux is
  gamma-black only, as before. The default remains the branded cover.
- **High-bitrate ceiling and evidence-tuned start (D2)** — the bundled minirtc's
  network/encoder bitrate ceilings rise to 80/100 Mbps (env-overridable via
  `MINIRTC_MAX_NETWORK_BITRATE_BPS` / `MINIRTC_MAX_ENCODER_BITRATE_BPS`) and the direct
  session start bitrate defaults to 8 Mbps instead of 2.5 Mbps, eliminating the slow
  congestion-control ramp on modern LAN/Wi-Fi paths; A/B evidence in `wan/D2_BITRATE_AB.md`.
- **Bidirectional image clipboard sync (W3B)** — copying a screenshot or image on either
  endpoint pastes straight into remote applications. A new `supports_clipboard_image`
  capability gates chunked binary frames on the existing reliable clipboard stream
  (magic-prefixed so legacy text peers never see them): 32 KiB chunks with out-of-order
  reassembly, a hard 8 MiB compressed-PNG safety cap, 15 s stale-transfer eviction,
  cancel frames, duplicate suppression and FNV-1a echo control. PNG/TIFF on macOS,
  cross-platform tests in `clipboard_image_wire_test` / `clipboard_image_mac_test`.
- **Opt-in macOS virtual display (W3C)** — a runtime-resolved RAII wrapper for Apple's
  private `CGVirtualDisplay` SPI enables headless capture provisioning behind
  `FARLINK_MAC_VIRTUAL_DISPLAY=1`. Optionally set
  `FARLINK_MAC_VIRTUAL_DISPLAY_MODE=2560x1440` on the host before launching
  Farlink (default 1920x1080 at 60 Hz; even logical dimensions from 800x600
  through 5120x2880). Invalid explicit modes skip provisioning, not regular
  capture. Each new capture start rechecks for a headless desktop until a
  display is created; an enumeration error never counts as headless.
  The integration honestly reports two macOS 27.x
  platform defects verified on 27.2.1: teardown does not remove the display from
  WindowServer (leaked displays persist until logout) and mode switching after creation
  is immutable; the policy layer therefore provisions the correct resolution at creation
  time and never relies on teardown for correctness. Gated by
  `mac_virtual_display_policy_test`; the interactive smoke test is compile-only because
  of the teardown leak.

- **Zero-cloud Wake-on-LAN for saved devices (W4A)** — hosts advertise their
  primary station MAC inside the existing `host_info` message, strictly to
  authenticated direct-LAN controllers; controllers persist it in the
  recent-connection record. A Wake action on the recent-device card menu
  (shown only when a MAC is recorded) broadcasts the standard 102-byte magic
  packet to `255.255.255.255` plus every active IPv4 interface subnet
  broadcast address. The UI feedback states honestly that "sent" means
  on-the-wire, not yet online — whether the target machine actually wakes
  depends on its own firmware/OS wake configuration, which is outside this
  feature's control and untested here. Headless use: `--wol <mac>
  [--wol-broadcast <ip>]` sends and exits before instance acquisition so
  scripts never disturb a running UI. The v1 LAN beacon format is unchanged.

- **Encrypted loopback TCP port forwarding (W4B)** — controller-side
  `--port-forward <local>:<remote>` (repeatable, session-scoped) binds a
  loopback listener on the controller and tunnels TCP streams through the
  encrypted session's reliable data channel to a loopback destination on the
  host. Host consent is explicit and narrow: persistent consent exists only
  for cryptographically verified Ed25519 trusted devices (keyed
  `trusted/<public_key>` after a fresh-nonce proof against a pinned key);
  for unverified controllers the operator mechanism is the host-side
  `--port-forward-allow <port>[,<port>...]` process-lifetime grant, which
  applies to any authorized session of that host process while it runs (it
  is not per-remote narrowing — the implementation deliberately does not
  scope the CLI grant to one peer). Admission requires a live interactive
  encrypted session: view-only sessions never forward, and admission is
  re-evaluated per frame so losing authorization or encryption detaches the
  endpoint immediately with in-flight bytes dying in place. Reverse rules
  (`--port-forward-reverse`) bind on the accepting side only for trusted
  devices or explicit one-shot live approval. Unapproved destinations are
  refused visibly with `kErrorDenied` before any host-side socket opens;
  unreachable destinations answer `kErrorRefused`. Loopback-only at both
  ends by design — no LAN exposure is created beyond the existing session.
- **Stream control ergonomics (W4C)** — in-session bitrate cap presets
  (Auto/8M/20M/50M/80M) in the stream settings menu, per-device persisted,
  folded into the subscription `max_bitrate_bps` wire path so caps apply
  live without reconnecting (the stricter of cap and gallery allocator
  wins); stream hotkeys Ctrl+Alt+Left/Right cycling the remote display
  (wrapping) and Ctrl+Alt+F toggling fullscreen, intercepted in the input
  path with the completing key and its repeats swallowed locally; and a
  session-scoped host speaker mute toggle (capability-gated
  `supports_host_mute`) that mutes the controlled machine's physical
  default output through CoreAudio on macOS with RAII restoration of the
  exact original state — reference-counted across concurrent controllers
  so a mute can never outlive its session. Linux/Windows carry inert
  stubs that never silently half-apply.
- **Wave-5 core media upgrades (W5A/W5B in minirtc, W5C/W5D here)** — four
  independent verification-backed upgrades:
  - *W5A transport & pacer (minirtc)*: thread-safe MPMC `RingBuffer` + `Data`
    UB fix; immediate `ikcp_flush` + deadline-driven `KcpUpdateTimer` +
    event-driven `RtpDataSender` (loopback reliable one-way 9.3 ms → ~20 µs,
    ping-pong RTT 18.3 ms → ~50 µs); sub-millisecond `PacedSender` (500 µs/1 pkt
    holdback, 8 ms @60fps direct burst, RTX fast lane, FEC parity floor). Detail:
    `deps/submodules/minirtc/docs/FORK_CHANGES.md`.
  - *W5B visual quality & decoder (minirtc)*: Crisp Static Frame Refresh
    (`kQualityRefresh` + high-budget P-frame refinement), Sunshine-derived
    VideoToolbox `DataRateLimits` omission under `EnableLowLatencyRateControl` +
    infinite on-demand screen-content GOP + `EnableLTR=false` (+4.4 dB
    early-static H.264 PSNR, +1.3 dB HEVC), `RealTime` hardware decode +
    single-pass zero-intermediate-copy `CMBlockBuffer` assembly.
  - *W5C macOS async Metal + CAS + SCK*: a dedicated
    `QOS_CLASS_USER_INTERACTIVE` async Metal presentation queue decoupling
    `nextDrawable` blocking from the Slint UI/input main thread, Retina-native
    drawable sizing + envelope-clamped Contrast-Adaptive Sharpening (CAS)
    shader (−32% stroke blur width, zero halo/overshoot, `FARLINK_METAL_SHARPEN`
    override), and ScreenCaptureKit `queueDepth = 3` (`FARLINK_SCK_QUEUE_DEPTH`
    override).
  - *W5D input wire & pixel scroll*: 32-byte zero-allocation binary input
    protocol (`FIN1`, ~58× faster than JSON at ~37 ns/op vs ~2150 ns/op, 0 heap
    allocations), cumulative loss-immune relative mouse motion with
    click-boundary recovery, pixel-precise smooth macOS trackpad scrolling
    (`CGEventCreateScrollWheelEvent2` continuous pixel + 16.16 fixed-point
    deltas), and unreliable sequenced cursor-position updates.

- **Wave-6 color, presentation, decode & loss-recovery upgrades (W6A/W6B in
  minirtc, W6C/W6D here)** — four independent verification-backed upgrades:
  - *W6A zero-hop inline decode & zero-copy reassembly (minirtc)*: steady-state
    VideoToolbox frames submit inline from the network thread
    (`CanDecodeInline`/`TryDecodeInline`, exact `kMaxDecodeBacklog=2` admission,
    `MINIRTC_INLINE_DECODE=0` A/B), single-copy direct-write RTP frame
    reassembly for H.264/H.265/AV1, and end-to-end `420f` full-range BT.709
    VUI propagation/decode. Detail: `deps/submodules/minirtc/docs/FORK_CHANGES.md`.
  - *W6B wide-block RS-FEC & FEC-aware NACK (minirtc)*: NEON GF(256)
    Reed-Solomon fast path widened to `k <= 48, r <= 16`, negotiated via
    `a=x-minirtc-fec-wide:48-16` with legacy `rs-v1` bit-exact fallback
    (45-packet keyframe burst: legacy 16/4 recovers 0/10, wide 48/16 recovers
    10/10 bit-exact), plus an FEC-aware first-NACK hold-off for isolated
    1–2 packet gaps with burst bypass.
  - *W6C macOS full-range BT.709 capture + CAMetalDisplayLink*: ScreenCaptureKit
    captures `kCVPixelFormatType_420YpCbCr8BiPlanarFullRange` + ITU-R BT.709
    instead of limited-range BT.601 (the legacy path crushed 256 luma codes
    into the 220-code 16–235 studio swing and pushed sRGB reds/greens through
    the wrong matrix; `FARLINK_MAC_CAPTURE_LIMITED_601=1` restores it for A/B),
    and a dedicated `QOS_CLASS_USER_INTERACTIVE` runloop thread runs
    CAMetalDisplayLink (preferredFrameLatency 1, 60–120 Hz range, auto-pausing
    after 75 ms without a committed frame or redraw to ride out short decode gaps;
    `FARLINK_METAL_PACING=displaylink` selects it instead of the default W5C render queue).
    Measured `macos_color_and_displaylink_test`: 256/256 distinct monotonic
    output levels with max roundtrip error 0 LSB (420v+BT.601 control: 220
    levels), sRGB primaries max channel error 1 LSB, 20/20 rapid attach/detach
    stress cycles with zero leaked threads.
  - *W6D per-stage latency attribution & input fast-lane*: the D8 stream stats
    overlay/diagnostic export now attributes end-to-end latency per stage
    (network RTT / jitter-buffer target / decode / render) with a
    `ClassifyLatencyBottleneck` dominant-contributor classifier mirroring the
    reference-grade interactive budget (sub-25 ms RTT, sub-8 ms jitter, sub-6 ms
    decode, sub-10 ms render), plus a fast-lane input dispatch path. Verified
    by `stage_latency_attribution_test`.
  - *Wave-6 integration smoke defect fixes (here)*: end-to-end loopback smoke
    of the merged stack exposed three defects no unit test covered, all
    root-caused and fixed:
    (1) `CAMetalDisplayLink` created before the video layer reached the
    compositor could permanently attach to no display — valid object,
    `paused=NO` accepted, zero callbacks for the whole session, recreation
    on the same layer never recovering — presenting zero frames in ~half of
    the sessions in displaylink mode and jamming immediate-mode presentation
    behind a non-composited drawable queue; the driver is now created only
    after the view is inside the window hierarchy with layout and geometry
    applied (24 consecutive latch-up-free validation sessions, zero-time
    `presentedTime` share down from 2–8% to ~0.2%);
    (2) quit-path teardown ran the disconnect handler's
    `VideoLatencyStats::Reset()` before `LogVideoSessionSummary`, wiping the
    rolling decode/render/inter-present windows in every session — the
    summary is now emitted inside the disconnect handler before the reset
    (consume-once guards the later emission), with codec normalization and a
    1500ms codec-grace for the first-frame line;
    (3) regression test `session_teardown_ordering_test` pins the
    summary-before-reset contract. Full 2×2 loopback acceptance matrix
    (`MINIRTC_INLINE_DECODE` × `FARLINK_METAL_PACING`, ≥30s at 60fps per
    cell): presentation ratio 98.8–100%, avg presented fps 59.1–60.1, no
    zero-count second in any cell; measured pacing trade-off on the 120Hz
    panel — displaylink cadence p95_max 17ms at ~45ms decode-to-screen,
    immediate p95_max 25ms at ~21ms. Detail: `docs/FARLINK.md` §2.13.
- **Wave-7 send-path observability & privacy gates** — the Windows send-side
  observability, clipboard privacy hardening and host-mute completion wave:
  - *Windows host speaker mute backend*: `HostAudioMute` now has a real
    Windows implementation through Core Audio MMDevice +
    `IAudioEndpointVolume` on the default render endpoint
    (`platform/windows/host_audio_mute_win.cpp`), replacing the inert stub.
    The endpoint id is pinned at mute time and restore re-resolves that exact
    endpoint through `IMMDeviceEnumerator::GetDevice`, so a mid-session
    default-device switch (headphones plugged in) can never strand the
    original speaker muted nor write the state of a device never muted. All
    bookkeeping moves into the platform-independent `HostMutePolicy`
    (`common/host_audio_mute_policy.h`) so the unit test covers 100% of the
    mute/restore state machine through a mock backend. Verified by
    `host_audio_mute_test` (mock state machine + read-only hardware probe).
  - *`--view-only` / `clipboard_allowed_` clipboard gates*: the privacy
    contract that a view-only or control-off viewer session must neither
    apply clipboard content nor assemble inbound payloads is now enforced
    end-to-end. Image clipboard receive drops inbound frames when the viewer
    session's `clipboard_allowed_` is false, snapshots the input generation
    alongside the payload, and re-validates session/clipboard permission/
    generation before the deferred OS write exactly like text
    (`clipboard_image_controller.cpp`); file-offer receive drops inbound
    packets and `ApplyPendingFiles` re-checks `clipboard_allowed_` in
    addition to focus/control state (`clipboard_files_controller.cpp`).
    Sessions are preserved so regaining access resumes without a fresh
    capability negotiation; only inbound data is dropped. Verified by
    `clipboard_view_only_gate_test`.
  - *macOS render visibility & funnel counters*: the Metal renderer now
    publishes initial raster geometry, occlusion state and visibility at
    attach time (previously `visible` stayed false until the first resize,
    so the first submissions saw a stale invisible state), observes
    `NSWindowDidChangeOcclusionStateNotification` to recompute visibility
    and wake the display link on un-occlusion, and feeds zero-allocation
    atomic render-stage counters — submit/replace/busy-drop, commit,
    present-callback/presented, display-link ticks/pauses, occlusion
    transitions — emitted once per session as a companion machine-readable
    `Video render stages (controller):` funnel line
    (`metal_video_renderer.mm`, `video_latency.{h,cpp}`).
  - *Windows `port_forward_tunnel.cpp` half-close fix*: `shutdown()` on the
    write side uses winsock2's `SD_SEND` instead of the POSIX-only
    `SHUT_WR` spelling, fixing the Windows port-forward build.
  - *`lan_profile_seed_tool`*: a disposable LAN test-profile seeder that
    drives only the production identity path
    (`Identity::Load/RegisterPassword/SetPassword/SaveListenerMode` +
    `private_file`) so a seeded profile is byte-identical to what the app
    itself bootstraps — certificate and private key included. The password
    arrives on stdin and the destination must not pre-exist.
  - *misc*: macOS `@executable_path` rpath added in `targets.lua` so the
    binary resolves the bundled Slint runtime without `DYLD_*` variables
    (which macOS strips whenever a system-signed interpreter sits in the
    launch chain); `fail_encode_interposer` failure-injection harness
    exercising the zero-encoded failure-side send-stage diagnostics.
  - *minirtc side*: native-frame materialization `SetSize()` seal fix,
    `peer_connection.h` C++20/MSVC fix, video send-stage funnel + 5 s stall
    detector, WMF encoder observability — see
    `deps/submodules/minirtc/docs/FORK_CHANGES.md` (Wave-7).

## Modified upstream files

| File | Nature of change |
|------|------------------|
| `apps/desktop/src/config_center/config_center.cpp` | Defaults for high frame-rate and HEVC codec on macOS; `privacy_cover_style` persistence with legacy `privacy_black_screen` migration. |
| `apps/desktop/src/gui/application/application_state.h` | State for capability flags and game mode. |
| `apps/desktop/src/gui/application/gui_application.cpp` | Capability gating, game-mode and high-fps wiring. |
| `apps/desktop/src/gui/application/gui_application.h` | Declarations for the above. |
| `apps/desktop/src/gui/assets/localization/localization_data.h` | Regenerated localization resources. |
| `apps/desktop/src/gui/features/devices/session_device_manager.cpp` | Frame-rate capture init, audio output, mouse capture. |
| `apps/desktop/src/gui/features/devices/session_device_manager.h` | Declarations for the above. |
| `apps/desktop/src/gui/features/input/remote_input_dispatcher.cpp` | Relative-mouse input dispatch. |
| `apps/desktop/src/gui/runtime/gui_runtime.cpp` | High-fps degradation-preference wiring. |
| `apps/desktop/src/gui/runtime/gui_runtime.h` | Declarations for the above. |
| `apps/desktop/src/gui/runtime/lan_runtime.cpp` | High-fps degradation-preference wiring. |
| `apps/desktop/src/gui/runtime/peer_data_callbacks.cpp` | Parse peer capability flags, video-settings renegotiation. |
| `apps/desktop/src/gui/runtime/peer_event_handler.cpp` | Advertise/reset capability flags. |
| `apps/desktop/src/gui/runtime/remote_session.h` | Per-session capability state. |
| `apps/desktop/src/gui/ui/common.slint` | UI strings/layout for new controls. |
| `apps/desktop/src/gui/ui/stream_window.slint` | Stream-window UI wiring. |
| `apps/desktop/src/gui/ui/ui_localization.h` | UI localization binding. |
| `apps/desktop/src/app/launch_options.cpp` | Non-interactive `--lan-connect` / `--view-only` launch options. |
| `apps/desktop/src/app/launch_options.h` | Declarations for the above. |
| `apps/desktop/src/gui/rendering/video_latency.cpp` | Session-cumulative inter-presentation gap metric and machine-readable session metrics emission. |
| `apps/desktop/src/gui/rendering/video_latency.h` | Declarations for the above. |
| `apps/desktop/src/platform/macos/gui/window_drag_mac.mm` | Window-drag interaction with capture mode. |
| `apps/desktop/src/platform/macos/input/mouse/mouse_controller.cpp` | Relative-mouse control integration. |
| `apps/desktop/src/platform/macos/input/mouse/mouse_controller.h` | Declarations for the above. |
| `apps/desktop/src/platform/macos/screen_capturer/screen_capturer_sck_impl.mm` | Zero-copy capture path for high frame-rate. |
| `apps/desktop/src/privacy/privacy_backend.h` | `PrivacyCoverStyle` plumbing in `PrivacyScreenText`. |
| `apps/desktop/src/privacy/privacy_controller.cpp` | Cover-style change detection in `SetText`. |
| `apps/desktop/src/platform/macos/privacy/privacy_backend_mac.mm` | Per-screen cover style wiring. |
| `apps/desktop/src/platform/macos/privacy/privacy_cover_view.mm` | Wallpaper cover rendering with aspect-fill crop and gradient fallback. |
| `apps/desktop/src/platform/windows/privacy/privacy_band_guard.cpp` | Cross-platform cover-style mapping; wallpaper falls back to the branded cover. |
| `apps/desktop/src/platform/windows/privacy/privacy_band_ipc.h` | Band IPC enum renamed `PrivacyBandCoverStyle` for the cross-platform style type. |
| `apps/desktop/src/gui/runtime/privacy_runtime.cpp` | Cover-style sync into the privacy controller. |
| `apps/desktop/src/platform/window_drag.h` | Window-drag interface change. |
| `apps/desktop/src/platform/windows/input/mouse/mouse_controller.cpp` | Windows relative-mouse injection. |
| `apps/desktop/src/platform/windows/input/mouse/mouse_controller.h` | Declarations for the above. |
| `apps/desktop/xmake/targets.lua` | New test/harness build targets. |
| `libs/wire/include/preview_subscription.h` | Frame-rate field validation for high tiers. |
| `libs/wire/include/remote_action.h` | New capability flags in host-info message. |
| `libs/wire/src/remote_action.cpp` | Serialize/parse the new capability flags. |
| `libs/wire/tests/wire_test.cpp` | Wire round-trip test updates. |
| `localization/catalog.json` | New localized strings. |
| `xmake.lua` | Build wiring for new targets; pins `target_minver=14.0` so local macOS builds match upstream CI's deployment target (upstream passes it only as a CI flag). |
| `apps/desktop/src/platform/macos/gui/metal_video_renderer.mm` | W5C async `QOS_CLASS_USER_INTERACTIVE` Metal presentation queue decoupling `nextDrawable` from the Slint UI main thread, Retina-native drawable sizing, CAS sharpening integration. |
| `apps/desktop/src/platform/macos/gui/metal_video_renderer.h` | Declarations for the above. |
| `apps/desktop/src/platform/macos/screen_capturer/screen_capturer_sck_impl.mm` | W5C ScreenCaptureKit `queueDepth = 3` (`FARLINK_SCK_QUEUE_DEPTH` override). |
| `apps/desktop/src/gui/features/input/remote_input_dispatcher.cpp` | W5D binary `InputWire` decode dispatch, pixel-scroll accumulation, unreliable cursor updates. |
| `apps/desktop/src/gui/features/input/scroll_accumulator.h` | W5D 16.16 fixed-point fractional scroll carry. |
| `libs/wire/src/remote_action.cpp` | W5D input-wire related capability serialization. |
| `apps/desktop/src/platform/macos/input/mouse/mouse_controller.cpp` | W5D pixel-precise `CGEventCreateScrollWheelEvent2` continuous-pixel scrolling. |
| `apps/desktop/src/platform/macos/gui/metal_video_renderer.mm` | W6C `CrossDeskMetalDisplayLinkDriver` — dedicated `QOS_CLASS_USER_INTERACTIVE` runloop thread running CAMetalDisplayLink with pre-acquired drawables, idle auto-pause, latched wakeup and synchronous invalidate+join teardown. |
| `apps/desktop/src/platform/macos/screen_capturer/screen_capturer_sck_impl.mm` | W6C full-range BT.709 capture (`kCVPixelFormatType_420YpCbCr8BiPlanarFullRange` + ITU_R_709_2; `FARLINK_MAC_CAPTURE_LIMITED_601=1` restores legacy limited-range BT.601). |
| `apps/desktop/src/gui/rendering/video_latency.cpp` | W6D per-stage rolling-mean latency attribution plumbing. |
| `apps/desktop/src/gui/rendering/video_latency.h` | W6D `LatencyBottleneck` per-stage classifier (`ClassifyLatencyBottleneck`/`LatencyBottleneckName`). |
| `apps/desktop/src/gui/features/input/remote_input_dispatcher.cpp` | W6D input fast-lane dispatch path. |
| `apps/desktop/src/gui/features/input/remote_input_dispatcher.h` | Declarations for the above. |
| `apps/desktop/src/gui/features/feedback/diagnostic_export.cpp` | W6D per-stage latency attribution in the redacted diagnostic bundle. |
| `apps/desktop/src/gui/features/feedback/diagnostic_export.h` | Declarations for the above. |
| `apps/desktop/src/gui/runtime/peer_media_callbacks.cpp` | W6D per-stage latency metric feed from the decode/render pipeline. |
| `apps/desktop/src/gui/ui/stream_window.slint` | W6D taller HUD layout rendering the per-stage latency attribution rows. |
| `apps/desktop/src/common/host_audio_mute.h` | Wave-7 bookkeeping moved into the platform-independent `HostMutePolicy`; Windows backend documented. |
| `apps/desktop/src/common/host_audio_mute_stub.cpp` | Wave-7 inert backend now Linux-only; Windows has a real backend. |
| `apps/desktop/src/gui/features/clipboard/clipboard_controller.h` | Wave-7 pending-image input-generation snapshot field for stale-write rejection. |
| `apps/desktop/src/gui/features/clipboard/clipboard_files_controller.cpp` | Wave-7 `clipboard_allowed_` admission gate on inbound file-offer packets and apply. |
| `apps/desktop/src/gui/features/clipboard/clipboard_image_controller.cpp` | Wave-7 `clipboard_allowed_` receive gate plus input-generation re-validation on the deferred OS write. |
| `apps/desktop/src/gui/rendering/video_latency.cpp` | Wave-7 render-stage funnel counters emitted as a companion `Video render stages (controller):` line. |
| `apps/desktop/src/gui/rendering/video_latency.h` | Wave-7 zero-allocation atomic `RenderStages` counter block. |
| `apps/desktop/src/platform/macos/gui/metal_video_renderer.mm` | Wave-7 initial visibility/geometry publish, occlusion-state observer, render-stage counter integration. |
| `apps/desktop/src/tools/port_forward_tunnel.cpp` | Wave-7 Windows write-side half-close uses winsock2 `SD_SEND` via a `ShutdownWrite` helper. |
| `apps/desktop/xmake/targets.lua` | Wave-7 macOS `@executable_path` rpath; new wave-7 test/tool targets. |

## Added files

| File | Purpose |
|------|---------|
| `apps/desktop/src/gui/features/devices/audio_output_trim.h` | Audio output trimming helper. |
| `apps/desktop/src/gui/features/input/captured_mouse_queue.h` | Thread-safe captured-mouse event queue. |
| `apps/desktop/src/gui/features/input/game_mode_buttons.h` | Game-mode button mapping. |
| `apps/desktop/src/gui/features/input/game_mode_capture_state.h` | Game-mode capture state machine. |
| `apps/desktop/src/gui/features/input/game_mode_scale.h` | Game-mode input scaling. |
| `apps/desktop/src/platform/macos/input/mouse/mouse_capturer.h` | macOS mouse capturer interface. |
| `apps/desktop/src/platform/macos/input/mouse/mouse_capturer.mm` | macOS mouse capturer implementation. |
| `apps/desktop/src/platform/macos/input/mouse/relative_mouse_capture.h` | Relative-mouse capture helper. |
| `apps/desktop/src/platform/macos/input/mouse/relative_mouse_injection.h` | Relative-mouse injection helper. |
| `apps/desktop/tests/audio_jitter_buffer_test.cpp` | Jitter-buffer unit tests. |
| `apps/desktop/tests/audio_output_trim_test.cpp` | Audio output-trim tests. |
| `apps/desktop/tests/audio_receive_e2e_test.cpp` | In-process audio receive-path end-to-end test. |
| `apps/desktop/tests/captured_mouse_queue_test.cpp` | Captured-mouse queue tests. |
| `apps/desktop/tests/captured_mouse_queue_tsan_stress.cpp` | TSan stress test for the mouse queue. |
| `apps/desktop/tests/encode_throughput_probe.cpp` | Encoder throughput probe. |
| `apps/desktop/tests/encoder_ceiling_reprobe_test.cpp` | Encoder-ceiling re-probe policy/property test. |
| `apps/desktop/tests/frame_rate_harness.cpp` | Two-endpoint frame-rate measurement harness. |
| `apps/desktop/tests/game_mode_buttons_test.cpp` | Game-mode button tests. |
| `apps/desktop/tests/game_mode_capture_state_test.cpp` | Game-mode capture-state tests. |
| `apps/desktop/tests/game_mode_exit_ordering_test.cpp` | Game-mode exit-ordering tests. |
| `apps/desktop/tests/game_mode_input_latency_bench.cpp` | Game-mode input-latency benchmark. |
| `apps/desktop/tests/game_mode_scale_test.cpp` | Game-mode scaling tests. |
| `apps/desktop/tests/iosurface_frame_source.h` | IOSurface native-frame source (harness). |
| `apps/desktop/tests/iosurface_frame_source.mm` | IOSurface native-frame source implementation. |
| `apps/desktop/tests/macos_capture_restart_tool.mm` | Capture-restart test tool. |
| `apps/desktop/tests/macos_capture_sigkill_tool.mm` | Capture-sigkill test tool. |
| `apps/desktop/tests/macos_chord_release_tool.mm` | Chord-release test tool. |
| `apps/desktop/tests/macos_relative_mouse_edge_tool.mm` | Relative-mouse edge test tool. |
| `apps/desktop/tests/macos_relative_mouse_injection_test.cpp` | Relative-mouse injection tests. |
| `apps/desktop/tests/macos_relative_mouse_roundtrip_tool.mm` | Relative-mouse roundtrip tool. |
| `apps/desktop/tests/minirtc_direct_harness.cpp` | Direct two-peer MiniRTC harness. |
| `apps/desktop/tests/udp_shaper.cpp` | Test-only UDP bottleneck shaper for constrained-link measurement. |
| `apps/desktop/tests/udp_shaper.h` | Declarations for the UDP bottleneck shaper. |
| `apps/desktop/tests/video_toolbox_in_flight_test.cpp` | VideoToolbox in-flight contract test. |
| `libs/wire/include/video_frame_rate.h` | Frame-rate tiers and degradation-preference logic. |
| `libs/wire/tests/video_frame_rate_wire_test.cpp` | Frame-rate wire round-trip tests. |
| `apps/desktop/tests/inter_present_emission_test.cpp` | Inter-presentation gap metric emission tests. |
| `apps/desktop/tests/inter_present_gap_test.cpp` | Session-cumulative inter-presentation gap tests. |
| `apps/desktop/src/common/screen_lock_monitor.h` | Host screen-lock state monitor (lock/unlock awareness). |
| `apps/desktop/src/gui/features/feedback/diagnostic_redaction.h` | Redaction helpers for the diagnostic bundle export. |
| `apps/desktop/src/platform/macos/input/macos_modifier_key_tracker.h` | Side-aware macOS modifier-key tracker. |
| `apps/desktop/tests/audio_stereo_roundtrip_test.cpp` | D11 stereo Opus round-trip proof (separation, mono fallback, downmix, DTX, loss+jitter). |
| `apps/desktop/tests/build_identity_stub.cpp` | Build-identity stub for the redaction test. |
| `apps/desktop/tests/diagnostic_export_redaction_test.cpp` | Diagnostic export redaction/ZIP assembly tests. |
| `apps/desktop/tests/macos_modifier_key_tracker_test.cpp` | Modifier-key tracker unit tests. |
| `apps/desktop/tests/screen_lock_monitor_test.cpp` | Screen-lock monitor unit tests. |
| `apps/desktop/src/platform/macos/gui/metal_cas_shader_source.h` | W5C envelope-clamped Contrast-Adaptive Sharpening Metal shader source. |
| `apps/desktop/tests/metal_cas_renderer_test.mm` | W5C CAS shader + async renderer verification (−32% stroke blur width, zero halo/overshoot). |
| `libs/wire/include/input_wire.h` | W5D 32-byte zero-allocation binary input protocol (`FIN1`). |
| `libs/wire/tests/input_wire_test.cpp` | W5D input-wire round-trip/loss-recovery/benchmark tests. |
| `apps/desktop/tests/pixel_scroll_and_dispatcher_test.cpp` | W5D pixel-scroll fixed-point + dispatcher binary-input tests. |
| `apps/desktop/tests/macos_color_and_displaylink_test.mm` | W6C full-range BT.709 round-trip exactness (256/256 levels, 0 LSB error) + CAMetalDisplayLink lifecycle verification against the production renderer translation unit. |
| `apps/desktop/tests/stage_latency_attribution_test.cpp` | W6D per-stage latency attribution classifier and plumbing tests. |
| `apps/desktop/src/common/host_audio_mute_policy.h` | Wave-7 platform-independent host-mute bookkeeping/state-machine policy. |
| `apps/desktop/src/platform/windows/host_audio_mute_win.cpp` | Wave-7 Windows host speaker mute backend (Core Audio MMDevice + `IAudioEndpointVolume`). |
| `apps/desktop/tests/clipboard_view_only_gate_test.cpp` | Wave-7 source-invariant test asserting every view-only clipboard admission gate exists. |
| `apps/desktop/tests/fail_encode_interposer.cpp` | Wave-7 static-link failure-injection interposer for the zero-encoded failure-path harness. |
| `apps/desktop/tests/host_audio_mute_test.cpp` | Wave-7 mock-backend host-mute state-machine unit test plus read-only hardware probe. |
| `apps/desktop/tests/lan_profile_seed_tool.cpp` | Wave-7 disposable LAN test-profile seeder driving the production identity path. |
