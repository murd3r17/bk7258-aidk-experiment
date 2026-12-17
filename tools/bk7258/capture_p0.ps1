# SPDX-License-Identifier: Apache-2.0
# PowerShell 7. Only the CH340 debug UART receives commands.
param(
    [Parameter(Mandatory)][ValidatePattern('^COM[0-9]+$')][string]$Port,
    [Parameter(Mandatory)][string]$OutputFile,
    [ValidateRange(2,3600)][int]$Count = 15,
    [ValidateRange(1,60)][int]$Interval = 4,
    [ValidateRange(0,3600)][int]$ResourceEvery = 0,
    [switch]$LocalOnly
)
$ErrorActionPreference = 'Stop'
$ports = Get-PnpDevice -PresentOnly -Class Ports
$uart = $ports | Where-Object {
    $_.InstanceId -like 'USB\VID_1A86&PID_7523\*' -and $_.FriendlyName.EndsWith("($Port)")
}
if (!$uart) { throw 'Expected the CH340 debug port' }
$serial = [System.IO.Ports.SerialPort]::new($Port,115200,'None',8,'One')
$serial.WriteTimeout = 1000
$path = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($OutputFile)
$stream = [IO.File]::Open($path, 'CreateNew', 'Write', 'Read')
$writer = [IO.StreamWriter]::new($stream)
$writer.AutoFlush = $true
function Read-BoardReply([string]$Command) {
    $start = [DateTimeOffset]::Now.ToString('o')
    $prior = $serial.ReadExisting()
    $serial.Write("$Command`r")
    $timer = [Diagnostics.Stopwatch]::StartNew()
    $reply = ''
    do {
        Start-Sleep -Milliseconds 80
        $reply += $serial.ReadExisting()
    } until ($reply -match '(?m)^nsh> ' -or $timer.ElapsedMilliseconds -gt 14000)
    $writer.WriteLine(([ordered]@{time=$start; command=$Command; prior=$prior; reply=$reply;
        elapsed_ms=$timer.ElapsedMilliseconds} | ConvertTo-Json -Compress))
    if ($reply -notmatch '(?m)^nsh> ') { throw "NSH timeout on $Command" }
    return $reply
}
try {
    $serial.Open()
    Start-Sleep -Milliseconds 400
    $null = Read-BoardReply ''
    if ((Read-BoardReply 'uname -a') -notmatch 'NuttX .*aidk_ai_toy') { throw 'Unknown board' }
    $previous = $null
    $generation = $null
    for ($i=0; $i -lt $Count; $i++) {
        if ($i) { Start-Sleep -Seconds $Interval }
        $s = Read-BoardReply 'apctl status'
        # Collect a fault timeline without issuing any RPMsg request.
        if ($LocalOnly) { continue }
        if ($s -match 'FAULTED|SECONDARY_TIMEOUT|error=-?[1-9]') { throw 'Fault recorded' }
        if ($s -notmatch '(?m)^CPU2 state=SCHEDULER_ONLINE\(8\) error=0 generation=(\d+) heartbeat=(\d+)\r+$') {
            Write-Warning 'Incomplete CPU2 sample'
            continue
        }
        $gen = $Matches[1]
        $now = [long]$Matches[2]
        if ($generation -and $generation -ne $gen) { throw 'Generation changed' }
        $generation = $gen
        if ($null -ne $previous -and $now -le $previous) { throw 'CPU2 heartbeat did not advance' }
        if ($null -ne $previous -and
            $s -match "(?m)^AP state=READY\(2\) error=0 generation=$gen " -and
            $s -match "(?m)^RPTUN state=CONNECTED\(4\) error=0 generation=$gen " -and
            $s -match "(?m)^AP supervisor state=HEALTHY\(2\) reason=NONE\(0\) generation=$gen ") {
            if ($i -eq 1 -or $i -eq $Count-1) {
                $mode = Read-BoardReply 'usbmode status'
                if ($mode -notmatch '(?m)^mode=cdc blockdev=/dev/mmcsd0\r+$') { throw 'CDC not confirmed' }
            }
            if ($ResourceEvery -and (($i-1) % $ResourceEvery -eq 0 -or $i -eq $Count-1)) {
                $usage = Read-BoardReply 'bkhealth resources'
                "sample=$($i+1) cpu2=$now"
                $usage -split '[\r\n]+' -match 'BKHEALTH RESOURCES AP|largest_free='
            }
        }
        $previous = $now
    }
} finally {
    $serial.Dispose()
    $writer.Dispose()
}
