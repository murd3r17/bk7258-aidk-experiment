# SPDX-License-Identifier: Apache-2.0
[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)]
    [string]$OutputDirectory,

    [string]$MediaFixtureMetadata,

    [string]$FirstBootCore
)

$ErrorActionPreference = 'Stop'
if (-not $FirstBootCore) {
    $FirstBootCore = Join-Path (Split-Path -Parent $PSScriptRoot) '串口脚本/FirstBoot.Core.ps1'
}
. $FirstBootCore
. (Join-Path $PSScriptRoot 'BkVisionDemo.Core.ps1')

function Assert-Equal($Actual, $Expected, [string]$Label) {
    if ($Actual -cne $Expected) { throw "$Label expected '$Expected' but got '$Actual'." }
}

$outputPath = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($OutputDirectory)
if (Test-Path -LiteralPath $outputPath) { throw 'Select a new fixture output directory.' }
$bootDir = Join-Path $outputPath 'first-boot'
$serialDir = Join-Path $outputPath 'serial'
[IO.Directory]::CreateDirectory($serialDir) | Out-Null
$bootTest = Join-Path (Split-Path -Parent $FirstBootCore) 'Test-FirstBootAccept.ps1'
& $bootTest -OutputDirectory $bootDir
$utf8 = [Text.UTF8Encoding]::new($false)
$lineEnd = "`r`n"
$latin1 = [Text.Encoding]::GetEncoding(28591)
$bootSuite = Get-Content -Raw -LiteralPath (Join-Path $bootDir 'fixture-results.json') | ConvertFrom-Json
$bootRawPath = Join-Path $bootDir 'serial.raw'
Copy-Item -LiteralPath (Join-Path $bootDir 'fixture-success.serial.raw') -Destination $bootRawPath
Copy-Item -LiteralPath (Join-Path $bootDir 'fixture-success.events.jsonl') -Destination (Join-Path $bootDir 'events.jsonl')
$sha = '0123456789abcdef' * 4
$device = @{ port = 'COM37'; hardware = 'USB VID_1A86 PID_7523'; name = 'Synthetic CH340 (COM37)' }
$boot = [ordered]@{
    schema = 1
    origin = 'fixture'
    port = $device
    image_sha256_operator_supplied = $sha
    raw = @{ file = 'serial.raw'; bytes = (Get-Item -LiteralPath $bootRawPath).Length; sha256 = (Get-FileHash -LiteralPath $bootRawPath).Hash.ToLowerInvariant() }
    events = 'events.jsonl'
    acceptance = ($bootSuite.cases | Where-Object fixture -eq 'success').acceptance
}
$acceptancePath = Join-Path $bootDir 'acceptance.json'
[IO.File]::WriteAllText($acceptancePath, ($boot | ConvertTo-Json -Depth 14), $utf8)
$boot = Get-Content -Raw -LiteralPath $acceptancePath | ConvertFrom-Json
Assert-Equal (Test-DemoFirstBoot $boot 'COM37' 'fixture') $true 'passing fixture before any writes'
Assert-Equal (Test-DemoFirstBoot $boot 'COM37' 'serial') $false 'live stage rejects fixture'
Assert-Equal (Test-DemoFirstBoot $boot 'COM38' 'fixture') $false 'other COM rejected'
$prior = @{
    file = $acceptancePath
    sha256 = (Get-FileHash -LiteralPath $acceptancePath).Hash.ToLowerInvariant()
    image_sha256_operator_supplied = $sha
    raw_sha256 = $boot.raw.sha256
}

