# Native Windows GDI capture lifecycle check

This manual, non-default target exercises the production Windows GDI
capturer directly. It checks the scratch-surface lifecycle and CPU NV12
metadata introduced in earlier capture changes. It does not use a
network connection, UI, encoder, GPU renderer, driver installation or
display setting changes. It captures the active Windows desktop in
memory but the fixture only records frame metadata and process handle
counts, never the contents of a frame.

## Run on an interactive Windows desktop

Use a logged-in Windows desktop you are authorized to capture, with an
attached physical or existing virtual display. Do not run this on a locked,
secure-desktop, or production screen you do not expect to capture. The
probe deliberately does not exercise secure desktop capture, USBMMIDD
provisioning or hardware accelerated display backends.

In a clone with submodules, use the usual
[Windows Release build setup](../BUILD_EN.md#windows), then:

```powershell
xmake b windows_gdi_capture_lifecycle_probe
xmake r windows_gdi_capture_lifecycle_probe --run
# Only if a second display is already attached:
xmake r windows_gdi_capture_lifecycle_probe --run --switch
```

The same executable can run directly with those arguments. Without
`--run`, it only prints usage. The capture test selects the primary
enumerated slot, requests 60 fps with embedded cursor disabled, waits
up to five seconds for a valid callback, and stops the production backend
ten times. With `--switch`, it pauses, allows in-flight work to drain for
200 ms, then selects its second enumerated slot before resuming. A late
primary frame cannot satisfy the second-slot measurement. Pause is not an
atomic native acknowledgment; the fixture does not assert that absolutely
no work runs between pause and resume. It does not change the system's
primary screen or resolution. Do not add or remove a display during a run.

## Read the output

- `frame,phase,cycle,slot,result,elapsed_us`. For `start`, elapsed time
  runs from just before dispatching Start to the first correct callback.
  For `resume`, it starts after selecting a distinct slot and just before
  Resume. Cycles and slots are zero-based. `timeout` or `invalid` are
  failures. These are local host-capture times, not display/connection latency.
- `gdi_objects,cycle,active,stopped` samples
  [per-process GDI object counts](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-getguiresources)
  while the backend runs and after its capture thread is joined. A stopped
  count above the first stopped cycle fails the check as possible handle
  growth worth investigating. Active counts may differ across versions;
  this snapshot does not measure allocation rate and does not replace
  native CPU/Win32 API tracing.

To A/B, build the test fixture with both source revisions and the same
toolchain and Release configuration. Keep the monitor setup, mode,
capture phase and Windows session matched. Compare startup/resume by
phase, report failed attempts as well as elapsed times, and keep virtual
and physical cases separate. If evaluating scratch churn specifically,
also trace `CreateCompatibleDC` and `CreateDIBSection`; elapsed time
and GDI handle snapshots cannot identify those calls by themselves.
