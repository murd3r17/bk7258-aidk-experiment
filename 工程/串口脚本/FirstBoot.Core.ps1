# SPDX-License-Identifier: Apache-2.0

function New-FirstBootSession([string]$Origin, [DateTime]$StartedUtc, [long]$BootWaitMs,
                              [string]$RequestId, [IO.Stream]$Raw, [IO.TextWriter]$EventWriter) {
    @{
        Origin = $Origin
        StartedUtc = $StartedUtc
        BootWaitMs = $BootWaitMs
        RequestId = $RequestId
        Raw = $Raw
        EventWriter = $EventWriter
        Bytes = [long]0
        LastRxMs = [long]0
        Tail = ''
        TailOffset = [long]0
        Prompt = $null
        FirstPrompt = $null
        Board = 'unidentified'
        Terminal = $null
        Cause = $null
        Frames = [Collections.Generic.List[object]]::new()
        Active = $null
        FinishAtMs = $null
        Steps = @(
            @{ Name = 'identity'; Command = 'uname -a'; TimeoutMs = 5000 }
            @{ Name = 'ap_status'; Command = 'apctl status'; TimeoutMs = 8000 }
            @{ Name = 'health_1'; Command = 'apctl health'; TimeoutMs = 5000 }
            @{ Name = 'health_2'; Command = 'apctl health'; TimeoutMs = 5000 }
            @{ Name = 'usbmode'; Command = 'usbmode status'; TimeoutMs = 14000 }
            @{ Name = 'ota'; Command = "bkota status $RequestId"; TimeoutMs = 9000 }
            @{ Name = 'data'; Command = 'bkdata status'; TimeoutMs = 5000 }
        )
    }
}

function Add-BootEvent($Session, [long]$AtMs, [string]$Name, $Details) {
    $event = [ordered]@{
        event = $Name
        elapsed_ms = $AtMs
        utc = $Session.StartedUtc.AddMilliseconds($AtMs).ToString('o')
        details = $Details
    }
    if ($null -ne $Session.EventWriter) {
        $Session.EventWriter.WriteLine(($event | ConvertTo-Json -Depth 8 -Compress))
        $Session.EventWriter.Flush()
    }
}

function Stop-BootSession($Session, [long]$AtMs, [string]$Reason, $Details) {
    if ($null -ne $Session.Terminal) { return }
    $Session.Terminal = $Reason
    $Session.Cause = $Details
    Add-BootEvent $Session $AtMs 'session_end' @{ reason = $Reason; details = $Details }
}

function Set-BootPrompt($Session, [long]$AtMs, [long]$Start, [long]$End) {
    if ($null -ne $Session.Prompt -and $Session.Prompt.offset -eq $Start) { return }
    $prompt = @{ offset = $Start; end_offset = $End; elapsed_ms = $AtMs }
    $Session.Prompt = $prompt
    if ($null -eq $Session.FirstPrompt) {
        $Session.FirstPrompt = $prompt
        Add-BootEvent $Session $AtMs 'nsh_prompt' $prompt
    }

    $frame = $Session.Active
    if ($null -eq $frame -or $null -eq $frame.echo_offset -or $Start -le $frame.echo_offset) {
        return
    }
    $frame.end_offset = $End
    $frame.response_end_offset = $Start
    $frame.end_ms = $AtMs
    $frame.complete = $true
    $Session.Active = $null
    Add-BootEvent $Session $AtMs 'command_complete' @{
        name = $frame.name
        echo_offset = $frame.echo_offset
        response_end_offset = $Start
        end_offset = $End
        response_lines = $frame.lines.Count
    }

    if ($frame.name -eq 'identity') {
        $uname = @($frame.lines | Where-Object { $_ -cmatch '^NuttX[ \t]' })
        if ($uname.Count -ne 1 -or $uname[0] -cnotmatch '\s+arm\s+aidk_ai_toy[ \t]*$') {
            Stop-BootSession $Session $AtMs 'identity_unconfirmed' @{ uname = $uname }
            return
        }
        $Session.Board = 'aidk_ai_toy_nuttx'
        Add-BootEvent $Session $AtMs 'target_identified' @{ uname = $uname[0] }
    }
    if ($frame.name -eq 'data') { $Session.FinishAtMs = $AtMs + 1000 }
}