$snapshot = 'BKVISION SNAPSHOT width=640 height=480 fourcc=4745504a bytes_used=20487 capture_sequence=0 soi=yes eoi=yes v4l2_error=no privacy=metadata-only storage=disabled'
$record = 'BKVISION RECORD frames=91 elapsed_ms=3000 bytes=2029588 width=640 height=480 file=/recordings/video-cfa87632-00000001.avi audio=none'
$check = 'BKVISION CHECK bytes=2029588 header_frames=91 fnv1a=0123cdef width=640 height=480 file=/recordings/video-cfa87632-00000001.avi mount=read-only'
$timing = '[12/09/26 00:37:09] BKVISION RECORD session=cfa87632 sequence=00000001 frames=91 timed_frames=91 first_us=9999000 last_us=12999000 span_us=3000000 gap_count=90 max_gap_us=35000 seq_missing=0 seq_repeats=0 seq_backwards=0 timestamp_errors=0'
$defaultReplies = @{
    identity = 'NuttX 12.10.0 99aabbcc Dec 3 2026 17:01:43 arm aidk_ai_toy'
    ap_status = @(
        'AP state=READY(2) error=0 generation=1 heartbeat=300'
        'RPTUN state=CONNECTED(4) error=0 generation=1 flags=00000003'
        'CPU2 state=SCHEDULER_ONLINE(8) error=0 generation=1 heartbeat=298'
    )
    snapshot = $snapshot
    record = $record
    check_record = $check
}
$commands = @{
    prompt_probe = ''
    identity = 'uname -a'
    ap_status = 'apctl status'
    snapshot = 'bkvision snapshot'
    record = 'bkvision record 3'
    check_record = 'bkvision check-record cfa87632 00000001'
}

function Invoke-DemoFixture($Case) {
    $raw = [IO.MemoryStream]::new()
    $events = [IO.StringWriter]::new()
    $session = New-FirstBootSession 'fixture' ([DateTime]::UtcNow) 10000 'synthetic-bkvision' $raw $events
    $seconds = if ($Case.Seconds) { $Case.Seconds } else { 3 }
    $demo = New-BkVisionDemo $session $seconds ([bool]$Case.Check) 1
    $steps = [Collections.Generic.List[string]]::new()
    $chunks = [Collections.Generic.Queue[object]]::new()
    $expectedRaw = [Text.StringBuilder]::new()
    if ($Case.InitialText) { $chunks.Enqueue(@{ at = 200; text = $Case.InitialText }) }
    for ($at = 0; $at -le 395000 -and $null -eq $session.Terminal; $at += 25) {
        while ($chunks.Count -gt 0 -and $chunks.Peek().at -le $at) {
            $chunk = $chunks.Dequeue().text
            [void]$expectedRaw.Append($chunk)
            $bytes = $latin1.GetBytes($chunk)
            Receive-BootBytes $session $at $bytes $bytes.Length
        }
        $step = Get-BkVisionDemoStep $demo $at
        if (-not $step) { continue }
        $steps.Add($step.Name)
        $expectedCommand = switch ($step.Name) {
            'check_record' { if ($Case.CheckCommand) { $Case.CheckCommand } else { $commands.check_record } }
            'record' { "bkvision record $seconds" }
            default { $commands[$step.Name] }
        }
        Assert-Equal $step.Command $expectedCommand "$($Case.Name) command"
        Start-BkVisionDemoStep $demo $step $at
        Add-BootEvent $session $at 'fixture_command_written' @{ name = $step.Name; line_end = 'LF' }
        if ($step.Name -eq 'prompt_probe') {
            if (-not $Case.Silent) { $chunks.Enqueue(@{ at = $at + 25; text = 'nsh> ' }) }
            continue
        }
        $reply = $defaultReplies[$step.Name]
        if ($Case.Overrides -and $Case.Overrides.ContainsKey($step.Name)) { $reply = $Case.Overrides[$step.Name] }
        $prompt = 'nsh> '
        if ($step.Name -eq 'record' -and $Case.AfterRecordPrompt) {
            $prompt += $Case.AfterRecordPrompt + $lineEnd
        }
        $message = 'nsh> ' + $step.Command + $lineEnd + (@($reply) -join $lineEnd) + $lineEnd + $prompt
        if ($Case.MissingEcho -eq $step.Name) {
            $message = $message.Substring($message.IndexOf([char]10) + 1)
        } elseif ($Case.Stale -eq $step.Name) {
            $message = $snapshot + $lineEnd + ($message -replace 'BKVISION SNAPSHOT width=[^\r\n]*', 'no scoped result')
        }
        $delay = if ($Case.Delay -and $Case.Delay.ContainsKey($step.Name)) { $Case.Delay[$step.Name] } elseif ($step.Name -eq 'record') { 3100 } else { 75 }
        $chunks.Enqueue(@{ at = $at + 25; text = $message.Substring(0, 7) })
        $chunks.Enqueue(@{ at = $at + $delay; text = $message.Substring(7) })
    }
    $captured = $raw.ToArray()
    $eventText = $events.ToString()
    $raw.Dispose()
    $events.Dispose()
    Assert-Equal $session.Terminal $Case.End "$($Case.Name) terminal"
    Assert-Equal (Get-BkVisionDemoVerdict $session) $Case.Verdict "$($Case.Name) verdict"
    Assert-Equal ($steps -join ',') $Case.Steps "$($Case.Name) ordered writes"
    Assert-Equal $latin1.GetString($captured) $expectedRaw.ToString() "$($Case.Name) raw bytes"
    Assert-Equal ($null -ne $demo.Timing) ([bool]$Case.Timing) "$($Case.Name) optional timing"
    if ($Case.Export) {
        $rawPath = Join-Path $serialDir 'serial.raw'
        [IO.File]::WriteAllBytes($rawPath, $captured)
        [IO.File]::WriteAllText((Join-Path $serialDir 'events.jsonl'), $eventText, $utf8)
        $report = New-BkVisionDemoReport $demo $prior $device $rawPath
        Assert-Equal $report.record.frames $Case.Frames 'frame count'
        Assert-Equal $report.check_record.fnv1a32 $Case.Fnv1a32 'full-file FNV-1a'
        [IO.File]::WriteAllText((Join-Path $serialDir 'serial-demo.json'), ($report | ConvertTo-Json -Depth 14), $utf8)
    }
    Write-Host "PASS $($Case.Name) ($($Case.End))"
}

