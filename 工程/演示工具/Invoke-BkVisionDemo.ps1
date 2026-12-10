# SPDX-License-Identifier: Apache-2.0
<#
.SYNOPSIS
Captures CP snapshot and short video evidence after successful first-boot acceptance.
.PARAMETER FirstBootAcceptance
Live acceptance.json from FirstBootAccept, alongside its serial.raw.
.PARAMETER OutputDirectory
Evidence directory. The script will refuse to overwrite an earlier run.
.PARAMETER Port
Optional current CH340 USB2 COM number. Must match first-boot evidence.
.PARAMETER RecordSeconds
Video duration in seconds. Default is 3.
.PARAMETER CheckRecord
Read back the exact recorded file on the board and include its size and full-file FNV-1a.
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)]
    [string]$FirstBootAcceptance,

    [Parameter(Mandatory = $true)]
    [string]$OutputDirectory,

    [ValidatePattern('^COM[1-9][0-9]*$')]
    [string]$Port,

    [ValidateRange(1, 60)]
    [int]$RecordSeconds = 3,

    [switch]$CheckRecord,

    [string]$FirstBootCore
)

$ErrorActionPreference = 'Stop'
if (-not $FirstBootCore) {
    $FirstBootCore = Join-Path (Split-Path -Parent $PSScriptRoot) '串口脚本/FirstBoot.Core.ps1'
}
. $FirstBootCore
. (Join-Path $PSScriptRoot 'BkVisionDemo.Core.ps1')

function Get-DemoCh340Port([string]$Expected) {
    if ([IO.Ports.SerialPort]::GetPortNames() -notcontains $Expected) {
        throw "$Expected is missing. Connect the accepted board's USB TO UART (USB2)."
    }
    $devices = @(Get-CimInstance -ClassName Win32_PnPEntity -Filter "PNPClass='Ports'" | Where-Object {
        $_.Name -match ('\(' + [regex]::Escape($Expected) + '\)\s*$') -and
        $_.PNPDeviceID -match '^USB\\VID_1A86&PID_7523(?:[&\\]|$)' -and $_.ConfigManagerErrorCode -eq 0
    })
    if ($devices.Count -ne 1) { throw "$Expected is not a present CH340 USB VID_1A86 PID_7523 port." }
    [ordered]@{ port = $Expected.ToUpperInvariant(); hardware = 'USB VID_1A86 PID_7523'; name = $devices[0].Name }
}