function Get-BootDisplayText([string]$Line) {
    # Offsets still refer to the original bytes.
    ($Line -replace '\x1b\[[0-?]*[ -/]*[@-~]', '').TrimEnd([char]13, [char]10)
}

function Read-BootLine($Session, [long]$AtMs, [string]$Line, [long]$Start, [long]$End) {
    $lineText = Get-BootDisplayText $Line
    if ($lineText -cmatch '\bbk_genie_core_init success\b') {
        if ($null -eq $Session.FirstPrompt) {
            $Session.Board = 'beken_genie'
            Stop-BootSession $Session $AtMs 'genie_detected' @{ offset = $Start; line = $lineText }
        } else {
            Stop-BootSession $Session $AtMs 'console_epoch_changed' @{ offset = $Start; line = $lineText }
        }
        return
    }
    if ($null -ne $Session.FirstPrompt -and $lineText -cmatch '^\s*NuttShell \(NSH\)(?:[ \t]|$)') {
        Stop-BootSession $Session $AtMs 'console_epoch_changed' @{ offset = $Start; line = $lineText }
        return
    }
    # CP syslog can start after the prompt on the same serial line.
    if ($lineText -cmatch '^nsh>(?:[ \t]*$|[ \t]+\[(?:\d{2}/\d{2}/\d{2} \d{2}:\d{2}:\d{2}|[ \t]*\d+\.\d{6}\][ \t]+\[[ \t]*\d+\][ \t]+\[[ \t]*[A-Z]+\][ \t]+\[cp\]))') {
        Set-BootPrompt $Session $AtMs $Start $End
        return
    }

    $frame = $Session.Active
    if ($null -eq $frame -or $Start -lt $frame.start_offset) { return }
    $echo = '^(?:nsh>[ \t]*)?' + [regex]::Escape($frame.command) + '[ \t]*$'
    if ($lineText -cmatch $echo) {
        if ($null -ne $frame.echo_offset) {
            Stop-BootSession $Session $AtMs 'ambiguous_echo' @{ offset = $Start; command = $frame.command }
            return
        }
        $frame.echo_offset = $Start
        Add-BootEvent $Session $AtMs 'command_echo' @{ name = $frame.name; offset = $Start }
        return
    }
    if ($null -ne $frame.echo_offset) { $frame.lines.Add($lineText) }
}

function Receive-BootBytes($Session, [long]$AtMs, [byte[]]$Bytes, [int]$Count) {
    if ($Count -eq 0) { return }
    $Session.Raw.Write($Bytes, 0, $Count)
    $Session.Bytes += $Count
    $Session.LastRxMs = $AtMs

    # Latin-1 maps one character to one byte, preserving offsets even on decode errors.
    $chunk = [Text.Encoding]::GetEncoding(28591).GetString($Bytes, 0, $Count)
    $remaining = $Session.Tail + $chunk
    $cursor = 0
    while ($null -eq $Session.Terminal) {
        $newline = $remaining.IndexOf([char]10, $cursor)
        if ($newline -lt 0) { break }
        $width = $newline - $cursor + 1
        $start = $Session.TailOffset + $cursor
        Read-BootLine $Session $AtMs $remaining.Substring($cursor, $width) $start ($start + $width)
        $cursor += $width
    }
    $Session.Tail = $remaining.Substring($cursor)
    $Session.TailOffset += $cursor
    if ($Session.Tail.Length -gt 65536) {
        Stop-BootSession $Session $AtMs 'unframed_serial_data' @{ offset = $Session.TailOffset }
    }
}

