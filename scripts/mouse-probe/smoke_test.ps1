# Exercise the shipped binary on an isolated desktop as well as on a CI
# service account. Never send input to another window or register shortcuts.
$ErrorActionPreference = 'Stop'
$work = Join-Path ([IO.Path]::GetTempPath()) ("Farlink probe " + [Guid]::NewGuid())
[void](New-Item -ItemType Directory -Path $work)
$exe = Join-Path $work 'MouseProbe.exe'
Copy-Item -LiteralPath "$PSScriptRoot/MouseProbe.exe" -Destination $exe
Add-Type -AssemblyName System.IO.Compression.FileSystem
Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
public static class ProbeWindow {
    public delegate bool Callback(IntPtr hwnd, IntPtr param);
    [DllImport("user32.dll")] private static extern bool EnumThreadWindows(int tid, Callback cb, IntPtr p);
    [DllImport("user32.dll")] public static extern IntPtr GetDlgItem(IntPtr hwnd, int id);
    [DllImport("user32.dll")] public static extern bool IsWindowEnabled(IntPtr hwnd);
    [DllImport("user32.dll")] public static extern IntPtr SendMessageW(IntPtr hwnd, int msg, IntPtr wp, IntPtr lp);
    public static IntPtr FromThread(int id) {
        IntPtr window = IntPtr.Zero;
        EnumThreadWindows(id, delegate(IntPtr hwnd, IntPtr unused) {
            if (GetDlgItem(hwnd, 10) == IntPtr.Zero) return true;
            window = hwnd;
            return false;
        }, IntPtr.Zero);
        return window;
    }
}
'@

function Get-ProbeControl([int]$Id) {
    $control = [ProbeWindow]::GetDlgItem($window, $Id)
    if ($control -eq [IntPtr]::Zero) { throw "Missing control $Id" }
    return $control
}
function Invoke-ProbeButton([int]$Id) {
    $button = Get-ProbeControl $Id
    if (![ProbeWindow]::IsWindowEnabled($button)) { throw "Disabled button $Id" }
    [void][ProbeWindow]::SendMessageW($button, 0xf5, 0, 0) # BM_CLICK
}
function Wait-ProbeControl([int]$Id, [bool]$Enabled) {
    for ($i = 0; $i -lt 300; ++$i) {
        if ([ProbeWindow]::IsWindowEnabled((Get-ProbeControl $Id)) -eq $Enabled) { return }
        Start-Sleep -Milliseconds 100
    }
    throw "Timed out waiting for control $Id"
}
function Test-ProbeResult([string]$Directory, [string]$Scene) {
    $report = Get-Content -Raw -LiteralPath "$Directory/summary.json" | ConvertFrom-Json
    $rows = @(Import-Csv -LiteralPath "$Directory/samples.csv")
    if ($report.scene -ne $Scene -or $rows.Count -lt 1 -or $rows.Count -ne $report.samples -or
        $null -eq $rows[-1].evidence -or $rows[0].scene -ne $Scene) {
        throw 'Incomplete probe report'
    }
    return $report
}

$app = $null
try {
    $cli = Start-Process -FilePath $exe -WorkingDirectory $work -ArgumentList '1 1 125' -Wait -PassThru
    if ($cli.ExitCode -ne 0) { throw "CLI exit code $($cli.ExitCode)" }
    $dir = (Get-ChildItem -LiteralPath $work -Directory -Filter 'Mouse-*').FullName
    $report = Test-ProbeResult $dir 'desktop'
    if ($report.requested_hz -ne 125) { throw 'Incorrect CLI sample rate' }

    $app = Start-Process -FilePath $exe -WorkingDirectory $work -WindowStyle Hidden -PassThru
    if (!$app.WaitForInputIdle(15000)) { throw 'No message loop' }
    $window = [IntPtr]::Zero
    for ($i = 0; $i -lt 50 -and $window -eq [IntPtr]::Zero; ++$i) {
        $app.Refresh()
        foreach ($thread in $app.Threads) {
            $window = [ProbeWindow]::FromThread($thread.Id)
            if ($window -ne [IntPtr]::Zero) { break }
        }
        Start-Sleep -Milliseconds 50
    }
    Invoke-ProbeButton 23 # Disable shortcuts
    Invoke-ProbeButton 10 # Start countdown
    Invoke-ProbeButton 10 # Cancel
    if (Get-ChildItem -Path "$work/Records/Mouse-*" -Directory) { throw 'Cancelled run saved samples' }
    [void][ProbeWindow]::SendMessageW((Get-ProbeControl 22), 0x14e, 0, 0) # No delay
    foreach ($scene in @('fps','remote')) {
        if ($scene -eq 'fps') { Invoke-ProbeButton 3 } else { Invoke-ProbeButton 8 }
        Invoke-ProbeButton 10
        Start-Sleep -Milliseconds 500
        if ($scene -eq 'fps') {
            Invoke-ProbeButton 9 # Mark
            Invoke-ProbeButton 10 # Pause
            Wait-ProbeControl 9 $false
            Invoke-ProbeButton 5 # Switch to Alt release while paused
            Start-Sleep -Milliseconds 200
            Invoke-ProbeButton 10 # Resume
            Wait-ProbeControl 9 $true
            Start-Sleep -Milliseconds 300
        }
        Invoke-ProbeButton 11 # Save without exiting
        Wait-ProbeControl 20 $true
        $dir = (Get-ChildItem -LiteralPath "$work/Records" -Directory -Filter "Mouse-*-$scene").FullName
        $report = Test-ProbeResult $dir $scene
        $events = @(Import-Csv -LiteralPath "$dir/events.csv")
        if ($scene -eq 'fps') {
            if (($events.event -join ',') -ne 'start,mark,pause,scene,resume,stop' -or
                $events[2].active_us -ne $events[4].active_us -or
                $report.active_us -ge $report.duration_us -or $report.markers -ne 1 -or
                (Import-Csv -LiteralPath "$dir/samples.csv" | Select-Object -Last 1).scene -ne 'alt-release') {
                throw 'Incorrect session timeline'
            }
        } elseif ($report.markers -ne 0 -or $report.scene_changes -ne 0 -or
                  ($events.event -join ',') -ne 'start,stop') {
            throw 'State leaked between recordings'
        }
        $zip = [IO.Compression.ZipFile]::OpenRead("$dir.zip")
        try {
            if (($zip.Entries.Name | Sort-Object) -join ',' -ne 'events.csv,samples.csv,summary.json') {
                throw 'Unexpected ZIP contents'
            }
        } finally { $zip.Dispose() }
    }
    [void][ProbeWindow]::SendMessageW($window, 0x10, 0, 0) # WM_CLOSE
    if (!$app.WaitForExit(5000) -or $app.ExitCode -ne 0) { throw 'Window did not close cleanly' }
    Write-Output 'MouseProbe CLI, countdown, two UI recordings, timeline and ZIP passed.'
} finally {
    if ($app -and !$app.HasExited) { $app.Kill(); $app.WaitForExit() }
    Remove-Item -Recurse -Force -LiteralPath $work
}
