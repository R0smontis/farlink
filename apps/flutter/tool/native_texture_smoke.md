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
4. **Unregister**: the right-hand preview deliberately keeps the retired
   Flutter texture ID mounted. It should become blank. **Register** again and
   verify that the intended fixture appears, regardless of whether the engine
   reused the numeric texture ID.
5. **Race producer + unregister**: a finite secondary Dart isolate calls the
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
rapid callbacks.
It can run on Linux and does not validate native GPU upload on either desktop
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