$probe = 'prompt_probe'
$identity = "$probe,identity"
$ap = "$identity,ap_status"
$snap = "$ap,snapshot"
$rec = "$snap,record"
$checked = "$rec,check_record"
$cases = @(
    @{ Name = 'default_checked'; End = 'commands_complete'; Verdict = 'pass'; Steps = $checked; Check = $true; Delay = @{ check_record = 220000 }; Export = -not $MediaFixtureMetadata; Frames = 91; Fnv1a32 = '0123cdef' }
    @{ Name = 'cp_syslog_after_prompt'; End = 'commands_complete'; Verdict = 'pass'; Steps = $checked; Check = $true; AfterRecordPrompt = '[   60.408344] [ 8] [  INFO] [cp] [cal] ' }
    @{ Name = 'non_prompt_command_text'; End = 'command_timeout'; Verdict = 'fail'; Steps = $rec; AfterRecordPrompt = '[   60.408344] this is not a CP log' }
    @{ Name = 'already_visible_prompt'; End = 'commands_complete'; Verdict = 'pass'; Steps = 'identity,ap_status,snapshot,record'; InitialText = 'nsh> ' }
    @{ Name = 'audio_diagnostic_timing'; End = 'commands_complete'; Verdict = 'pass'; Steps = $rec; Timing = $true; Overrides = @{ record = @($timing, $record) } }
    @{ Name = 'unrelated_ap_timing'; End = 'commands_complete'; Verdict = 'pass'; Steps = $rec; Overrides = @{ record = @($timing.Replace('cfa87632', 'cfa87631'), $record) } }
    @{ Name = 'silence'; End = 'silence'; Verdict = 'blocked'; Steps = $probe; Silent = $true }
    @{ Name = 'genie'; End = 'genie_detected'; Verdict = 'blocked'; Steps = ''; InitialText = "bk_genie_core_init success$lineEnd" }
    @{ Name = 'wrong_target'; End = 'identity_unconfirmed'; Verdict = 'blocked'; Steps = $identity; Overrides = @{ identity = $defaultReplies.identity.Replace('aidk_ai_toy', 't5ai_core') } }
    @{ Name = 'mismatched_generation'; End = 'ap_status_unconfirmed'; Verdict = 'blocked'; Steps = $ap; Overrides = @{ ap_status = $defaultReplies.ap_status -replace 'generation=1', 'generation=2' } }
    @{ Name = 'bad_jpeg'; End = 'snapshot_unconfirmed'; Verdict = 'fail'; Steps = $snap; Overrides = @{ snapshot = $snapshot.Replace('eoi=yes', 'eoi=no') } }
    @{ Name = 'stale_snapshot'; End = 'snapshot_unconfirmed'; Verdict = 'fail'; Steps = $snap; Stale = 'snapshot' }
    @{ Name = 'duplicate_snapshot'; End = 'snapshot_unconfirmed'; Verdict = 'fail'; Steps = $snap; Overrides = @{ snapshot = @($snapshot, $snapshot) } }
    @{ Name = 'snapshot_failure'; End = 'snapshot_failed'; Verdict = 'fail'; Steps = $snap; Overrides = @{ snapshot = @('BKVISION SNAPSHOT FAIL ret=0 rpc=0 operation=-110', $snapshot) } }
    @{ Name = 'failed_record'; End = 'record_failed'; Verdict = 'fail'; Steps = $rec; Overrides = @{ record = 'BKVISION RECORD FAIL ret=0 rpc=0 operation=-16' } }
    @{ Name = 'ap_timing_without_record'; End = 'record_unconfirmed'; Verdict = 'fail'; Steps = $rec; Overrides = @{ record = $timing } }
    @{ Name = 'late_record'; End = 'command_timeout'; Verdict = 'fail'; Steps = $rec; Delay = @{ record = 36000 } }
    @{ Name = 'missing_record_echo'; End = 'command_timeout'; Verdict = 'fail'; Steps = $rec; MissingEcho = 'record' }
    @{ Name = 'mismatched_path'; End = 'check_record_mismatch'; Verdict = 'fail'; Steps = $checked; Check = $true; Overrides = @{ check_record = $check.Replace('00000001.avi', '00000002.avi') } }
    @{ Name = 'mismatched_size'; End = 'check_record_mismatch'; Verdict = 'fail'; Steps = $checked; Check = $true; Overrides = @{ check_record = $check.Replace('2029588', '2029589') } }
    @{ Name = 'console_restart'; End = 'console_epoch_changed'; Verdict = 'fail'; Steps = $rec; Overrides = @{ record = 'NuttShell (NSH) NuttX-12.10.0' } }
)
if ($MediaFixtureMetadata) {
    $media = Get-Content -Raw -LiteralPath $MediaFixtureMetadata | ConvertFrom-Json
    $name = [regex]::Match([string]$media.path, '^/recordings/video-(?<session>[0-9a-f]{8})-(?<sequence>[0-9a-f]{8})\.avi$')
    if (-not $name.Success -or $media.fnv1a32 -cnotmatch '^[0-9a-f]{8}$' -or [string]$media.frames -cnotmatch '^[1-9][0-9]{0,9}$' -or
        [string]$media.bytes -cnotmatch '^[1-9][0-9]{0,9}$' -or $media.bytes -gt [uint32]::MaxValue -or
        $media.bytes -lt (224 + 12 * [long]$media.frames)) {
        throw 'Media fixture metadata needs a board-format path, frames, bytes, and lowercase full-file fnv1a32.'
    }
    $elapsed = if ($null -eq $media.elapsed_ms) { 3000 } else { $media.elapsed_ms }
    if ([string]$elapsed -cnotmatch '^[0-9]{4,5}$' -or $elapsed -lt 1000 -or $elapsed -ge 61000) {
        throw 'Optional fixture elapsed_ms needs to be a board recording duration of 1000 to 60999 ms.'
    }
    $mediaRecord = "BKVISION RECORD frames=$($media.frames) elapsed_ms=$elapsed bytes=$($media.bytes) width=640 height=480 file=$($media.path) audio=none"
    $mediaCheck = "BKVISION CHECK bytes=$($media.bytes) header_frames=$($media.frames) fnv1a=$($media.fnv1a32) width=640 height=480 file=$($media.path) mount=read-only"
    $cases += @{
        Name = 'shared_media_fixture'; End = 'commands_complete'; Verdict = 'pass'; Steps = $checked; Check = $true
        Overrides = @{ record = $mediaRecord; check_record = $mediaCheck }
        CheckCommand = "bkvision check-record $($name.Groups['session'].Value) $($name.Groups['sequence'].Value)"
        Export = $true; Frames = $media.frames; Fnv1a32 = $media.fnv1a32; Seconds = [int][Math]::Floor($elapsed / 1000)
    }
}
foreach ($case in $cases) { Invoke-DemoFixture $case }
Write-Host "$($cases.Count) BKVision fixture scenarios passed. No serial port was accessed."
