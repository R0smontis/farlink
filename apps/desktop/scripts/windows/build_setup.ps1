# Farlink Windows installer build entry.
#
# Requires Inno Setup 7.0.2+ (7.1.1 x64 recommended) because the recipe uses
# WizardStyle=modern dynamic and the official bundled ChineseSimplified
# translation.
#
# Examples (run from the repository root in PowerShell):
#   .\apps\desktop\scripts\windows\build_setup.ps1 `
#     -Version 1.7.7-beta.4 `
#     -PortableZip D:\release\farlink-windows-x64-1.7.7-beta.4-portable.zip
#
#   .\apps\desktop\scripts\windows\build_setup.ps1 `
#     -Version 1.7.7-beta.4 `
#     -PayloadDir D:\release\payload `
#     -OutputDir D:\release
#
# With no payload argument, the script assembles the known release outputs from
# build\windows\x64\release. The output name is always
# farlink-windows-x64-<version>-setup.exe.
# Use -CreatePortableZip to also archive the exact installer payload.

[CmdletBinding()]
param(
    [Parameter(Mandatory = $true, Position = 0)]
    [string]$Version,

    [Alias("Payload")]
    [string]$PayloadDir,

    [Alias("PayloadZip")]
    [string]$PortableZip,

    [string]$BuildDir,

    [string]$OutputDir,

    [string]$Iscc,

    [string]$PortableZipSha256,

    [switch]$CreatePortableZip
)

Set-StrictMode -Version Latest
$ErrorActionPreference = "Stop"

$script:ScriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$script:RepoRoot = [System.IO.Path]::GetFullPath((Join-Path $script:ScriptDir "..\..\..\.."))
$script:IssPath = Join-Path $script:ScriptDir "farlink_setup.iss"

# Exact distributed manifest: 7 runtime binaries plus 9 usbmmidd_v2 files.
$script:RootBinaries = @(
    "farlink.exe",
    "farlink_service.exe",
    "farlink_session_helper.exe",
    "farlink_privacy_window.dll",
    "farlink_privacy_cursor_helper.exe",
    "slint_cpp.dll",
    "wgc_plugin.dll"
)
$script:DriverFiles = @(
    "usbmmidd_v2\License.txt",
    "usbmmidd_v2\deviceinstaller.exe",
    "usbmmidd_v2\deviceinstaller64.exe",
    "usbmmidd_v2\idd_instructions.txt",
    "usbmmidd_v2\usbmmIdd.inf",
    "usbmmidd_v2\usbmmidd.bat",
    "usbmmidd_v2\usbmmidd.cat",
    "usbmmidd_v2\Win32\usbmmIdd.dll",
    "usbmmidd_v2\x64\usbmmIdd.dll"
)
$script:ExpectedFiles = @($script:RootBinaries + $script:DriverFiles)

function Resolve-ExistingPath {
    param(
        [Parameter(Mandatory = $true)]
        [string]$Path,
        [Parameter(Mandatory = $true)]
        [string]$Description
    )

    if (-not (Test-Path -LiteralPath $Path)) {
        throw "$Description not found: $Path"
    }
    return (Resolve-Path -LiteralPath $Path).Path
}

function New-TempDirectory {
    $path = Join-Path ([System.IO.Path]::GetTempPath()) ("farlink-setup-" + [guid]::NewGuid().ToString("N"))
    New-Item -ItemType Directory -Path $path -Force | Out-Null
    return $path
}

function Find-PayloadRoot {
    param(
        [Parameter(Mandatory = $true)]
        [string]$Root
    )

    $direct = Join-Path $Root "farlink.exe"
    if (Test-Path -LiteralPath $direct -PathType Leaf) {
        return (Resolve-Path -LiteralPath $Root).Path
    }

    $nested = Join-Path $Root "payload"
    $nestedExe = Join-Path $nested "farlink.exe"
    if (Test-Path -LiteralPath $nestedExe -PathType Leaf) {
        return (Resolve-Path -LiteralPath $nested).Path
    }

    return (Resolve-Path -LiteralPath $Root).Path
}