function Get-BootNextCommand($Session, [long]$AtMs) {
    if ($null -ne $Session.Terminal) { return }
    $quiet = ($AtMs - $Session.LastRxMs) -ge 120
    if ($quiet -and $Session.Tail -ne '') {
        $tailText = Get-BootDisplayText $Session.Tail
        if ($tailText -cmatch '^nsh>[ \t]*$') {
            Set-BootPrompt $Session $Session.LastRxMs $Session.TailOffset $Session.Bytes
        } elseif ($tailText -cmatch '\bbk_genie_core_init success\b|^\s*NuttShell \(NSH\)(?:[ \t]|$)') {
            Read-BootLine $Session $AtMs $Session.Tail $Session.TailOffset $Session.Bytes
        }
    }
    if ($null -ne $Session.Terminal) { return }

    if ($null -ne $Session.FinishAtMs) {
        if ($AtMs -ge $Session.FinishAtMs) { Stop-BootSession $Session $AtMs 'commands_complete' $null }
        return
    }
    if ($AtMs -ge ($Session.BootWaitMs + 60000)) {
        Stop-BootSession $Session $AtMs 'capture_deadline' $null
        return
    }
    if ($null -ne $Session.Active) {
        if ($AtMs -ge $Session.Active.deadline_ms) {
            $Session.Active.end_ms = $AtMs
            $Session.Active.end_offset = $Session.Bytes
            Stop-BootSession $Session $AtMs 'command_incomplete' @{
                name = $Session.Active.name
                echo_received = $null -ne $Session.Active.echo_offset
            }
        }
        return
    }
    if ($null -eq $Session.FirstPrompt -and $AtMs -ge $Session.BootWaitMs) {
        $reason = if ($Session.Bytes -eq 0) { 'silence' } else { 'nsh_prompt_missing' }
        Stop-BootSession $Session $AtMs $reason $null
        return
    }
    if ($null -eq $Session.Prompt -or -not $quiet) { return }

    $index = $Session.Frames.Count
    if ($index -gt 0 -and $Session.Board -ne 'aidk_ai_toy_nuttx') { return }
    if ($index -eq 3) {
        $elapsed = $AtMs - $Session.Frames[2].end_ms
        if ($elapsed -lt 3500) { return }
        if ($elapsed -gt 5000) {
            Stop-BootSession $Session $AtMs 'health_interval_missed' @{ elapsed_ms = $elapsed }
            return
        }
    }
    $Session.Steps[$index]
}

function Get-BootCommandWireText($Step) {
    # The pinned NuttX system/readline/readline_common.c submits on LF.
    $Step.Command + [char]10
}

function Start-BootCommand($Session, [long]$AtMs, $Step) {
    $frame = [ordered]@{
        name = $Step.Name
        command = $Step.Command
        start_ms = $AtMs
        start_offset = $Session.Bytes
        prompt_offset = $Session.Prompt.offset
        deadline_ms = $AtMs + $Step.TimeoutMs
        echo_offset = $null
        end_ms = $null
        end_offset = $null
        response_end_offset = $null
        complete = $false
        lines = [Collections.Generic.List[string]]::new()
    }
    $Session.Tail = ''
    $Session.TailOffset = $Session.Bytes
    $Session.Prompt = $null
    $Session.Frames.Add($frame)
    $Session.Active = $frame
    Add-BootEvent $Session $AtMs 'command_write_attempt' @{
        name = $frame.name
        command = $frame.command
        line_end = 'LF'
        prompt_offset = $frame.prompt_offset
        raw_offset = $frame.start_offset
    }
}

function Get-Fields($Frame, [string]$Pattern) {
    # A duplicate line is ambiguous even when the two copies match.
    if ($null -eq $Frame -or -not $Frame.complete) { return }
    $hits = @($Frame.lines | ForEach-Object {
        $match = [regex]::Match($_, $Pattern)
        if ($match.Success) { $match }
    })
    if ($hits.Count -eq 1) { ,$hits[0].Groups }
}

function Add-BootCheck($Checks, [string]$Name, [bool]$Present, [bool]$Passed, $Details) {
    $status = if (-not $Present) { 'unverified' } elseif ($Passed) { 'pass' } else { 'fail' }
    $Checks[$Name] = [ordered]@{ status = $status; detail = $Details }
}

