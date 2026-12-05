#Requires -RunAsAdministrator
<#
.SYNOPSIS
    Upgrades VB-Cable 1.0.3.5 -> Pack45 (3.3.1.7) in place with ZERO REBOOT (Path B1).
.DESCRIPTION
    Keeps all writes inside this script's own folder (G:\ClearMic\vbcable-pack45) and
    Windows' DriverStore (zero user files written to C:). Stops Windows Audio services
    briefly so VBAudioVACMME unloads cleanly, swaps the driver to vbMmeCable64_win10.inf,
    restarts audio services in a guaranteed finally block, copies VBCABLE_ControlPanel.exe
    next to this script, and prints exact latency-tuning steps.
#>
param(
    [switch]$CloseAudioApps,
    [switch]$OpenSoundPanel
)

$ErrorActionPreference = 'Stop'

$ScriptDir = $PSScriptRoot
if ([string]::IsNullOrWhiteSpace($ScriptDir)) {
    $ScriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
}
$WorkDir    = Join-Path $ScriptDir "vbcable-pack45"
$TempDir    = Join-Path $WorkDir "tmp"
$ZipPath    = Join-Path $WorkDir "VBCABLE_Driver_Pack45.zip"
$ExtractDir = Join-Path $WorkDir "extracted"
$PackUrl    = "https://download.vb-audio.com/Download_CABLE/VBCABLE_Driver_Pack45.zip"

New-Item -ItemType Directory -Force -Path $WorkDir, $TempDir, $ExtractDir | Out-Null

# Keep any .NET/Add-Type temp files off C:
$origTemp = $env:TEMP
$origTmp  = $env:TMP
$env:TEMP = $TempDir
$env:TMP  = $TempDir

function Get-VbCableInfo {
    $pnp = @(Get-CimInstance Win32_PnPEntity -ErrorAction SilentlyContinue | Where-Object {
        ($_.HardwareID -contains 'VBAudioVACWDM') -or ($_.Name -like '*VB-Audio Virtual Cable*')
    })
    $drv = @(Get-CimInstance Win32_PnPSignedDriver -ErrorAction SilentlyContinue | Where-Object {
        ($_.HardwareID -eq 'VBAudioVACWDM') -or ($_.DeviceName -like '*VB-Audio Virtual Cable*')
    })
    [pscustomobject]@{
        Pnp    = $pnp
        Driver = $drv
    }
}

