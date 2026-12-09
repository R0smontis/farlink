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

## Opt in to observe a live, manual resize

On a spare Windows desktop and a known, already attached display, run:

```powershell
xmake r windows_gdi_capture_lifecycle_probe --run --watch-mode-change
```

Wait for `Watching Display1` and note its original resolution. In Windows
Settings, manually change only that same primary display to a supported
resolution with a different frame extent, then confirm it as usual. Do not
rotate, unplug, replace, or create displays for this check. Prefer a
physical test monitor. If comparing an existing virtual display, keep it
attached throughout and run it as a separate case; never enable headless
provisioning or change the mode on the display carrying your only remote
access. When the probe exits, restore your original mode in Windows
Settings if needed. The probe issues **no mode writes or restores**.

Watch mode requires initial native/captured extents to agree, checks the
same opaque native identity around mode reads, allows 45 seconds for a
changed mode to be stable for at least 300 ms, then samples valid Display1
frame metadata for two seconds. It rejects a second mode change or
unavailable identity during the sample. It does not inspect pixels.

- `mode_watch,old_size_sustained,old,new,old_frames,new_frames,other,invalid`
  and exit 1 means old-size frames persist over at least one second in the
  stable window, with no new-size frames.
- `new_size_sustained` and exit 0 means the reverse. There must be correct
  new-size frames spanning at least one second and no old-size frames.
- Exit 2 means inconclusive: e.g. identity temporarily unavailable, no stable
  resize, mode changes again, no frames, mixed sizes, invalid metadata or
  too brief a sample. A raw resolution change that rounds to the same even
  GDI capture size is also inconclusive.
- The result describes the standalone GDI backend, not what the full host
  does if it automatically replaces that backend on a topology change.

## Count native mode calls on a recorded-preference reconnect

Do this **separately** from the resize observer and any latency capture.
Use the actual locally authorized Windows x64 Farlink host and a
controller that supports recording a display resolution preference. A
plain monitor-slot menu does not necessarily send such a preference.
Make two single-reconnect trials with the same physical display identity:
already at its preferred resolution, and at a different supported mode.
Note when the reconnect starts and when native mode handling finishes.
The host follows its normal resolution/restore flow; no debugger command
changes a display setting.

With the host's matching PDBs loaded in
[WinDbg](https://learn.microsoft.com/en-us/windows-hardware/drivers/debugger/getting-started-with-windbg),
pause the host and set a
[logging breakpoint](https://learn.microsoft.com/en-us/windows-hardware/drivers/debuggercmds/bp--bu--bm--set-breakpoint)
on the wide native API. In a fresh debugger session with breakpoint 7
unused:

```text
x user32!EnumDisplaySettingsW
.logopen /t mode-enum-count.txt
bu7 user32!EnumDisplaySettingsW ".echo FARLINK_MODE_ENUM; r edx; k 8; gc"
g
```

If the API breakpoint does not resolve or matching caller symbols are
unavailable, mark the result inconclusive. Break again after the scope has
finished. Clear that breakpoint with `bc 7`, close the log with
`.logclose`, and detach with `qd`. Keep only the run's relevant stack groups
from recorded-preference handling, not unrelated capability polling,
ordinary mode changes or disconnect restoration. For the Windows x64 ABI,
`edx` is the mode index at API entry: `ffffffff` is the current-mode query;
nonnegative indices are mode enumeration (including index zero and the
final unsuccessful probe). The marker is one API call, not one mode or
one full enumeration.

Compare counts and stack groups across the two trials. A logging
breakpoint can slow startup or change its readiness/timeout behavior, so
do not use those runs for elapsed-time claims. Validate any observed
timing impact with separate, uninstrumented runs.
