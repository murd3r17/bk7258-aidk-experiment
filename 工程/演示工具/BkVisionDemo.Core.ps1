# SPDX-License-Identifier: Apache-2.0

function Test-DemoFirstBoot($Boot, [string]$Port, [string]$Origin) {
    if ($Boot.schema -ne 1 -or $Boot.origin -cne $Origin -or
        $Boot.acceptance.verdict -cne 'pass' -or
        $Boot.acceptance.target -cne 'aidk_ai_toy_nuttx' -or
        $Boot.acceptance.session_end -cne 'commands_complete' -or
        $Boot.port.port -cnotmatch '^COM[1-9][0-9]*$' -or
        $Boot.port.hardware -cne 'USB VID_1A86 PID_7523' -or
        ($Port -and $Boot.port.port -ne $Port) -or
        $Boot.image_sha256_operator_supplied -cnotmatch '^[0-9a-f]{64}$' -or
        $Boot.raw.file -cne 'serial.raw' -or $Boot.raw.bytes -le 0 -or
        $Boot.raw.sha256 -cnotmatch '^[0-9a-f]{64}$') {
        return $false
    }
    $checks = $Boot.acceptance.checks
    foreach ($name in @('identity', 'AP', 'RPTUN', 'CPU2', 'health', 'usb_rpmsg',
                       'usb_mode_cdc', 'ota_frame', 'ota_pair', 'ota_version',
                       'ota_manager_rpmsg', 'data_littlefs', 'same_boot_generation')) {
        if ($checks.$name.status -cne 'pass') { return $false }
    }
    $generation = [string]$checks.same_boot_generation.detail.generations.AP
    return $generation -cmatch '^[1-9][0-9]{0,9}$' -and [long]$generation -le [uint32]::MaxValue
}

function New-BkVisionDemo($Session, [int]$Seconds, [bool]$CheckRecord, [long]$BootGeneration) {
    @{
        Session = $Session
        Seconds = $Seconds
        CheckRecord = $CheckRecord
        BootGeneration = $BootGeneration
        PromptProbeSent = $false
        ParsedFrames = 0
        ApStatus = $null
        Snapshot = $null
        Record = $null
        Timing = $null
        CheckedRecord = $null
    }
}

function Get-DemoVolumeFile($Fields) {
    $session = [Convert]::ToUInt32($Fields['session'].Value, 16)
    $sequence = [Convert]::ToUInt32($Fields['sequence'].Value, 16)
    if ($session -eq 0 -or $sequence -eq 0) { return }
    [ordered]@{
        path = $Fields['path'].Value
        session = $session
        sequence = $sequence
        bytes = [long]$Fields['bytes'].Value
        width = [long]$Fields['width'].Value
        height = [long]$Fields['height'].Value
    }
}

function Get-DemoRecordTiming($Frame, $Record) {
    $fields = Get-Fields $Frame ('(?:^|\s)BKVISION RECORD session=(?<session>[0-9a-f]{8}) sequence=(?<sequence>[0-9a-f]{8}) ' +
        'frames=(?<frames>[0-9]{1,10}) timed_frames=(?<timed_frames>[0-9]{1,10}) first_us=(?<first_us>[0-9]{1,20}) ' +
        'last_us=(?<last_us>[0-9]{1,20}) span_us=(?<span_us>[0-9]{1,20}) gap_count=(?<gap_count>[0-9]{1,10}) ' +
        'max_gap_us=(?<max_gap_us>[0-9]{1,20}) seq_missing=(?<seq_missing>[0-9]{1,20}) seq_repeats=(?<seq_repeats>[0-9]{1,10}) ' +
        'seq_backwards=(?<seq_backwards>[0-9]{1,10}) timestamp_errors=(?<timestamp_errors>[0-9]{1,10})$')
    if (-not $fields -or [Convert]::ToUInt32($fields['session'].Value, 16) -ne $Record.session -or
        [Convert]::ToUInt32($fields['sequence'].Value, 16) -ne $Record.sequence -or
        [long]$fields['frames'].Value -ne $Record.frames) { return }
    $timing = [ordered]@{ session = $Record.session; sequence = $Record.sequence; frames = $Record.frames }
    foreach ($key in @('timed_frames', 'first_us', 'last_us', 'span_us', 'gap_count', 'max_gap_us',
                       'seq_missing', 'seq_repeats', 'seq_backwards', 'timestamp_errors')) {
        [uint64]$value = 0
        if (-not [uint64]::TryParse($fields[$key].Value, [ref]$value)) { return }
        $timing[$key] = $value
    }
    $timing
}

