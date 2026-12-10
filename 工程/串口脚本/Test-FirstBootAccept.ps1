# SPDX-License-Identifier: Apache-2.0
[CmdletBinding()]
param([Parameter(Mandatory = $true)][string]$OutputDirectory)
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'FirstBoot.Core.ps1')

$utf8 = [Text.UTF8Encoding]::new($false)
$lineEnd = [string][char]13 + [char]10
$nonce = '87654321f0e1d2c3'
$oldNonce = '0000111122223333'
$banner = 'NuttShell (NSH) NuttX-12.10.0'
$uname = 'NuttX 12.10.0 99aabbcc Dec 3 2026 17:01:43 arm aidk_ai_toy'
$apStatus = @(
    'AP state=READY(2) error=0 generation=1 heartbeat=300'
    'RPTUN state=CONNECTED(4) error=0 generation=1 flags=00000003'
    'CPU2 state=SCHEDULER_ONLINE(8) error=0 generation=1 heartbeat=298'
    'CPU2 core local=1 physical=2 vector=02098000 VTOR=02098000 MSP(init/run)=28001000/28001200'
    'CPU2 bootstrap entry=02098100 idle=28002100..28002500 ready=1 online=00000003 calls=0 boots=1'
)
$health1 = @(
    'AP supervisor state=HEALTHY(2) reason=NONE(0) generation=1 flags=0000001f'
    'Supervisor heartbeat primary/secondary=320/318 age=0/0 ms transport seq/age=0/0 ms healthy/sample=27547980/200 ms sample_sequence=105949'
    'Supervisor faults/recoveries/consecutive=0/0/0 injection=NONE(0) last_error=0'
    'Supervisor recurring=0 auto_attempts=0 lockouts=0 budget=0/0 window_ms=0 worker_stack=4096'
)
$health2 = $health1 -replace '320/318', '351/348'
$usb = 'mode=cdc blockdev=/dev/mmcsd0'
$ota = @(
    "bkota-status-begin request=$nonce generation=1"
    'active=A inactive=B cp=0x00011000+0x00080000 ap=0x00091000+0x001f0000'
    'pair=confirmed version=0.7.0+1 counter=1'
    'ap magic=12345678 version=1 state=2 error=0 generation=1 heartbeat=420'
    'manager state=0 phase=0 image=0 operation=0 progress=0/0 error=0'
    "bkota-status-end request=$nonce generation=1"
)
$data = 'BKDATA STATUS data=mounted type=0a732923 littlefs=yes'
$bootBytes = [string][char]255 + [char]0 + $lineEnd
$bootParts = @(($bootBytes + $banner + $lineEnd + 'n'), 'sh> ', ([string][char]27 + '['), 'K')
$defaultReplies = [ordered]@{
    identity = $uname
    ap_status = $apStatus
    health_1 = $health1
    health_2 = $health2
    usbmode = $usb
    ota = $ota
    data = $data
}
$fullCount = $defaultReplies.Count

function Assert-Equal($Actual, $Expected, [string]$Label) {
    if ($Actual -cne $Expected) { throw "$Label expected '$Expected' but was '$Actual'." }
}

