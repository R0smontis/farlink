[CmdletBinding()]
param(
    [ValidateRange(1, 900)][int]$Seconds = 60,
    [string]$OutputDirectory = [Environment]::GetFolderPath('DesktopDirectory'),
    [string]$LogDirectory = "$env:ProgramFiles\Farlink\logs"
)
$ErrorActionPreference = 'Stop'
$stamp = Get-Date -Format 'yyyyMMdd-HHmmss-fff'
$folder = Join-Path $OutputDirectory "Farlink-stream-$stamp"
New-Item -ItemType Directory -Path $folder | Out-Null
$signal = [Threading.EventWaitHandle]::new($false, [Threading.EventResetMode]::ManualReset, 'Local\FarlinkCaptureMetrics')
try {
    $smi = Get-Command nvidia-smi.exe -ErrorAction SilentlyContinue
    $start = Get-Date
    $watch = [Diagnostics.Stopwatch]::StartNew()
    $gpu = Join-Path $folder 'gpu.csv'
    $engines = Join-Path $folder 'engines.csv'
    $cpu = Join-Path $folder 'farlink.csv'
    $engineCounters = $true
    Get-CimInstance Win32_VideoController | Select-Object Name, DriverVersion, CurrentHorizontalResolution, CurrentVerticalResolution, CurrentRefreshRate | Export-Csv (Join-Path $folder 'displays.csv') -NoTypeInformation
    Write-Host "Capturing for $Seconds seconds. Keep the remote session and game active."
    do {
        $now = Get-Date -Format 'yyyy-MM-dd HH:mm:ss.fff'
        $processes = @(Get-Process -Name farlink_app,farlink_session_helper -ErrorAction SilentlyContinue)
        foreach ($process in $processes) {
            [pscustomobject]@{Time=$now; Pid=$process.Id; CPUSeconds=$process.CPU; WorkingSet=$process.WorkingSet64; Handles=$process.Handles} | Export-Csv $cpu -Append -NoTypeInformation
        }
        if ($smi) {
            $sample = & $smi.Source --query-gpu=index,utilization.gpu,utilization.encoder,utilization.decoder,memory.used,clocks.gr,temperature.gpu,power.draw --format=csv,noheader,nounits
            if ($LASTEXITCODE -eq 0) {
                $sample | ConvertFrom-Csv -Header GPU,GraphicsPercent,EncodePercent,DecodePercent,MemoryMiB,ClockMHz,TemperatureC,PowerW | Select-Object @{N='Time';E={$now}},* | Export-Csv $gpu -Append -NoTypeInformation
            } else { $smi = $null; Write-Warning 'NVIDIA counters unavailable' }
        }
        if ($engineCounters) {
            try {
                $ids = @($processes | ForEach-Object { $_.Id })
                Get-CimInstance Win32_PerfFormattedData_GPUPerformanceCounters_GPUEngine -Filter 'UtilizationPercentage > 0' | ForEach-Object {
                    if ($_.Name -match '^pid_(\d+)_.*_phys_(\d+)_eng_(\d+)_engtype_(.+)$') {
                        [pscustomobject]@{Time=$now; Farlink=$ids.Contains([int]$Matches[1]); GPU=$Matches[2]; Engine=$Matches[3]; Type=$Matches[4]; Percent=$_.UtilizationPercentage}
                    }
                } | Export-Csv $engines -NoTypeInformation -Append
            } catch { $engineCounters = $false; Write-Warning 'Windows GPU engine counters unavailable' }
        }
        $remaining = $Seconds * 1000 - $watch.ElapsedMilliseconds
        if ($remaining -gt 0) { Start-Sleep -Milliseconds ([Math]::Min(1000L, $remaining)) }
    } while ($watch.Elapsed.TotalSeconds -lt $Seconds)
    # Only numeric cadence fields, never full logs, peer identities or paths.
    $cutoff = $start.ToString('yyyy-MM-dd HH:mm:ss.fff')
    $logs = @($LogDirectory, "$env:LOCALAPPDATA\Farlink\logs", "$env:APPDATA\Farlink\logs") | Select-Object -Unique
    $samples = foreach ($dir in $logs) {
        # The active file can retain its open-time LastWriteTime until the
        # logger closes it. Filter on each record's timestamp instead.
        Get-ChildItem -LiteralPath $dir -Filter '*.log' -File -ErrorAction SilentlyContinue | ForEach-Object {
            Get-Content -LiteralPath $_.FullName -Tail 12000 | ForEach-Object {
                if ($_ -match '^\[([\d-]+ [\d:.]+)\].*? (Capture (?:delivery|stages): [a-z0-9_=. ]+)$' -and $Matches[1] -ge $cutoff) { "$($Matches[1]) $($Matches[2])" }
            }
        }
    }
    if ($samples) { $samples | Set-Content (Join-Path $folder 'capture.txt') -Encoding UTF8 }
    else { Write-Warning 'No capture telemetry. Use the updated host build and collect during streaming.' }
    if (!(Test-Path $cpu)) { Write-Warning 'Farlink was not running.' }
    Compress-Archive -LiteralPath $folder -DestinationPath "$folder.zip"
    Write-Host "Saved: $folder.zip"
} finally { $signal.Dispose() }