function Read-DemoFrame($Demo, $Frame, [long]$AtMs) {
    $session = $Demo.Session
    if ($Frame.end_ms -ge $Frame.deadline_ms) {
        Stop-BootSession $session $AtMs 'command_timeout' @{ name = $Frame.name; echo_received = $true }
        return
    }
    if ($Frame.name -eq 'identity') { return }

    if ($Frame.name -eq 'ap_status') {
        $states = [ordered]@{ AP = 'READY'; RPTUN = 'CONNECTED'; CPU2 = 'SCHEDULER_ONLINE' }
        $status = [ordered]@{}
        foreach ($name in $states.Keys) {
            $fields = Get-Fields $Frame ('^' + $name + ' state=(?<state>[A-Z_]+)\([0-9]+\) error=(?<error>-?[0-9]+) generation=(?<gen>[0-9]{1,10})\b')
            if (-not $fields -or $fields['state'].Value -cne $states[$name] -or
                $fields['error'].Value -cne '0' -or [long]$fields['gen'].Value -ne $Demo.BootGeneration) {
                Stop-BootSession $session $AtMs 'ap_status_unconfirmed' @{ component = $name; expected_generation = $Demo.BootGeneration }
                return
            }
            $status[$name] = @{ state = $fields['state'].Value; generation = [long]$fields['gen'].Value }
        }
        $Demo.ApStatus = $status
        return
    }

    $tag = @{ snapshot = 'SNAPSHOT'; record = 'RECORD'; check_record = 'CHECK' }[$Frame.name]
    $failures = @($Frame.lines | Where-Object { $_ -cmatch "^BKVISION $tag FAIL(?: |$)" })
    if ($failures.Count -gt 0) {
        Stop-BootSession $session $AtMs "$($Frame.name)_failed" @{ lines = $failures }
        return
    }

    $path = 'file=(?<path>/recordings/video-(?<session>[0-9a-f]{8})-(?<sequence>[0-9a-f]{8})\.avi)'
    $dimensions = 'width=(?<width>[0-9]{1,10}) height=(?<height>[0-9]{1,10})'
    switch ($Frame.name) {
        'snapshot' {
            $fields = Get-Fields $Frame ('^BKVISION SNAPSHOT ' + $dimensions + ' fourcc=4745504a bytes_used=(?<bytes>[0-9]{1,10}) ' +
                'capture_sequence=(?<capture_sequence>[0-9]{1,10}) soi=yes eoi=yes v4l2_error=no privacy=metadata-only storage=disabled$')
            if ($fields -and $fields['width'].Value -ceq '640' -and $fields['height'].Value -ceq '480' -and
                [long]$fields['bytes'].Value -ge 4 -and [long]$fields['bytes'].Value -le 102400 -and
                [long]$fields['capture_sequence'].Value -le [uint32]::MaxValue) {
                $Demo.Snapshot = [ordered]@{
                    width = 640; height = 480; fourcc = '4745504a'; bytes_used = [long]$fields['bytes'].Value
                    capture_sequence = [long]$fields['capture_sequence'].Value
                    soi = 'yes'; eoi = 'yes'; v4l2_error = 'no'; privacy = 'metadata-only'; storage = 'disabled'
                }
                return
            }
        }
        'record' {
            $fields = Get-Fields $Frame ('^BKVISION RECORD frames=(?<frames>[0-9]{1,10}) elapsed_ms=(?<elapsed>[0-9]{1,10}) ' +
                'bytes=(?<bytes>[0-9]{1,10}) ' + $dimensions + ' ' + $path + ' audio=none$')
            if ($fields) {
                $record = Get-DemoVolumeFile $fields
                $frames = [long]$fields['frames'].Value
                $elapsed = [long]$fields['elapsed'].Value
                if ($record -and $record.width -eq $Demo.Snapshot.width -and $record.height -eq $Demo.Snapshot.height -and
                    $frames -gt 0 -and $record.bytes -ge (224 + 12 * $frames) -and $record.bytes -le [uint32]::MaxValue -and
                    $elapsed -ge ($Demo.Seconds * 1000) -and $elapsed -le $Frame.deadline_ms - $Frame.start_ms) {
                    $record.frames = $frames
                    $record.elapsed_ms = $elapsed
                    $record.audio = 'none'
                    $Demo.Record = $record
                    $Demo.Timing = Get-DemoRecordTiming $Frame $record
                    return
                }
            }
        }
        'check_record' {
            $fields = Get-Fields $Frame ('^BKVISION CHECK bytes=(?<bytes>[0-9]{1,10}) header_frames=(?<frames>[0-9]{1,10}) ' +
                'fnv1a=(?<hash>[0-9a-f]{8}) ' + $dimensions + ' ' + $path + ' mount=read-only$')
            if ($fields) {
                $check = Get-DemoVolumeFile $fields
                $record = $Demo.Record
                if ($check -and $check.path -ceq $record.path -and $check.bytes -eq $record.bytes -and
                    $check.width -eq $record.width -and $check.height -eq $record.height -and
                    [long]$fields['frames'].Value -eq $record.frames) {
                    $check.header_frames = [long]$fields['frames'].Value
                    $check.fnv1a32 = $fields['hash'].Value
                    $check.mount = 'read-only'
                    $Demo.CheckedRecord = $check
                    return
                }
                Stop-BootSession $session $AtMs 'check_record_mismatch' @{ expected = $record; actual = $check }
                return
            }
        }
    }
    Stop-BootSession $session $AtMs "$($Frame.name)_unconfirmed" @{ reply_tag = $tag }
}