function Invoke-Fixture($Case) {
    $replies = @{}
    foreach ($name in $defaultReplies.Keys) { $replies[$name] = $defaultReplies[$name] }
    foreach ($name in $Case.Override.Keys) { $replies[$name] = $Case.Override[$name] }
    $chunks = [Collections.Generic.List[object]]::new()
    $startParts = if ($Case.ContainsKey('Boot')) { $Case.Boot } else { $bootParts }
    $startMs = 300
    foreach ($part in $startParts) {
        $chunks.Add(@{ at = $startMs; text = $part })
        $startMs += 25
    }

    $raw = [IO.MemoryStream]::new()
    $events = [IO.StringWriter]::new()
    $session = New-FirstBootSession 'fixture' ([DateTime]'2026-12-04T02:00:00Z').ToUniversalTime() 5000 $nonce $raw $events
    $digest = [Collections.Generic.List[string]]::new()
    $rx = 0
    $wire = [Text.Encoding]::GetEncoding(28591)
    for ($ms = 0; $ms -le 30000 -and $null -eq $session.Terminal; $ms += 25) {
        while ($rx -lt $chunks.Count -and $chunks[$rx].at -le $ms) {
            $part = $chunks[$rx].text
            $digest.Add($part)
            $bytes = $wire.GetBytes($part)
            Receive-BootBytes $session $ms $bytes $bytes.Length
            $rx++
        }
        $step = Get-BootNextCommand $session $ms
        if ($null -eq $step) { continue }
        $index = $session.Frames.Count
        if ($index -ge $Case.Count) { throw "$($Case.Name) attempted unexpected write at $ms ms ($($step.Command))." }
        Assert-Equal $step.Name @($defaultReplies.Keys)[$index] "$($Case.Name) ordered command"
        if ($index -gt 0) { Assert-Equal $session.Board 'aidk_ai_toy_nuttx' "$($Case.Name) identity before write" }
        $wireText = Get-BootCommandWireText $step
        Assert-Equal $wireText ($step.Command + [char]10) "$($Case.Name) LF-delimited wire command"
        Start-BootCommand $session $ms $step
        Add-BootEvent $session $ms 'fixture_command_sent' @{ name = $step.Name; command = $step.Command; wire_hex = [BitConverter]::ToString($wire.GetBytes($wireText)) }
        $reply = $replies[$step.Name]
        $text = 'nsh> ' + $step.Command + $lineEnd + (@($reply) -join $lineEnd) + $lineEnd + 'nsh> '
        if ($Case.Transform -and $Case.Transform.Step -eq $step.Name) {
            $text = & $Case.Transform.Mutate $text $step.Command
        }
        $length = [Math]::Min(7, $text.Length)
        $chunks.Add(@{ at = $ms + 25; text = $text.Substring(0, $length) })
        $responseDelay = if ($Case.Delay -and $Case.Delay[$step.Name]) { $Case.Delay[$step.Name] } else { 50 }
        $chunks.Add(@{ at = $ms + $responseDelay; text = $text.Substring($length) })
    }
    $assessment = Measure-BootAcceptance $session
    $log = $events.ToString()
    $captured = $raw.ToArray()
    $raw.Dispose()
    $events.Dispose()
    if ($assessment.verdict -cne $Case.Verdict) {
        $states = $assessment.checks.GetEnumerator() | ForEach-Object { "$($_.Key)=$($_.Value.status)" }
        throw "$($Case.Name) verdict expected '$($Case.Verdict)' but was '$($assessment.verdict)' ($($assessment.session_end); $($states -join ', '))."
    }
    Assert-Equal $assessment.session_end $Case.End "$($Case.Name) session end"
    Assert-Equal $session.Frames.Count $Case.Count "$($Case.Name) command count"
    Assert-Equal ($wire.GetString($captured)) ($digest -join '') "$($Case.Name) exact raw bytes"
    foreach ($key in $Case.Check.Keys) {
        Assert-Equal $assessment.checks[$key].status $Case.Check[$key] "$($Case.Name) $key"
    }

    $lastEventAt = -1
    $parsedEvents = @($log -split '\r?\n' | Where-Object { $_ } | ForEach-Object { $_ | ConvertFrom-Json })
    foreach ($event in $parsedEvents) {
        if (-not $event.utc -or $event.elapsed_ms -lt $lastEventAt) { throw "$($Case.Name) invalid event time." }
        $lastEventAt = $event.elapsed_ms
    }
    $rawText = $wire.GetString($captured)
    foreach ($frame in $session.Frames) {
        if ($frame.prompt_offset -ge $frame.start_offset -or $frame.start_offset -gt $captured.Length) {
            throw "$($Case.Name) invalid frame start."
        }
        if (-not $frame.complete) { continue }
        if ($frame.echo_offset -lt $frame.start_offset -or $frame.response_end_offset -le $frame.echo_offset -or
            $frame.end_offset -le $frame.response_end_offset -or $frame.end_offset -gt $captured.Length -or
            $frame.end_ms -lt $frame.start_ms -or $frame.end_ms -gt $frame.deadline_ms) {
            throw "$($Case.Name) invalid frame boundary."
        }
        $startText = $rawText.Substring($frame.echo_offset, $frame.response_end_offset - $frame.echo_offset)
        if ($startText -cnotmatch ('^(?:nsh> )?' + [regex]::Escape($frame.command) + '\r?\n')) {
            throw "$($Case.Name) raw offset does not start at the matching echo."
        }
    }
    [ordered]@{
        fixture = $Case.Name
        origin = 'fixture'
        raw_bytes = $captured.Length
        acceptance = $assessment
        events = $parsedEvents
        raw = $captured
        events_log = $log
    }
}

