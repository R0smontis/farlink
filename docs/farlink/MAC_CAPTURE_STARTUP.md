# Measuring macOS capture startup

These local diagnostics measure the host's ScreenCaptureKit native start, not
total connection time, encoder latency, or the first frame visible to a
controller. Use them before changing the native-start or no-frame watchdogs.

## Run a comparison

1. Put the same timing hook in both builds. On the same macOS host, launch each
   Farlink app executable with `FARLINK_SCK_STARTUP_TIMING=1`. Set it in the
   launching process's environment, not after the app has started. Keep Screen
   Recording authorization in place; permission dialogs are not benchmark
   samples. The default unset value keeps this diagnostic disabled.
2. Use the same selected display and size, connected client, capture cursor
   settings, resolution/refresh, and macOS session. Compare at least 20 matched
   attempts per condition. For process starts, capture once per launch. For warm
   stop/start, disconnect all controllers, wait for the capture stream to stop,
   then reconnect. A connection reusing a still-running stream does not start a
   new measurement. Use the same restart cadence for both builds, keep cold and
   warm samples separate, and include timeouts in the overall comparison.
3. Keep physical screens, existing virtual-screen reuse, and first provisioning
   on genuinely headless hosts in separate groups. The timing flag does not
   create a display. For virtual-screen configuration see
   [the Farlink fork notes](../FORK_CHANGES.md). On affected macOS 27 builds, an
   explicitly created virtual screen can persist until logout/reboot; don't
   repeatedly create displays to gather samples on a production desktop.
4. Copy each run's new timing lines into its own local file, for example
   `baseline-warm.log` and `candidate-warm.log`. Standard macOS app logs are in
   `~/Library/Logs/Farlink` and rotate/reuse files across launches, so don't include
   pre-existing lines or combine conditions. You need only the
   `SCK startup:` lines, not the full application log.

```sh
python3 scripts/sck_startup_report.py baseline-warm.log candidate-warm.log
```

## Read the report

- Time zero is Farlink issuing
  [`startCaptureWithCompletionHandler:`](https://developer.apple.com/documentation/screencapturekit/scstream/startcapture%28completionhandler%3A%29?language=objc).
  This excludes process startup, virtual-display provisioning, content/window
  enumeration and native filter/stream creation.
- `completion_us` is when Farlink handles a successful native completion.
  `first_frame_us` is when Farlink accepts its first complete valid buffer for
  that stream, before calling downstream. The two run on separate queues, so
  `completion_to_first_frame_ms` can be negative.
- `ready` means both milestones were seen. Recovery/stop before both is captured
  separately (missing milestones are `-1`). Report ready, recovery, and stop
  counts together; success-only medians and nearest-rank p95 don't characterize
  a workload that frequently fails. A process terminated without closing
  capture, or a failure before the native start call, has no terminal line
  here. Keep those failures separately, using host logs and attempted run counts.
- Normal filter changes, monitor switches on an already running stream,
  the renderer and the encoder do not affect what this diagnostic measures.

The timing log contains only the local attempt generation, outcome and
durations; it does not write display names, session identifiers, or frames.

## Check the parser and timing state locally

```sh
c++ -std=c++17 -Wall -Wextra -Werror -pedantic \
  -I apps/desktop/src/platform/macos/screen_capturer \
  apps/desktop/tests/mac_capture_startup_timing_test.cpp -o /tmp/farlink-sck-starts
/tmp/farlink-sck-starts
python3 -B apps/desktop/tests/test_sck_startup_report.py
```