function Get-PayloadFiles {
    param(
        [Parameter(Mandatory = $true)]
        [string]$Root
    )

    $rootPath = (Resolve-Path -LiteralPath $Root).Path.TrimEnd([char[]]@('\', '/'))
    $files = @(Get-ChildItem -LiteralPath $rootPath -Recurse -File -Force | ForEach-Object {
        $relative = $_.FullName.Substring($rootPath.Length).TrimStart([char[]]@('\', '/'))
        $relative -replace '/', '\'
    })
    return $files
}

function Assert-Payload {
    param(
        [Parameter(Mandatory = $true)]
        [string]$Root
    )

    $payloadRoot = Find-PayloadRoot -Root (Resolve-ExistingPath -Path $Root -Description "Payload directory")
    $actual = @(Get-PayloadFiles -Root $payloadRoot)

    $missing = @()
    foreach ($relative in $script:ExpectedFiles) {
        if (-not ($actual -contains $relative)) {
            $missing += $relative
        }
    }

    $extra = @()
    foreach ($relative in $actual) {
        if (-not ($script:ExpectedFiles -contains $relative)) {
            $extra += $relative
        }
    }

    if ($missing.Count -gt 0 -or $extra.Count -gt 0) {
        $details = @()
        if ($missing.Count -gt 0) {
            $details += "missing: " + ($missing -join ", ")
        }
        if ($extra.Count -gt 0) {
            $details += "unexpected: " + ($extra -join ", ")
        }
        throw ("Payload must contain exactly 7 runtime binaries and 9 usbmmidd_v2 files; " + ($details -join "; "))
    }

    foreach ($relative in $script:ExpectedFiles) {
        $file = Join-Path $payloadRoot $relative
        if ((Get-Item -LiteralPath $file).Length -le 0) {
            throw "Payload file is empty: $file"
        }
    }

    # The installer promises data retention beside the executable. Require the
    # portable resource (data\ and logs\ under {app}), not an AppData build.
    $mainExe = Join-Path $payloadRoot "farlink.exe"
    $fileDescription = (Get-Item -LiteralPath $mainExe).VersionInfo.FileDescription
    if ($fileDescription -notmatch "Portable") {
        throw "Payload farlink.exe is not a portable build (FileDescription='$fileDescription'). Rebuild with --CROSSDESK_PORTABLE=y."
    }

    return $payloadRoot
}

function Copy-ExpectedFile {
    param(
        [Parameter(Mandatory = $true)]
        [string]$SourceRoot,
        [Parameter(Mandatory = $true)]
        [string]$DestinationRoot,
        [Parameter(Mandatory = $true)]
        [string]$RelativePath
    )

    $source = Join-Path $SourceRoot $RelativePath
    if (-not (Test-Path -LiteralPath $source -PathType Leaf)) {
        throw "Missing expected build output: $source"
    }

    $destination = Join-Path $DestinationRoot $RelativePath
    $destinationDir = Split-Path -Parent $destination
    if (-not (Test-Path -LiteralPath $destinationDir)) {
        New-Item -ItemType Directory -Path $destinationDir -Force | Out-Null
    }
    Copy-Item -LiteralPath $source -Destination $destination -Force
}

function Get-PeMachine {
    param([string]$Path)

    $reader = [System.IO.BinaryReader]::new([System.IO.File]::OpenRead($Path))
    try {
        if ($reader.ReadUInt16() -ne 0x5A4D) {
            throw "Invalid DOS header in $Path"
        }
        $reader.BaseStream.Position = 0x3C
        $peOffset = $reader.ReadUInt32()
        $reader.BaseStream.Position = $peOffset
        if ($reader.ReadUInt32() -ne 0x4550) {
            throw "Invalid PE header in $Path"
        }
        return $reader.ReadUInt16()
    } finally {
        $reader.Dispose()
    }
}

function Copy-BuildPayload {
    param(
        [Parameter(Mandatory = $true)]
        [string]$BuildRoot,
        [Parameter(Mandatory = $true)]
        [string]$Destination
    )

    $buildRootPath = Resolve-ExistingPath -Path $BuildRoot -Description "Build output directory"
    if (-not (Test-Path -LiteralPath $buildRootPath -PathType Container)) {
        throw "Build output path is not a directory: $buildRootPath"
    }

    foreach ($relative in $script:RootBinaries) {
        Copy-ExpectedFile -SourceRoot $buildRootPath -DestinationRoot $Destination -RelativePath $relative
    }

    $driverRoot = Join-Path $buildRootPath "usbmmidd_v2"
    if (-not (Test-Path -LiteralPath (Join-Path $driverRoot "License.txt") -PathType Leaf)) {
        $driverRoot = Join-Path $script:RepoRoot "apps\desktop\resources\windows\usbmmidd_v2"
    }
    $driverRoot = Resolve-ExistingPath -Path $driverRoot -Description "usbmmidd_v2 driver payload"
    if (-not (Test-Path -LiteralPath $driverRoot -PathType Container)) {
        throw "usbmmidd_v2 payload path is not a directory: $driverRoot"
    }

    $driverDestination = Join-Path $Destination "usbmmidd_v2"
    foreach ($relative in $script:DriverFiles) {
        $leaf = $relative.Substring("usbmmidd_v2\".Length)
        Copy-ExpectedFile -SourceRoot $driverRoot -DestinationRoot $driverDestination -RelativePath $leaf
    }
}

function Find-Iscc {
    if ($Iscc) {
        $candidate = Resolve-ExistingPath -Path $Iscc -Description "ISCC compiler"
        if ((Split-Path -Leaf $candidate) -ine "ISCC.exe") {
            throw "The -Iscc path must point to ISCC.exe: $candidate"
        }
        return $candidate
    }

    $programFiles = [System.Environment]::GetFolderPath("ProgramFiles")
    $programFilesX86 = [System.Environment]::GetFolderPath("ProgramFilesX86")
    $localAppData = [System.Environment]::GetFolderPath("LocalApplicationData")

    $candidates = @()
    foreach ($root in @($programFiles, $programFilesX86)) {
        if ($root) {
            $candidates += (Join-Path $root "Inno Setup 7\ISCC.exe")
        }
    }
    if ($localAppData) {
        $candidates += (Join-Path $localAppData "Programs\Inno Setup 7\ISCC.exe")
    }

    foreach ($candidate in $candidates) {
        if ($candidate -and (Test-Path -LiteralPath $candidate -PathType Leaf)) {
            return (Resolve-Path -LiteralPath $candidate).Path
        }
    }

    $command = @(Get-Command -Name "ISCC.exe" -ErrorAction SilentlyContinue)
    if ($command.Count -gt 0 -and $command[0]) {
        return $command[0].Source
    }

    throw "ISCC.exe was not found. Install Inno Setup 7 (winget install --id JRSoftware.InnoSetup.7 -e -s winget --silent --accept-package-agreements --accept-source-agreements) or pass -Iscc."
}

# Normalize an optional leading v; the artifact name never carries it.
$label = $Version.Trim()
if ($label -match '^[vV]') {
    $label = $label.Substring(1)
}

$versionMatch = [regex]::Match($label, '^(?<major>[0-9]+)\.(?<minor>[0-9]+)\.(?<patch>[0-9]+)(?:\.(?<build>[0-9]+))?(?:-(?<pre>[0-9A-Za-z]+(?:[.-][0-9A-Za-z]+)*))?$')
if (-not $versionMatch.Success) {
    throw "Version must look like 1.7.7-beta.4 (an optional leading v is accepted): $Version"
}

$major = [int]$versionMatch.Groups["major"].Value
$minor = [int]$versionMatch.Groups["minor"].Value
$patch = [int]$versionMatch.Groups["patch"].Value
$build = 0
if ($versionMatch.Groups["build"].Success) {
    $build = [int]$versionMatch.Groups["build"].Value
} elseif ($versionMatch.Groups["pre"].Success) {
    $preMatch = [regex]::Match($versionMatch.Groups["pre"].Value, '(?:^|[.-])([0-9]+)$')
    if ($preMatch.Success) {
        $build = [int]$preMatch.Groups[1].Value
    }
}

foreach ($part in @($major, $minor, $patch, $build)) {
    if ($part -lt 0 -or $part -gt 65535) {
        throw "Version component exceeds the Windows 16-bit version field: $Version"
    }
}
$numericVersion = "$major.$minor.$patch.$build"
$artifactName = "farlink-windows-x64-$label"
$baseName = "$artifactName-setup"

$sourceCount = 0
foreach ($source in @($PayloadDir, $PortableZip, $BuildDir)) {
    if ($source) {
        $sourceCount++
    }
}
if ($sourceCount -gt 1) {
    throw "Use only one of -PayloadDir, -PortableZip, or -BuildDir."
}
if ($CreatePortableZip -and $PortableZip) {
    throw "-CreatePortableZip takes a build or payload directory as its input."
}

if (-not (Test-Path -LiteralPath $script:IssPath -PathType Leaf)) {
    throw "Installer recipe not found: $($script:IssPath)"
}

$isccPath = Find-Iscc
$compilerVersion = $null
$compilerVersionText = (Get-Item -LiteralPath $isccPath).VersionInfo.FileVersion
# Official ISCC.exe builds carry no file version resource (reported as
# 0.0.0.0), so only a real numeric version can be enforced here. The recipe's
# #if Ver < EncodeVer(7, 0, 2) still rejects an older compiler at compile time.
if ($compilerVersionText -and $compilerVersionText -ne "0.0.0.0" -and
    [version]::TryParse($compilerVersionText, [ref]$compilerVersion)) {
    $minimumCompiler = [version]"7.0.2.0"
    if ($compilerVersion -lt $minimumCompiler) {
        throw "Inno Setup 7.0.2 or newer is required; found $compilerVersionText at $isccPath."
    }
} else {
    Write-Warning "ISCC reports no usable file version ($compilerVersionText); the recipe enforces Inno Setup 7.0.2+ at compile time."
}

if (-not $OutputDir) {
    $OutputDir = Join-Path $script:RepoRoot ("dist\v" + $label)
}
if (-not (Test-Path -LiteralPath $OutputDir)) {
    New-Item -ItemType Directory -Path $OutputDir -Force | Out-Null
}
$OutputDir = (Resolve-Path -LiteralPath $OutputDir).Path
$outputPath = Join-Path $OutputDir ($baseName + ".exe")

$tempRoot = $null
try {
    if ($PayloadDir) {
        $payloadRoot = Assert-Payload -Root $PayloadDir
    } elseif ($PortableZip) {
        $zipPath = Resolve-ExistingPath -Path $PortableZip -Description "Portable ZIP"
        if (-not $zipPath.EndsWith(".zip", [System.StringComparison]::OrdinalIgnoreCase)) {
            throw "Portable ZIP must have a .zip extension: $zipPath"
        }
        if ($PortableZipSha256) {
            $expectedHash = $PortableZipSha256.Replace(" ", "").ToUpperInvariant()
            $actualHash = (Get-FileHash -Algorithm SHA256 -LiteralPath $zipPath).Hash.ToUpperInvariant()
            if ($actualHash -ne $expectedHash) {
                throw "Portable ZIP SHA-256 mismatch: expected $expectedHash, got $actualHash."
            }
        }

        $tempRoot = New-TempDirectory
        $extractRoot = Join-Path $tempRoot "payload"
        New-Item -ItemType Directory -Path $extractRoot -Force | Out-Null
        Expand-Archive -LiteralPath $zipPath -DestinationPath $extractRoot -Force
        $payloadRoot = Assert-Payload -Root $extractRoot
    } else {
        $buildRoot = $BuildDir
        if (-not $buildRoot) {
            $buildRoot = Join-Path $script:RepoRoot "build\windows\x64\release"
        }
        $tempRoot = New-TempDirectory
        $payloadRoot = Join-Path $tempRoot "payload"
        New-Item -ItemType Directory -Path $payloadRoot -Force | Out-Null
        Copy-BuildPayload -BuildRoot $buildRoot -Destination $payloadRoot
        $payloadRoot = Assert-Payload -Root $payloadRoot
    }

    if ($CreatePortableZip) {
        foreach ($relative in $script:RootBinaries) {
            $binary = Join-Path $payloadRoot $relative
            if ((Get-PeMachine -Path $binary) -ne 0x8664) {
                throw "Expected an x64 PE binary: $relative"
            }
        }
        $productVersion = (Get-Item -LiteralPath (Join-Path $payloadRoot "farlink.exe")).VersionInfo.ProductVersion
        if ($productVersion -cne $label) {
            throw "Expected farlink.exe ProductVersion '$label', found '$productVersion'."
        }
        Write-Host "Verified x64 runtime binaries and Farlink ProductVersion $productVersion."
    }

    if (Test-Path -LiteralPath $outputPath -PathType Leaf) {
        Remove-Item -LiteralPath $outputPath -Force
    }

    $isccArgs = @(
        "--quiet-progress",
        "--define=AppVersion=$label",
        "--define=VersionNumeric=$numericVersion",
        "--define=PayloadDir=$payloadRoot",
        "--define=OutputBaseFilename=$baseName",
        "--output-dir=$OutputDir",
        $script:IssPath
    )

    Write-Host "ISCC: $isccPath"
    Write-Host "Payload: $payloadRoot"
    Write-Host "Output: $outputPath"

    & $isccPath @isccArgs
    $exitCode = $LASTEXITCODE
    if ($exitCode -ne 0) {
        throw "ISCC failed with exit code $exitCode."
    }

    if (-not (Test-Path -LiteralPath $outputPath -PathType Leaf)) {
        throw "ISCC reported success but did not create $outputPath."
    }
    $outputItem = Get-Item -LiteralPath $outputPath
    if ($outputItem.Length -le 0) {
        throw "Installer output is empty: $outputPath"
    }

    if ($CreatePortableZip) {
        # Inno pads its textual version resource with trailing spaces.
        $setupVersion = ([string]$outputItem.VersionInfo.ProductVersion).TrimEnd()
        if ($setupVersion -cne $label) {
            throw "Expected setup ProductVersion '$label', found '$setupVersion'."
        }
        # The Inno launcher is x86 by default and can install the x64 payload.
        $setupMachine = Get-PeMachine -Path $outputPath
        if ($setupMachine -notin @(0x014C, 0x8664)) {
            throw ("Unexpected setup PE machine 0x{0:X4}." -f $setupMachine)
        }
        Write-Host ("Verified setup ProductVersion {0}, PE machine 0x{1:X4}." -f $setupVersion, $setupMachine)

        $zipPath = Join-Path $OutputDir "$artifactName-portable.zip"
        if (Test-Path -LiteralPath $zipPath -PathType Leaf) {
            Remove-Item -LiteralPath $zipPath -Force
        }
        Add-Type -AssemblyName System.IO.Compression.FileSystem
        [System.IO.Compression.ZipFile]::CreateFromDirectory($payloadRoot, $zipPath)
        Write-Host "Portable ZIP: $zipPath"
    }

    $hash = (Get-FileHash -Algorithm SHA256 -LiteralPath $outputPath).Hash.ToLowerInvariant()
    Write-Host ("Size: {0} bytes" -f $outputItem.Length)
    Write-Host "SHA256: $hash"
    Write-Output $outputPath
} finally {
    if ($tempRoot -and (Test-Path -LiteralPath $tempRoot)) {
        Remove-Item -LiteralPath $tempRoot -Recurse -Force -ErrorAction SilentlyContinue
    }
}