$outputPath = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($OutputDirectory)
$bootPath = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($FirstBootAcceptance)
$rawPath = Join-Path $outputPath 'serial.raw'
$eventsPath = Join-Path $outputPath 'events.jsonl'
$reportPath = Join-Path $outputPath 'serial-demo.json'
$utf8 = [Text.UTF8Encoding]::new($false)
$raw = $null
$eventWriter = $null
$reportStream = $null
$serial = $null
$session = $null
$device = $null
$prior = $null
$clock = [Diagnostics.Stopwatch]::new()
$closeError = $null
try {
    if ((Test-Path -LiteralPath $rawPath) -or (Test-Path -LiteralPath $eventsPath) -or (Test-Path -LiteralPath $reportPath)) {
        throw "Select a new evidence directory. Evidence already exists at $outputPath."
    }
    [IO.Directory]::CreateDirectory($outputPath) | Out-Null
    $reportStream = [IO.File]::Open($reportPath, [IO.FileMode]::CreateNew, [IO.FileAccess]::Write, [IO.FileShare]::Read)
    $raw = [IO.File]::Open($rawPath, [IO.FileMode]::CreateNew, [IO.FileAccess]::Write, [IO.FileShare]::Read)
    $eventStream = [IO.File]::Open($eventsPath, [IO.FileMode]::CreateNew, [IO.FileAccess]::Write, [IO.FileShare]::Read)
    $eventWriter = [IO.StreamWriter]::new($eventStream, $utf8)
    $session = New-FirstBootSession 'serial' ([DateTime]::UtcNow) 10000 ([Guid]::NewGuid().ToString('N')) $raw $eventWriter
    $demo = New-BkVisionDemo $session $RecordSeconds $CheckRecord.IsPresent 0

    $hash = [Security.Cryptography.SHA256]::Create()
    try {
        $bootBytes = [IO.File]::ReadAllBytes($bootPath)
        $prior = [ordered]@{ file = $bootPath; sha256 = [BitConverter]::ToString($hash.ComputeHash($bootBytes)).Replace('-', '').ToLowerInvariant() }
        $bootText = $utf8.GetString($bootBytes).TrimStart([char]0xFEFF)
        $boot = $bootText | ConvertFrom-Json
    } finally { $hash.Dispose() }
    if (-not (Test-DemoFirstBoot $boot $Port 'serial')) {
        Stop-BootSession $session 0 'boot_evidence_unqualified' @{ message = 'Live first boot must pass on the same CH340 COM with an image SHA-256.' }
    } else {
        $bootRaw = Join-Path (Split-Path -Parent $bootPath) 'serial.raw'
        $bootLength = (Get-Item -LiteralPath $bootRaw).Length
        $bootHash = (Get-FileHash -LiteralPath $bootRaw -Algorithm SHA256).Hash.ToLowerInvariant()
        if ($bootLength -ne $boot.raw.bytes -or $bootHash -cne $boot.raw.sha256) {
            Stop-BootSession $session 0 'boot_evidence_unqualified' @{ message = 'First-boot raw byte count or SHA-256 does not match the report.' }
        } else {
            $prior.image_sha256_operator_supplied = $boot.image_sha256_operator_supplied
            $prior.raw_sha256 = $bootHash
            $demo.BootGeneration = [long]$boot.acceptance.checks.same_boot_generation.detail.generations.AP
            $device = Get-DemoCh340Port $boot.port.port
            $serial = [IO.Ports.SerialPort]::new($device.port, 115200, 'None', 8, 'One')
            $serial.Handshake = 'None'
            $serial.DtrEnable = $false
            $serial.RtsEnable = $false
            $serial.ReadTimeout = 80
            $serial.WriteTimeout = 800
            $serial.Open()
            $session.StartedUtc = [DateTime]::UtcNow
            $clock.Start()
            Add-BootEvent $session 0 'port_open' $device
            Write-Host "Capturing CP console on $($device.port) at 115200 8N1."
            $buffer = New-Object byte[] 8192
            while ($null -eq $session.Terminal) {
                $available = $serial.BytesToRead
                if ($available -gt 0) {
                    $read = 0
                    try { $read = $serial.Read($buffer, 0, [Math]::Min($available, $buffer.Length)) }
                    catch [TimeoutException] { $read = 0 }
                    Receive-BootBytes $session $clock.ElapsedMilliseconds $buffer $read
                }
                $at = $clock.ElapsedMilliseconds
                $step = Get-BkVisionDemoStep $demo $at
                if ($step -and $serial.BytesToRead -eq 0) {
                    Start-BkVisionDemoStep $demo $step $at
                    $serial.Write((Get-BootCommandWireText $step))
                    Add-BootEvent $session $clock.ElapsedMilliseconds 'command_written' @{ name = $step.Name }
                    if ($step.Command) { Write-Host "Sent $($step.Command)" }
                }
                if ($available -eq 0 -and $null -eq $session.Terminal) { Start-Sleep -Milliseconds 10 }
            }
        }
    }
} catch {
    if ($null -eq $session) {
        [Console]::Error.WriteLine($_.Exception.Message)
        exit 3
    }
    Stop-BootSession $session $clock.ElapsedMilliseconds 'capture_error' @{ message = $_.Exception.Message }
} finally {
    try {
        if ($serial) { $serial.Dispose() }
    } catch { $closeError = $_.Exception.Message }
    finally {
        try {
            if ($raw) { $raw.Dispose() }
        } finally {
            if ($eventWriter) { $eventWriter.Dispose() }
            if ($null -eq $session -and $reportStream) { $reportStream.Dispose() }
        }
    }
}

try {
    $report = New-BkVisionDemoReport $demo $prior $device $rawPath
    if ($closeError) {
        $report.verdict = 'capture_error'
        $report['close_error'] = $closeError
    }
    $reportBytes = $utf8.GetBytes(($report | ConvertTo-Json -Depth 14))
    $reportStream.Write($reportBytes, 0, $reportBytes.Length)
} catch {
    [Console]::Error.WriteLine($_.Exception.Message)
    exit 3
} finally {
    $reportStream.Dispose()
}
Write-Host "Result: $($report.verdict) ($($report.session_end))"
Write-Output $reportPath
if ($report.verdict -eq 'pass') { exit 0 }
if ($report.verdict -eq 'capture_error') { exit 3 }
exit 2
