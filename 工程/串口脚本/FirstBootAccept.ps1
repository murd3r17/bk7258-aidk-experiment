# SPDX-License-Identifier: Apache-2.0
<#
.SYNOPSIS
Captures and checks the first boot of the signed BK7258 AIDK AI Toy openVela image.
.PARAMETER Port
The USB2 CH340 COM number. With one matching port, selection is automatic.
.PARAMETER BootWaitSec
Maximum wait for a fresh NSH prompt, counted from opening the UART.
.PARAMETER OutputRoot
Where a new acceptance record directory will be created.
.PARAMETER ImageSha256
SHA-256 of the candidate actually used. Copied into the report as operator-supplied provenance.
#>
[CmdletBinding()]
param(
    [ValidatePattern('^COM[1-9][0-9]*$')]
    [string]$Port,

    [ValidateRange(5, 120)]
    [int]$BootWaitSec = 45,

    [string]$OutputRoot = (Join-Path (Split-Path (Split-Path $PSScriptRoot)) '上板记录'),

    [ValidatePattern('^[0-9a-fA-F]{64}$')]
    [string]$ImageSha256
)

$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'FirstBoot.Core.ps1')

function Get-Ch340Port([string]$RequestedPort) {
    # GetPortNames and the PnP inventory enumerate devices without opening a port.
    $present = @([IO.Ports.SerialPort]::GetPortNames())
    $candidates = @(Get-CimInstance -ClassName Win32_PnPEntity -Filter "PNPClass='Ports'" |
        ForEach-Object {
            $portMatch = [regex]::Match([string]$_.Name, '\((COM[1-9][0-9]*)\)\s*$', 'IgnoreCase')
            if ($portMatch.Success -and $present -contains $portMatch.Groups[1].Value -and
                $_.PNPDeviceID -match '^USB\\VID_1A86&PID_7523(?:[&\\]|$)' -and
                $_.ConfigManagerErrorCode -eq 0) {
                [pscustomobject]@{
                    port = $portMatch.Groups[1].Value.ToUpperInvariant()
                    hardware = 'USB VID_1A86 PID_7523'
                    name = $_.Name
                }
            }
        } | Sort-Object -Property port -Unique)
    if ($RequestedPort) {
        $selected = @($candidates | Where-Object { $_.port -eq $RequestedPort })
        if ($selected.Count -ne 1) {
            throw "$RequestedPort is not a present CH340 USB VID_1A86 PID_7523 port."
        }
        return $selected[0]
    }
    if ($candidates.Count -eq 1) { return $candidates[0] }
    if ($candidates.Count -eq 0) { throw 'No present CH340 found. Connect the board USB TO UART (USB2).' }
    throw "Several CH340 ports found ($($candidates.port -join ', ')). Specify the board USB2 port with -Port."
}

$utc = [DateTime]::UtcNow
$requestId = [Guid]::NewGuid().ToString('N').Substring(0, 16)
$run = 'FirstBoot_{0}_{1}' -f (Get-Date -Format 'yyyyMMdd_HHmmss'), $requestId.Substring(0, 8)
$record = Join-Path ([IO.Path]::GetFullPath($OutputRoot)) $run
[IO.Directory]::CreateDirectory($record) | Out-Null
$rawPath = Join-Path $record 'serial.raw'
$eventsPath = Join-Path $record 'events.jsonl'
$utf8 = [Text.UTF8Encoding]::new($false)
$raw = [IO.File]::Open($rawPath, [IO.FileMode]::CreateNew, [IO.FileAccess]::Write, [IO.FileShare]::Read)
$eventWriter = $null
$serial = $null
$device = $null
$session = $null
$clock = [Diagnostics.Stopwatch]::new()
$stage = 'port_selection_error'
$closeError = $null
try {
    $eventWriter = [IO.StreamWriter]::new($eventsPath, $false, $utf8)
    $session = New-FirstBootSession 'serial' $utc ($BootWaitSec * 1000) $requestId $raw $eventWriter
    $device = Get-Ch340Port $Port
    $stage = 'serial_io_error'

    # Exact-byte capture uses the same Windows SerialPort configuration and bounded read loop
    # as upstream tools/windows-hardware-debug/scripts/serial_capture.ps1 at e34ee013.
    # Its command feature uses delays. Here writes are gated by framed responses in the core.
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
    Write-Host "Listening on $($device.port) at 115200 8N1. Start the board manually if needed."
    Write-Host "Record: $record"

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
        $step = Get-BootNextCommand $session $at
        if ($null -ne $step -and $serial.BytesToRead -eq 0) {
            Start-BootCommand $session $at $step
            $serial.Write((Get-BootCommandWireText $step))
            Add-BootEvent $session $clock.ElapsedMilliseconds 'command_written' @{ name = $step.Name }
            Write-Host "Sent $($step.Command)"
        }
        if ($available -eq 0 -and $null -eq $session.Terminal) { Start-Sleep -Milliseconds 10 }
    }
}
catch {
    if ($null -eq $session) { throw }
    Stop-BootSession $session $clock.ElapsedMilliseconds $stage @{ message = $_.Exception.Message }
}
finally {
    try {
        if ($null -ne $serial) { $serial.Dispose() }
    }
    catch { $closeError = $_.Exception.Message }
    finally {
        try { $raw.Dispose() }
        finally { if ($null -ne $eventWriter) { $eventWriter.Dispose() } }
    }
}
$assessment = Measure-BootAcceptance $session
if ($null -ne $closeError) {
    $assessment.verdict = 'capture_error'
    $assessment['close_error'] = $closeError
}
$report = [ordered]@{
    schema = 1
    origin = 'serial'
    started_utc = $session.StartedUtc.ToString('o')
    ended_utc = [DateTime]::UtcNow.ToString('o')
    port = $device
    settings = @{ baud = 115200; data_bits = 8; parity = 'none'; stop_bits = 1; flow_control = 'none'; dtr = $false; rts = $false }
    image_sha256_operator_supplied = if ($ImageSha256) { $ImageSha256.ToLowerInvariant() } else { $null }
    raw = @{ file = 'serial.raw'; bytes = $session.Bytes; sha256 = (Get-FileHash -LiteralPath $rawPath -Algorithm SHA256).Hash.ToLowerInvariant() }
    events = 'events.jsonl'
    acceptance = $assessment
}
[IO.File]::WriteAllText((Join-Path $record 'acceptance.json'), ($report | ConvertTo-Json -Depth 12), $utf8)
foreach ($key in $assessment.checks.Keys) { Write-Host ('  {0,-22} {1}' -f $key, $assessment.checks[$key].status) }
Write-Host "Result: $($assessment.verdict) ($($session.Terminal))"
Write-Host "Record: $record"
if ($assessment.verdict -eq 'pass') { exit 0 }
if ($assessment.verdict -eq 'capture_error') { exit 3 }
exit 2