$finished = 'commands_complete'
$cases = @(
    @{ Name = 'success'; Count = $fullCount; End = $finished; Verdict = 'pass'; Override = @{}; Check = @{ CPU2 = 'pass'; health = 'pass'; usb_rpmsg = 'pass'; ota_version = 'pass'; data_littlefs = 'pass' } }
    @{ Name = 'genie'; Count = 0; End = 'genie_detected'; Verdict = 'genie'; Override = @{}; Boot = @('wifi:I(580):bk_genie_', 'core_init success'); Check = @{ identity = 'unverified' } }
    @{ Name = 'silence'; Count = 0; End = 'silence'; Verdict = 'incomplete'; Override = @{}; Boot = @(); Check = @{ identity = 'unverified' } }
    @{ Name = 'banner_with_decoy_prompt'; Count = 0; End = 'nsh_prompt_missing'; Verdict = 'incomplete'; Override = @{}; Boot = @("NuttX aidk_ai_toy: waiting for nsh> $lineEnd"); Check = @{ identity = 'unverified' } }
    @{ Name = 'unrelated_nuttx_target'; Count = 1; End = 'identity_unconfirmed'; Verdict = 'wrong_or_unconfirmed_target'; Override = @{ identity = ($uname -replace 'aidk_ai_toy', 'aidk_ai_toy_other') }; Check = @{ identity = 'fail' } }
    @{ Name = 'expected_name_as_hostname'; Count = 1; End = 'identity_unconfirmed'; Verdict = 'wrong_or_unconfirmed_target'; Override = @{ identity = 'NuttX aidk_ai_toy 0.0.0 892be7ba7dc arm bk7258_t5ai' }; Check = @{ identity = 'fail' } }
    @{ Name = 'cpu2_failed'; Count = $fullCount; End = $finished; Verdict = 'fail'; Override = @{ ap_status = ($apStatus -replace 'SCHEDULER_ONLINE\(8\) error=0', 'FAILED(9) error=12') }; Check = @{ CPU2 = 'fail'; AP = 'pass'; RPTUN = 'pass' } }
    @{ Name = 'cpu2_wrong_mask'; Count = $fullCount; End = $finished; Verdict = 'fail'; Override = @{ ap_status = ($apStatus -replace 'online=00000003', 'online=00000001') }; Check = @{ CPU2 = 'fail' } }
    @{ Name = 'stalled_secondary'; Count = $fullCount; End = $finished; Verdict = 'fail'; Override = @{ health_2 = ($health2 -replace '351/348', '351/318') }; Check = @{ health = 'fail'; same_boot_generation = 'pass' } }
    @{ Name = 'recovered_fault'; Count = $fullCount; End = $finished; Verdict = 'fail'; Override = @{ health_2 = ($health2 -replace 'consecutive=0/0/0', 'consecutive=1/1/0') }; Check = @{ health = 'fail' } }
    @{ Name = 'usb_query_timeout'; Count = $fullCount; End = $finished; Verdict = 'fail'; Override = @{ usbmode = 'usbmode: status failed: -110' }; Delay = @{ usbmode = 10050 }; Check = @{ usb_rpmsg = 'fail'; usb_mode_cdc = 'unverified'; ota_manager_rpmsg = 'pass' } }
    @{ Name = 'usb_msc'; Count = $fullCount; End = $finished; Verdict = 'fail'; Override = @{ usbmode = 'mode=msc blockdev=/dev/mmcsd0' }; Check = @{ usb_rpmsg = 'pass'; usb_mode_cdc = 'fail' } }
    @{ Name = 'usb_none'; Count = $fullCount; End = $finished; Verdict = 'fail'; Override = @{ usbmode = 'mode=none blockdev=/dev/mmcsd0' }; Check = @{ usb_rpmsg = 'pass'; usb_mode_cdc = 'fail' } }
    @{ Name = 'ota_manager_timeout'; Count = $fullCount; End = $finished; Verdict = 'fail'; Override = @{ ota = ($ota -replace '^manager state=.*$', 'manager=unavailable error=-110') }; Delay = @{ ota = 5050 }; Check = @{ usb_rpmsg = 'pass'; ota_manager_rpmsg = 'fail'; ota_pair = 'pass'; ota_version = 'pass' } }
    @{ Name = 'wrong_version_counter'; Count = $fullCount; End = $finished; Verdict = 'fail'; Override = @{ ota = ($ota -replace 'version=0\.7\.0\+1 counter=1', 'version=0.7.0+2 counter=2') }; Check = @{ ota_pair = 'pass'; ota_version = 'fail' } }
    @{ Name = 'invalid_pair'; Count = $fullCount; End = $finished; Verdict = 'fail'; Override = @{ ota = ($ota -replace '^pair=confirmed.*$', 'pair=invalid error=-22') }; Check = @{ ota_pair = 'fail'; ota_version = 'unverified' } }
    @{ Name = 'stale_ota_nonce'; Count = $fullCount; End = $finished; Verdict = 'fail'; Override = @{ ota = ($ota -replace $nonce, $oldNonce) }; Check = @{ ota_frame = 'fail'; ota_pair = 'unverified' } }
    @{ Name = 'ota_pair_after_end'; Count = $fullCount; End = $finished; Verdict = 'incomplete'; Override = @{ ota = @($ota[0], $ota[1], $ota[3], $ota[4], $ota[5], $ota[2]) }; Check = @{ ota_frame = 'pass'; ota_pair = 'unverified'; ota_version = 'unverified' } }
    @{ Name = 'ota_generation_change'; Count = $fullCount; End = $finished; Verdict = 'boot_epoch_changed'; Override = @{ ota = ($ota -replace "^bkota-status-end request=$nonce generation=1", "bkota-status-end request=$nonce generation=2") }; Check = @{ ota_frame = 'fail'; same_boot_generation = 'fail' } }
    @{ Name = 'health_generation_change'; Count = $fullCount; End = $finished; Verdict = 'boot_epoch_changed'; Override = @{ health_2 = ($health2 -replace 'generation=1', 'generation=2') }; Check = @{ health = 'fail'; same_boot_generation = 'fail' } }
    @{ Name = 'littlefs_missing'; Count = $fullCount; End = $finished; Verdict = 'fail'; Override = @{ data = 'BKDATA STATUS data=absent ret=-2' }; Check = @{ data_littlefs = 'fail' } }
    @{ Name = 'console_restarts'; Count = 3; End = 'console_epoch_changed'; Verdict = 'boot_epoch_changed'; Override = @{ health_1 = $banner }; Check = @{ same_boot_generation = 'fail' } }
    @{ Name = 'stale_uname_before_echo'; Count = 1; End = 'identity_unconfirmed'; Verdict = 'wrong_or_unconfirmed_target'; Override = @{}; Transform = @{ Step = 'identity'; Mutate = { param($text, $cmd) "$uname$lineEnd" + ($text -replace 'NuttX [^\r\n]+', 'nsh: uname: command not found') } }; Check = @{ identity = 'fail' } }
    @{ Name = 'partial_identity_no_prompt'; Count = 1; End = 'command_incomplete'; Verdict = 'incomplete'; Override = @{}; Transform = @{ Step = 'identity'; Mutate = { param($text, $cmd) $text -replace 'nsh> $', 'ns' } }; Check = @{ identity = 'unverified' } }
    @{ Name = 'missing_command_echo'; Count = 2; End = 'command_incomplete'; Verdict = 'incomplete'; Override = @{}; Transform = @{ Step = 'ap_status'; Mutate = { param($text, $cmd) $text.Substring($text.IndexOf([char]10) + 1) } }; Check = @{ AP = 'unverified'; CPU2 = 'unverified' } }
    @{ Name = 'duplicate_health_line'; Count = $fullCount; End = $finished; Verdict = 'incomplete'; Override = @{ health_2 = $health2 + $health2[1] }; Check = @{ health = 'unverified' } }
)
[IO.Directory]::CreateDirectory([IO.Path]::GetFullPath($OutputDirectory)) | Out-Null
$results = foreach ($case in $cases) {
    $result = Invoke-Fixture $case
    if ($case.Name -eq 'success') {
        [IO.File]::WriteAllBytes((Join-Path $OutputDirectory 'fixture-success.serial.raw'), $result.raw)
        [IO.File]::WriteAllText((Join-Path $OutputDirectory 'fixture-success.events.jsonl'), $result.events_log, $utf8)
    }
    $result.Remove('raw')
    $result.Remove('events_log')
    $result
    Write-Host ('PASS {0,-30} {1} ({2} writes)' -f $case.Name, $result.acceptance.verdict, $case.Count)
}
$suite = [ordered]@{
    origin = 'fixture'
    serial_port_accessed = $false
    powershell = $PSVersionTable.PSVersion.ToString()
    scenarios_passed = $results.Count
    cases = $results
}
[IO.File]::WriteAllText((Join-Path $OutputDirectory 'fixture-results.json'), ($suite | ConvertTo-Json -Depth 14), $utf8)
Write-Host "$($results.Count) fixture scenarios passed. No serial port was accessed."