function Measure-BootAcceptance($Session) {
    $frames = @{}
    foreach ($frame in $Session.Frames) { $frames[$frame.name] = $frame }
    $checks = [ordered]@{}
    Add-BootCheck $checks 'identity' ($Session.Board -eq 'aidk_ai_toy_nuttx' -or $Session.Terminal -eq 'identity_unconfirmed') ($Session.Board -eq 'aidk_ai_toy_nuttx') $Session.Board

    $expectedStates = [ordered]@{ AP = 'READY'; RPTUN = 'CONNECTED'; CPU2 = 'SCHEDULER_ONLINE' }
    $generations = [ordered]@{}
    foreach ($component in $expectedStates.Keys) {
        $state = Get-Fields $frames.ap_status ('^' + $component + ' state=(?<name>[A-Z_]+)\(\d+\) error=(?<error>-?\d+) generation=(?<gen>\d+)\b')
        $missing = Get-Fields $frames.ap_status ('^' + $component + ' state unavailable\b')
        $detail = if ($missing) { @{ state = 'unavailable' } } else { $null }
        $passed = $false
        if ($state) {
            $generations[$component] = [long]$state['gen'].Value
            $detail = @{
                state = $state['name'].Value
                error = [long]$state['error'].Value
                generation = $generations[$component]
            }
            $passed = $detail.state -eq $expectedStates[$component] -and $detail.error -eq 0
            if ($component -eq 'CPU2') {
                $core = Get-Fields $frames.ap_status '^CPU2 core local=(?<local>\d+) physical=(?<physical>\d+)\b'
                $ready = Get-Fields $frames.ap_status '^CPU2 bootstrap entry=[0-9a-f]{8} idle=[0-9a-f]{8}\.\.[0-9a-f]{8} ready=(?<ready>\d+) online=(?<mask>[0-9a-f]{8})\b'
                if ($core) {
                    $detail.local = [int]$core['local'].Value
                    $detail.physical = [int]$core['physical'].Value
                }
                if ($ready) {
                    $detail.ready = [int]$ready['ready'].Value
                    $detail.online = $ready['mask'].Value
                }
                $passed = $passed -and $core -and $ready -and $detail.local -eq 1 -and
                    $detail.physical -eq 2 -and $detail.ready -eq 1 -and $detail.online -eq '00000003'
            }
        }
        Add-BootCheck $checks $component ($state -or $missing) ($passed -and -not $missing) $detail
    }

    $samples = [Collections.Generic.List[object]]::new()
    foreach ($name in @('health_1', 'health_2')) {
        $state = Get-Fields $frames[$name] '^AP supervisor state=(?<name>[A-Z_]+)\(\d+\) reason=(?<reason>[A-Z_]+)\(\d+\) generation=(?<gen>\d+)\b'
        $heartbeat = Get-Fields $frames[$name] '^Supervisor heartbeat primary/secondary=(?<primary>\d+)/(?<secondary>\d+)\b'
        $fault = Get-Fields $frames[$name] '^Supervisor faults/recoveries/consecutive=(?<faults>\d+)/(?<recoveries>\d+)/(?<consecutive>\d+) injection=(?<injection>[A-Z_]+)\(\d+\) last_error=(?<error>-?\d+)\b'
        $unavailable = Get-Fields $frames[$name] '^AP supervisor unavailable: (?<error>-?\d+)$'
        $sample = $null
        if ($state -and $heartbeat -and $fault) {
            $sample = [ordered]@{
                state = $state['name'].Value
                reason = $state['reason'].Value
                generation = [long]$state['gen'].Value
                primary = [long]$heartbeat['primary'].Value
                secondary = [long]$heartbeat['secondary'].Value
                faults = [long]$fault['faults'].Value
                recoveries = [long]$fault['recoveries'].Value
                consecutive = [long]$fault['consecutive'].Value
                injection = $fault['injection'].Value
                error = [long]$fault['error'].Value
            }
            $generations[$name] = $sample.generation
        } elseif ($unavailable) {
            $sample = @{ state = 'unavailable'; error = [long]$unavailable['error'].Value }
        }
        $samples.Add($sample)
    }
    $healthInterval = if ($frames.health_1 -and $frames.health_2) { $frames.health_2.start_ms - $frames.health_1.end_ms }
    $healthPresent = $null -ne $samples[0] -and $null -ne $samples[1]
    $healthy = $healthPresent -and ($healthInterval -ge 3000 -and $healthInterval -le 5000) -and
        @($samples | Where-Object {
            $_.state -eq 'HEALTHY' -and $_.reason -eq 'NONE' -and $_.injection -eq 'NONE' -and
                $_.faults -eq 0 -and $_.recoveries -eq 0 -and $_.consecutive -eq 0 -and $_.error -eq 0
        }).Count -eq 2 -and $samples[0].generation -eq $samples[1].generation -and
        $samples[1].primary -gt $samples[0].primary -and $samples[1].secondary -gt $samples[0].secondary
    Add-BootCheck $checks 'health' $healthPresent $healthy @{ samples = $samples.ToArray(); interval_ms = $healthInterval }

    $mode = Get-Fields $frames.usbmode '^mode=(?<mode>cdc|none|msc) blockdev=(?<dev>\S+)$'
    $usbError = Get-Fields $frames.usbmode '^usbmode: status failed: (?<error>-?\d+)$'
    $usb = if ($mode) { @{ mode = $mode['mode'].Value; blockdev = $mode['dev'].Value } } else { @{} }
    if ($usbError) { $usb.error = [long]$usbError['error'].Value }
    Add-BootCheck $checks 'usb_rpmsg' ($mode -or $usbError) ($mode -and -not $usbError) $usb
    Add-BootCheck $checks 'usb_mode_cdc' ($mode -and -not $usbError) ($usb.mode -eq 'cdc' -and $usb.blockdev -eq '/dev/mmcsd0') $usb

    $begin = Get-Fields $frames.ota '^(?<line>bkota-status-begin request=(?<id>\S+) generation=(?<gen>\d+))$'
    $end = Get-Fields $frames.ota '^(?<line>bkota-status-end request=(?<id>\S+) generation=(?<gen>\d+))$'
    $otaBody = $null
    if ($begin -and $end) {
        $beginIndex = $frames.ota.lines.IndexOf($begin['line'].Value)
        $endIndex = $frames.ota.lines.IndexOf($end['line'].Value)
        if ($endIndex -gt $beginIndex) {
            $otaBody = @{
                complete = $true
                lines = $frames.ota.lines.GetRange($beginIndex + 1, $endIndex - $beginIndex - 1)
            }
        }
    }
    $slot = Get-Fields $otaBody '^active=(?<slot>[AB]) inactive=(?<inactive>[AB])\b'
    $pair = Get-Fields $otaBody '^pair=(?<pair>[a-z_-]+) version=(?<version>\d+\.\d+\.\d+\+\d+) counter=(?<counter>\d+)$'
    $pairError = Get-Fields $otaBody '^pair=invalid error=(?<error>-?\d+)$'
    $manager = Get-Fields $otaBody '^manager state=\d+ phase=\d+ image=\d+ operation=\d+ progress=\d+/\d+ error=(?<error>-?\d+)$'
    $managerError = Get-Fields $otaBody '^manager=unavailable error=(?<error>-?\d+)$'
    $activeError = Get-Fields $frames.ota '^bkota: active slot is invalid: (?<error>-?\d+)$'

    $ota = @{ expected_version = '0.7.0+1'; expected_counter = 1; expected_request = $Session.RequestId }
    if ($slot) { $ota.active = $slot['slot'].Value; $ota.inactive = $slot['inactive'].Value }
    if ($begin) {
        $ota.begin_request = $begin['id'].Value
        $ota.begin_generation = [long]$begin['gen'].Value
    }
    if ($end) {
        $ota.end_request = $end['id'].Value
        $ota.end_generation = [long]$end['gen'].Value
    }
    if ($activeError) { $ota.active_error = [long]$activeError['error'].Value }
    $matched = $null -ne $otaBody -and
        $ota.begin_request -ceq $Session.RequestId -and $ota.end_request -ceq $Session.RequestId
    $coherent = $matched -and $ota.begin_generation -eq $ota.end_generation
    if ($matched) {
        $generations['ota_begin'] = $ota.begin_generation
        $generations['ota_end'] = $ota.end_generation
    }
    if ($pair) {
        $ota.pair = $pair['pair'].Value
        $ota.version = $pair['version'].Value
        $ota.counter = [long]$pair['counter'].Value
    }
    if ($pairError) { $ota.pair_error = [long]$pairError['error'].Value }
    Add-BootCheck $checks 'ota_frame' ($begin -or $end -or $activeError) $coherent $ota
    Add-BootCheck $checks 'ota_pair' ($coherent -and ($pair -or $pairError)) ($pair -and -not $pairError -and $slot -and $ota.active -ne $ota.inactive -and $ota.pair -eq 'confirmed') $ota
    Add-BootCheck $checks 'ota_version' ($coherent -and $pair -and -not $pairError) ($ota.version -eq $ota.expected_version -and $ota.counter -eq $ota.expected_counter) $ota
    $managerDetails = @{}
    if ($manager) { $managerDetails.error = [long]$manager['error'].Value }
    if ($managerError) { $managerDetails.unavailable = [long]$managerError['error'].Value }
    Add-BootCheck $checks 'ota_manager_rpmsg' ($coherent -and ($manager -or $managerError)) ($manager -and -not $managerError) $managerDetails

    $data = Get-Fields $frames.data '^BKDATA STATUS data=mounted type=(?<type>[0-9a-f]{8}) littlefs=(?<littlefs>yes|no)$'
    $absent = Get-Fields $frames.data '^BKDATA STATUS data=absent ret=(?<error>-?\d+)$'
    $dataDetails = if ($data) { @{ littlefs = $data['littlefs'].Value; fs_type = $data['type'].Value } } else { @{} }
    if ($absent) { $dataDetails.error = [long]$absent['error'].Value }
    Add-BootCheck $checks 'data_littlefs' ($data -or $absent) ($data -and -not $absent -and $dataDetails.littlefs -eq 'yes') $dataDetails

    $uniqueGenerations = @($generations.Values | Sort-Object -Unique)
    $changed = $uniqueGenerations.Count -gt 1
    $reset = $Session.Terminal -eq 'console_epoch_changed'
    $generationPresent = $reset -or $changed -or $generations.Count -eq 7
    $sameGeneration = -not $reset -and -not $changed -and $uniqueGenerations.Count -eq 1 -and $uniqueGenerations[0] -gt 0
    Add-BootCheck $checks 'same_boot_generation' $generationPresent $sameGeneration @{
        generations = $generations
        console_restart_marker = $reset
    }

    $verdict = 'incomplete'
    if ($Session.Terminal -eq 'genie_detected') { $verdict = 'genie' }
    elseif ($Session.Terminal -eq 'serial_io_error' -or $Session.Terminal -eq 'port_selection_error') { $verdict = 'capture_error' }
    elseif ($reset -or $changed) { $verdict = 'boot_epoch_changed' }
    elseif ($Session.Terminal -eq 'identity_unconfirmed') { $verdict = 'wrong_or_unconfirmed_target' }
    elseif ($Session.Terminal -eq 'commands_complete') {
        if (@($checks.Values | Where-Object { $_.status -eq 'fail' }).Count -gt 0) { $verdict = 'fail' }
        elseif (@($checks.Values | Where-Object { $_.status -ne 'pass' }).Count -eq 0) { $verdict = 'pass' }
    }
    [ordered]@{
        target = $Session.Board
        verdict = $verdict
        session_end = $Session.Terminal
        end_detail = $Session.Cause
        checks = $checks
        frames = $Session.Frames.ToArray()
    }
}
