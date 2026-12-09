# Native desktop texture smoke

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
3. **Unregister**: the right-hand preview deliberately keeps the retired
   Flutter texture ID mounted. It should become blank. **Register** again and
   verify that the intended fixture appears, regardless of whether the engine
   reused the numeric texture ID.
4. **Race producer + unregister**: a finite secondary Dart isolate calls the
   real runner video callback. Unregister starts after the first background
   frame and while that producer can still send. The harness invokes an
   additional callback after unregister returns, and waits for the old
   producer to exit before allowing re-registration. The retired rectangle
   should remain blank after activity ends. Repeat several times, confirming
   that the window still responds and re-registering shows pixels again.

A completed operation reports registration/detach progress, **not** an
automated image assertion. Confirm rendering visually; external Flutter
textures should not be judged by Dart widget-to-image snapshots. On Windows
this exercises the native packed-NV12 converter and raster lease; on macOS
it drives the IOSurface-backed packed-NV12 fallback and mailbox. It does not
inject a direct VideoToolbox CVPixelBuffer, mix old same-ID decode activity
into a new registration, or benchmark presentation latency.

## Host-only driver tests

`flutter test test/native_texture_smoke_source_test.dart` checks packed
fixture layout, real FFI trampoline arguments and input lifetime using a fake
native receiver, and delivery of all 24 callbacks from the finite producer.
It can run on Linux and does not validate native GPU upload on either desktop
platform. The existing Windows converter test and Mac mailbox test are
available separately and do not require starting this smoke app.