function Get-BkVisionDemoStep($Demo, [long]$AtMs) {
    $session = $Demo.Session
    if ($null -ne $session.Terminal) { return }
    $quiet = ($AtMs - $session.LastRxMs) -ge 120
    $frame = $session.Active
    if ($frame -and $AtMs -ge $frame.deadline_ms) {
        Stop-BootSession $session $AtMs 'command_timeout' @{ name = $frame.name; echo_received = $null -ne $frame.echo_offset }
        return
    }
    if ($quiet -and $session.Tail -ne '') {
        $text = Get-BootDisplayText $session.Tail
        if ($text -cmatch '^nsh>[ \t]*$') {
            Set-BootPrompt $session $session.LastRxMs $session.TailOffset $session.Bytes
        } elseif ($text -cmatch '\bbk_genie_core_init success\b|^\s*NuttShell \(NSH\)(?:[ \t]|$)') {
            Read-BootLine $session $AtMs $session.Tail $session.TailOffset $session.Bytes
        }
    }
    if ($null -ne $session.Terminal -or $null -ne $session.Active) { return }
    if ($null -eq $session.Prompt) {
        if ($null -eq $session.FirstPrompt -and $AtMs -ge $session.BootWaitMs) {
            $reason = if ($session.Bytes -eq 0) { 'silence' } else { 'nsh_prompt_missing' }
            Stop-BootSession $session $AtMs $reason $null
        } elseif ($null -eq $session.FirstPrompt -and $AtMs -ge 1500 -and -not $Demo.PromptProbeSent -and
            $session.Tail -eq '' -and ($AtMs - $session.LastRxMs) -ge 500) {
            # Caller has verified a passing first boot on this exact CH340 COM.
            return @{ Name = 'prompt_probe'; Command = '' }
        }
        return
    }

    if ($Demo.ParsedFrames -lt $session.Frames.Count) {
        Read-DemoFrame $Demo $session.Frames[$Demo.ParsedFrames] $AtMs
        $Demo.ParsedFrames++
    }
    if ($null -ne $session.Terminal -or -not $quiet) { return }

    switch ($session.Frames.Count) {
        0 { return @{ Name = 'identity'; Command = 'uname -a'; TimeoutMs = 5000 } }
        1 { return @{ Name = 'ap_status'; Command = 'apctl status'; TimeoutMs = 8000 } }
        2 { return @{ Name = 'snapshot'; Command = 'bkvision snapshot'; TimeoutMs = 30000 } }
        3 { return @{ Name = 'record'; Command = "bkvision record $($Demo.Seconds)"; TimeoutMs = (30000 + 2000 * $Demo.Seconds) } }
        4 {
            if ($Demo.CheckRecord) {
                $command = 'bkvision check-record {0:x8} {1:x8}' -f $Demo.Record.session, $Demo.Record.sequence
                return @{ Name = 'check_record'; Command = $command; TimeoutMs = 370000 }
            }
        }
    }
    Stop-BootSession $session $AtMs 'commands_complete' $null
}

function Start-BkVisionDemoStep($Demo, $Step, [long]$AtMs) {
    if ($Step.Name -eq 'prompt_probe') {
        $Demo.PromptProbeSent = $true
        Add-BootEvent $Demo.Session $AtMs 'prompt_probe_attempt' @{ line_end = 'LF'; raw_offset = $Demo.Session.Bytes }
    } else {
        Start-BootCommand $Demo.Session $AtMs $Step
    }
}

function Get-BkVisionDemoVerdict($Session) {
    switch ($Session.Terminal) {
        'commands_complete' { 'pass' }
        'capture_error' { 'capture_error' }
        { $_ -in @('boot_evidence_unqualified', 'silence', 'nsh_prompt_missing', 'genie_detected', 'identity_unconfirmed', 'ap_status_unconfirmed') } { 'blocked' }
        default { 'fail' }
    }
}

function New-BkVisionDemoReport($Demo, $BootEvidence, $Device, [string]$RawPath) {
    $session = $Demo.Session
    [ordered]@{
        schema = 1
        origin = $session.Origin
        verdict = Get-BkVisionDemoVerdict $session
        session_end = $session.Terminal
        end_detail = $session.Cause
        started_utc = $session.StartedUtc.ToString('o')
        ended_utc = [DateTime]::UtcNow.ToString('o')
        port = $Device
        target = $session.Board
        settings = @{ baud = 115200; data_bits = 8; parity = 'none'; stop_bits = 1; flow_control = 'none'; dtr = $false; rts = $false }
        first_boot = $BootEvidence
        ap_status = $Demo.ApStatus
        record_seconds = $Demo.Seconds
        check_record_requested = $Demo.CheckRecord
        snapshot = $Demo.Snapshot
        record = $Demo.Record
        record_timing = $Demo.Timing
        check_record = $Demo.CheckedRecord
        raw = @{ file = 'serial.raw'; bytes = $session.Bytes; sha256 = (Get-FileHash -LiteralPath $RawPath -Algorithm SHA256).Hash.ToLowerInvariant() }
        events = 'events.jsonl'
        frames = $session.Frames.ToArray()
    }
}
