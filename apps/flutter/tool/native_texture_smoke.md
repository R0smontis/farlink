# Flutter desktop native texture smoke

An opt-in Flutter entrypoint for testing the actual Windows/macOS runner and
external texture registry without a Farlink host. It is not imported by the
production app, enables no extra method channels, and starts no network or
discovery. It uses a synthetic packed NV12 source with the actual FFI callback
ABI; the opaque test handle is returned to its fake callback setter, never
dereferenced by the runner.

## Device run (Windows x64 or macOS Apple Silicon)

Build the Flutter runner's existing farlink_core prerequisite first using the
normal project setup. From the repository root where xmake is configured:

- Windows: `xmake f -y -p windows -a x64 -m release --CROSSDESK_PORTABLE=y --USE_CUDA=n`,
  then `xmake b -y farlink_core`.
- macOS: `xmake f -y -p macosx -a arm64 -m release`, then `xmake b -y farlink_core`.

From `apps/flutter`, run `flutter run -d windows -t tool/native_texture_smoke.dart`
or `flutter run -d macos -t tool/native_texture_smoke.dart`.

1. **Register**: the right-hand external texture should show all four colors
   in the same order as the left reference (exact shade is not checked).
2. **Resize + change colors**: cycle through all three source sizes (landscape,
   portrait and a width not divisible by eight), then resize the OS window and
   minimize/restore. The texture should show the new ordering without stale
   rows, stripes, freezing, or exceptions; the active texture ID need not
   change when the frame size changes.
3. **Hide texture + rapid resize burst**: keep the registration alive, take
   the Flutter `Texture` widget out of the tree, and send 97 frames from a
   secondary isolate with no timer between sends. The three sizes alternate;
   the last frame uses a unique color order that differs from the earlier
   frames and from the previous run. The fixture remounts the same texture ID
   after producer exit, without sending a new frame. Compare the right preview
   to the left reference for stale colors/rows or a blank image. Repeat and
   note whether a single **Resize + change colors** restores a stale image.
   This intentionally removes the widget consumer; it does not simulate OS
   minimization, stop the platform event loop, or force a particular Flutter
   engine repaint timeline.
4. **Arm one frame while minimized**: with the fixture registered and visible,
   press the button, then minimize manually with the OS window control. Keep
   the terminal from `flutter run` visible separately. After the console says
   `one callback returned while minimized`, restore the window yourself. A
   successful trial keeps the **same Texture widget and ID** throughout, and
   its one synthetic callback is the last submission, not a refresh sent on
   restore. Compare the restored colors to the reference. This case requires
   a plugin minimize event, native `isMinimized` before and after the one
   callback, no intervening observed restore, and a restore event at the end.
   Missing native confirmation, premature restore and missing plugin support
   are **inconclusive**, not passes. The fixture waits at most 45 s for a
   minimize event, 5 s for the producer result, and 60 s for restore. If a
   native callback is still running after producer timeout, normal controls
   stay disabled until it exits (or the smoke app is closed). If the failed
   attempt might already have sent its test color, reset with **Resize +
   change colors** and verify the visible reference before re-arming. This
   uses the same texture registration and prevents misidentifying a prior
   attempt's last color as the new one.
   Use the separate burst test for subtree removal; don't use macOS Hide (Cmd+H) or a focus switch as a substitute for
   OS minimization in this case.
5. **Unregister**: the right-hand preview deliberately keeps the retired
   Flutter texture ID mounted. It should become blank. **Register** again and
   verify that the intended fixture appears, regardless of whether the engine
   reused the numeric texture ID.
6. **Race producer + unregister**: a finite secondary Dart isolate calls the
   real runner video callback. Unregister starts after the first background
   frame and while that producer can still send. The harness invokes an
   additional callback after unregister returns, and waits for the old
   producer to exit before allowing re-registration. The retired rectangle
   should remain blank after activity ends. Repeat several times, confirming
   that the window still responds and re-registering shows pixels again.

A completed operation reports registration/detach progress or producer
callbacks returned, **not** an automated image assertion. Confirm rendering visually; external Flutter
textures should not be judged by Dart widget-to-image snapshots. On Windows
this exercises the native packed-NV12 converter and raster lease; on macOS
it drives the IOSurface-backed packed-NV12 fallback and mailbox. It does not
inject a direct VideoToolbox CVPixelBuffer, mix old same-ID decode activity
into a new registration, or benchmark presentation latency.

## Host-only driver tests

`flutter test test/native_texture_smoke_source_test.dart` checks packed
fixture layout, real FFI trampoline arguments and input lifetime using a fake
native receiver. It checks the two terminal color orders, all 24 paced
callbacks, and the ordered dimensions, byte lengths and sequences of all 97
rapid callbacks. The deterministic minimize gate also checks that native
state without the event, a duplicate send, wrong callback count and a prior
restore cannot qualify. It can run on Linux and does not validate native GPU upload on either desktop
platform. The existing Windows converter test and Mac mailbox test are
available separately and do not require starting this smoke app.


## What this measures