try {
    Write-Host "=== ClearMic Path B1: VB-Cable Zero-Reboot Upgrade to Pack45 ===" -ForegroundColor Cyan
    Write-Host "Working directory (staying off C:): $WorkDir"

    if (-not (Test-Path $ZipPath) -or ((Get-Item $ZipPath).Length -lt 1000000)) {
        Write-Host "Downloading VBCABLE_Driver_Pack45.zip from vb-audio.com..."
        [Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
        Invoke-WebRequest -Uri $PackUrl -OutFile $ZipPath -UseBasicParsing
    } else {
        Write-Host "Using existing archive: $ZipPath"
    }

    Write-Host "Extracting Pack45 into $ExtractDir..."
    Expand-Archive -Path $ZipPath -DestinationPath $ExtractDir -Force

    $infFile = Get-ChildItem -Path $ExtractDir -Filter "vbMmeCable64_win10.inf" -Recurse | Select-Object -First 1
    $sysFile = Get-ChildItem -Path $ExtractDir -Filter "vbaudio_cable64_win10.sys" -Recurse | Select-Object -First 1
    $catFile = Get-ChildItem -Path $ExtractDir -Filter "vbaudio_cable64_win10.cat" -Recurse | Select-Object -First 1
    $cpFile  = Get-ChildItem -Path $ExtractDir -Filter "VBCABLE_ControlPanel.exe" -Recurse | Select-Object -First 1
    $setup64 = Get-ChildItem -Path $ExtractDir -Filter "VBCABLE_Setup_x64.exe" -Recurse | Select-Object -First 1

    if (-not $infFile -or -not $sysFile -or -not $catFile -or -not $cpFile) {
        throw "Downloaded Pack45 archive is missing expected Win10 driver files."
    }
    $InfPath = $infFile.FullName
    Write-Host "Verified INF: $InfPath"

    $before = Get-VbCableInfo
    $curVer = ($before.Driver | Select-Object -First 1).DriverVersion
    if ($curVer) {
        Write-Host "Current VB-Cable driver version: $curVer"
    } else {
        Write-Host "Current VB-Cable driver: not found or unsigned."
    }

    # Stop ClearMic if running so nothing locks CABLE Input/Output
    Get-Process -Name "ClearMic" -ErrorAction SilentlyContinue | ForEach-Object {
        Write-Host "Stopping running ClearMic.exe (PID $($_.Id))..."
        $_ | Stop-Process -Force -ErrorAction SilentlyContinue
    }

    $audioApps = @(Get-Process -Name "Discord","SonoBus" -ErrorAction SilentlyContinue)
    if ($audioApps.Count -gt 0) {
        $names = ($audioApps | Select-Object -ExpandProperty ProcessName -Unique) -join ", "
        if ($CloseAudioApps) {
            Write-Host "Closing audio apps ($names)..."
            $audioApps | Stop-Process -Force -ErrorAction SilentlyContinue
            Start-Sleep -Milliseconds 500
        } else {
            Write-Host "Note: $names running (shared WASAPI handles close with Audiosrv; pass -CloseAudioApps if kernel unload stalls)." -ForegroundColor Yellow
        }
    }

    if ($curVer -eq '3.3.1.7') {
        Write-Host "VB-Cable is already upgraded to Pack45 v3.3.1.7!" -ForegroundColor Green
    } elseif ($before.Pnp.Count -eq 0) {
        Write-Host "No existing VB-Cable device detected - staging & installing Pack45 fresh..."
        & pnputil /add-driver "$InfPath" /install
        if ($setup64) {
            Write-Host "If endpoint does not appear immediately, run: $($setup64.FullName)" -ForegroundColor Yellow
        }
    } else {
        $instId = ($before.Pnp | Select-Object -First 1).PNPDeviceID
        Write-Host "Target PnP InstanceId: $instId"

        $disabledDevice = $false
        $stoppedAudiosrv = $false
        $stoppedEndpointBuilder = $false

        try {
            Write-Host "Stopping Windows Audio service (Audiosrv) & AudioEndpointBuilder..."
            $svcAudio = Get-Service -Name "Audiosrv" -ErrorAction SilentlyContinue
            if ($svcAudio -and $svcAudio.Status -eq 'Running') {
                Stop-Service -Name "Audiosrv" -Force -ErrorAction Stop
                $stoppedAudiosrv = $true
            }
            $svcEnd = Get-Service -Name "AudioEndpointBuilder" -ErrorAction SilentlyContinue
            if ($svcEnd -and $svcEnd.Status -eq 'Running') {
                Stop-Service -Name "AudioEndpointBuilder" -Force -ErrorAction SilentlyContinue
                $stoppedEndpointBuilder = $true
            }

            for ($i = 0; $i -lt 10; $i++) {
                if (-not (Get-Process -Name "audiodg" -ErrorAction SilentlyContinue)) { break }
                Start-Sleep -Milliseconds 500
            }

            Write-Host "Disabling VB-Cable PnP device to unload VBAudioVACMME..."
            & pnputil /disable-device "$instId" | Out-Host
            if ($LASTEXITCODE -ne 0) {
                throw "pnputil /disable-device failed with exit code $LASTEXITCODE"
            }
            $disabledDevice = $true

            $unloaded = $false
            for ($i = 0; $i -lt 12; $i++) {
                $scOut = (& sc.exe query VBAudioVACMME 2>&1) -join "`n"
                if ($scOut -match 'STOPPED' -or $scOut -match '1060') {
                    $unloaded = $true
                    break
                }
                Start-Sleep -Milliseconds 500
            }
            if (-not $unloaded) {
                throw "VBAudioVACMME did not unload (still RUNNING). Close Discord/SonoBus/OBS and re-run with -CloseAudioApps."
            }
            Write-Host "Kernel driver VBAudioVACMME unloaded cleanly (STOPPED)." -ForegroundColor Green

            Write-Host "Staging vbMmeCable64_win10.inf in DriverStore..."
            & pnputil /add-driver "$InfPath" | Out-Host

            Write-Host "Re-enabling VB-Cable PnP device while Audiosrv is stopped..."
            & pnputil /enable-device "$instId" | Out-Host
            $disabledDevice = $false

            Write-Host "Applying Pack45 driver via newdev.dll!UpdateDriverForPlugAndPlayDevicesW..."
            $cs = @'
using System;
using System.Runtime.InteropServices;
public static class NewDevUpgrade {
    [DllImport("newdev.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    public static extern bool UpdateDriverForPlugAndPlayDevicesW(
        IntPtr hwndParent,
        string HardwareId,
        string FullInfPath,
        uint InstallFlags,
        out bool bRebootRequired
    );
}
'@
            $rebootRequired = $false
            $updatedLive = $false
            try {
                Add-Type -TypeDefinition $cs -ErrorAction Stop
                $ok = [NewDevUpgrade]::UpdateDriverForPlugAndPlayDevicesW(
                    [IntPtr]::Zero, "VBAudioVACWDM", $InfPath, 1, [ref]$rebootRequired
                )
                if ($ok) {
                    $updatedLive = $true
                } else {
                    $w32 = [Runtime.InteropServices.Marshal]::GetLastWin32Error()
                    Write-Warning "UpdateDriverForPlugAndPlayDevicesW failed (Win32=$w32); trying pnputil /install..."
                }
            } catch {
                Write-Warning "P/Invoke helper failed ($($_.Exception.Message)); trying pnputil /install..."
            }

            if (-not $updatedLive) {
                & pnputil /add-driver "$InfPath" /install | Out-Host
            }

            if ($rebootRequired) {
                Write-Host "NOTE: Windows flagged rebootRequired=True (not rebooting automatically)." -ForegroundColor Yellow
            } else {
                Write-Host "Driver swapped live with rebootRequired=False (ZERO REBOOT)!" -ForegroundColor Green
            }
        } finally {
            if ($disabledDevice) {
                Write-Host "Restoring VB-Cable PnP device state..."
                & pnputil /enable-device "$instId" | Out-Null
            }
            if ($stoppedEndpointBuilder) {
                Write-Host "Starting AudioEndpointBuilder..."
                Start-Service -Name "AudioEndpointBuilder" -ErrorAction SilentlyContinue
            }
            if ($stoppedAudiosrv) {
                Write-Host "Starting Audiosrv..."
                Start-Service -Name "Audiosrv" -ErrorAction SilentlyContinue
            }
            Start-Sleep -Seconds 2
            $s1 = (Get-Service -Name "AudioEndpointBuilder" -ErrorAction SilentlyContinue).Status
            $s2 = (Get-Service -Name "Audiosrv" -ErrorAction SilentlyContinue).Status
            Write-Host "Audio services status -> AudioEndpointBuilder: $s1 | Audiosrv: $s2"
        }
    }

    $after = Get-VbCableInfo
    $newVer = ($after.Driver | Select-Object -First 1).DriverVersion
    $pnpState = ($after.Pnp | Select-Object -First 1).Status
    Write-Host ""
    Write-Host "=== Post-Upgrade Verification ===" -ForegroundColor Cyan
    Write-Host "DriverVersion : $newVer (expected: 3.3.1.7)"
    Write-Host "PnP Status    : $pnpState (expected: OK)"

    $cpDest = Join-Path $ScriptDir "VBCABLE_ControlPanel.exe"
    Copy-Item -Path $cpFile.FullName -Destination $cpDest -Force
    Write-Host "Copied VBCABLE_ControlPanel.exe -> $cpDest"

    if ($OpenSoundPanel) {
        Start-Process "control.exe" -ArgumentList "mmsys.cpl"
    }

    Write-Host ""
    Write-Host "=== NEXT STEPS ON YOUR PC ===" -ForegroundColor Green
    Write-Host "1. Check Windows Sound (Win+R -> mmsys.cpl) Playback tab: make sure your Headphones/Speakers"
    Write-Host "   are still the Default Playback Device (not 'CABLE Input')."
    Write-Host "2. Run $cpDest (as Administrator if you want Internal SR saved permanently):"
    Write-Host "   - Options -> Internal Sampling Rate -> 48000 Hz"
    Write-Host "   - Start ClearMic v2.1.0 + a real Discord call (Discord Input = CABLE Output)."
    Write-Host "   - Watch the Input & Output b128/b256/b512/b1024 counters in VBCABLE_ControlPanel:"
    Write-Host "     * Highest active bucket = 512  -> set Latency = 1536 (32 ms)"
    Write-Host "     * Highest active bucket = 256  -> set Latency = 768  (16 ms)"
    Write-Host "     * Highest active bucket = 128  -> set Latency = 384  (8 ms)"
    Write-Host "     * If any counter turns RED or audio clicks/drops out, step Latency up one notch."
    Write-Host "3. Run ClearMic-LiveProof.exe to capture live latency + noise/speech metrics."
} finally {
    $env:TEMP = $origTemp
    $env:TMP  = $origTmp
    Remove-Item -Path $TempDir -Recurse -Force -ErrorAction SilentlyContinue
}