| Flutter runner | Existing backpressure | What the smoke can observe |
| --- | --- | --- |
| macOS | A mailbox keeps one latest buffer and at most one queued platform wake; the wake clears on the main thread, not on raster acquisition. Packed input still allocates/copies its IOSurface buffer before publication. Any independent raster/engine references are outside this bound. | The final fixture can become visible without another producer callback. The standalone Swift mailbox test can infer 999 overwritten latest-slot values and exactly one queued wake in its controlled 1,000-publish, no-drain phase. It is not an engine or display measurement. |
| Windows | Three RGBA backings are available. A frame may be dropped when no backing is writable (e.g. raster leases pin every backing); multiple leases can reference the same backing. A successful write notifies the texture registrar; the runner does not count engine notifications, outstanding leases, or pool drops. | The fixture drives the actual converter and texture callback; a stale or blank result does not distinguish a skipped final write from a delayed engine read. The standalone converter/storage test does not exercise the pool or engine lease release. |

The rapid test counts **FFI calls that returned**, not accepted frames,
replacement counts, raster requests, or presents. The production plugins have
no visibility into optical presentation or per-run lease/wake high water;
none of the smoke output claims those quantities. For a true device-latency
comparison see [the paired optical test](../../../docs/farlink/FRAME_LATENCY_VALIDATION.md).


## Visibility and CPU work in the shipping Flutter desktop app

Audit baseline: Farlink `4f35e753440e4b1c9f87b2215419c90fb553f4eb`,
`window_manager` 0.5.2, and Flutter 3.50.1 framework/engine sources
(`ae9b586f34a8443573f82ef57c3bf914a908cbf7`). The Windows candidate pins
this Flutter SDK; record the actual macOS framework version for a device
test. These are source findings, not native measurements.

- **OS minimization / hiding:** Flutter Windows'
  [lifecycle manager](https://github.com/flutter/flutter/blob/ae9b586f34a8443573f82ef57c3bf914a908cbf7/engine/src/flutter/shell/platform/windows/windows_lifecycle_manager.cc)
  tracks window show/hide (`WM_SIZE/SIZE_MINIMIZED`, `WM_SHOWWINDOW`) and focus
  separately; other visible windows can keep the app out of `hidden`. Flutter
  macOS [reports app-level occlusion and activation](https://github.com/flutter/flutter/blob/ae9b586f34a8443573f82ef57c3bf914a908cbf7/engine/src/flutter/shell/platform/darwin/macos/framework/Source/FlutterEngine.mm),
  not a visibility decision for an individual Texture. A visible but unfocused
  app can be `inactive`, not `hidden`. An OS-hide/app-hide test should keep the
  Texture in the widget tree and use its own platform evidence, separate from
  minimizing, moving the window off-screen, or covering it.
- **Widget visibility is not producer throttling:** the
  [framework scheduler](https://github.com/flutter/flutter/blob/ae9b586f34a8443573f82ef57c3bf914a908cbf7/packages/flutter/lib/src/scheduler/binding.dart)
  stops Dart frame requests when hidden but not for inactive; native
  [texture marks](https://github.com/flutter/flutter/blob/ae9b586f34a8443573f82ef57c3bf914a908cbf7/engine/src/flutter/shell/common/shell.cc)
  separately invalidate the raster texture and request a frame without
  rebuilding layers. These paths don't establish what a hidden surface will
  actually rasterize or upload. Removing a Dart Texture subtree or receiving no
  raster callbacks also doesn't detach a registered native producer.
- **Farlink doesn't use window visibility as a video switch.** The desktop
  [session view](../lib/ui/session/control_device_view.dart) keeps its Texture
  for valid connected geometry and uses focus changes to release input.
  Watch-only changes input/control, not whether there is a Texture; apparent
  “pause” via unfocus/control UI is not pausing video. Desktop registration
  and teardown follow [the session](../lib/core/farlink_controller.dart);
  the core's [interactive subscription](../../../core/farlink_core/src/farlink_core.cpp)
  does not use OS minimize, focus, or widget visibility as admission.
- **Bounded retained state is not bounded work:** Windows converts each
  accepted packed NV12 before updating the latest RGBA backing and notifying
  Flutter; its three backings bound those buffers, not CPU conversion rate.
  macOS packed input allocates/copies an IOSurface-backed buffer before
  mailbox publication; a pending wake only coalesces notification. The
  native-CVPixelBuffer branch does not do this packed conversion/copy. Neither
  adds a hidden/minimized conversion gate. Core video decode/readback may also
  run while no raster callback arrives. An existing callback cannot safely be
  suppressed just because the window is hidden: it might be the sole frame
  available on restore.

### Next device measurement

Time-box an opt-in Windows/macOS run with the same fixed-size moving source,
registration and producer duration for each condition: visible focused,
visible unfocused, subtree removed, and **separately** OS minimize/app hide.
Record actual OS state on the native platform; a visible-but-unfocused frame
is not a hidden sample. Follow with the one-shot minimize case to check
the last frame under a no-more-producer-frames restore. Keep the registration
alive; if the final fixture is blank or stale, record it before pressing
another button. A synthetic callback only establishes delivery to the
runner, not successful write or texture acquisition.

For profiling, differentiate decoded input and CoreVideoBridge materialization
(including Windows driver staging/Map), runner submission/accepted serial,
Windows NV12→RGBA or macOS packed-buffer allocation/plane copy, registry
notification, and a successful raster snapshot/upload. Use separate label
counts and CPU timing, with the existing [clock/generation contract](../../../docs/farlink/FLUTTER_TEXTURE_TRACE.md)
for concurrency; the synthetic smoke has no upstream decode or readback.
A device-only test can use Windows CPU/WPR or macOS Instruments Time Profiler
as appropriate, with explicit counters in a separate opt-in validation build
if exact event counts are needed. No per-frame log, pixel dumps or measures
of optical presentation are required for this question. This suite has no
native OS result from the current Linux run.
