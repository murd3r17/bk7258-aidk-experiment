#!/usr/bin/env python3
"""Validate the two local AP PCM capture sessions in one serial log."""

import argparse
import io
import json
import re
import sys
from dataclasses import dataclass
from pathlib import Path


TARGET_SAMPLES = 3200
PCM_RATE = 16000
READ_BYTES_MAX = 640
ANSI_CSI = re.compile(r"\x1b\[[0-?]*[ -/]*[@-~]")
MARKER = re.compile(r"\bBKCAPTURE\b")
BOOT_MARKER = re.compile(r"\bu_bootloader enter\b|\bbk_genie_core_init success\b")
NSH_BANNER = re.compile(r"\bNuttShell \(NSH\)(?:[ \t]|$)")
UINT = r"[0-9]{1,12}"
INT = rf"-?{UINT}"
SESSION = r"session=(?P<session>[01])"

RECORDS = {
    "source": r"source=development-startup no-cloud",
    "open": rf"{SESSION} phase=open-enter",
    "frame": (
        rf"{SESSION} frame=(?P<frame>{UINT}) sample=(?P<sample>{UINT}) "
        rf"bytes=(?P<bytes>{UINT}) peak=(?P<peak>{UINT}) dc=(?P<dc>{INT}) "
        rf"clipped_permyriad=(?P<clipped>{UINT}) result=(?P<result>{INT})"
    ),
    "summary": (
        rf"{SESSION} summary rate=(?P<rate>{UINT}) channels=(?P<channels>{UINT}) "
        rf"bits=(?P<bits>{UINT}) reads=(?P<reads>{UINT}) samples=(?P<samples>{UINT}) "
        rf"elapsed_ms=(?P<elapsed_ms>{UINT}) peak=(?P<peak>{UINT}) "
        rf"dc=(?P<dc>{INT}) clipped_samples=(?P<clipped_samples>{UINT})"
    ),
    "abort-enter": rf"{SESSION} phase=abort-enter bytes=(?P<bytes>{UINT}) result=(?P<result>{INT})",
    "abort-return": rf"{SESSION} phase=abort-return result=(?P<result>{INT})",
    "close-return": rf"{SESSION} phase=close-return result=(?P<result>{INT})",
    "session-end": (
        rf"{SESSION} bytes=(?P<bytes>{UINT}) result=(?P<result>{INT}) "
        rf"abort=(?P<abort>{INT}) close=(?P<close>{INT}) cleanup=(?P<cleanup>{INT}) no-cloud"
    ),
    "validation": rf"validation result=(?P<result>{INT})",
}
RECORDS = {name: re.compile(pattern) for name, pattern in RECORDS.items()}


class EvidenceError(ValueError):
    """An incomplete or inconsistent PCM transcript."""


@dataclass
class Record:
    kind: str
    line: int
    fields: dict

    def require(self, condition, description):
        if not condition:
            raise EvidenceError(f"line {self.line}: {description}")


def capture_records(lines):
    seen_capture = False
    seen_loader = False
    seen_nsh = False
    for number, raw in enumerate(lines, start=1):
        line = ANSI_CSI.sub("", raw).rstrip(" \t\r\n")
        if BOOT_MARKER.search(line):
            if seen_capture:
                raise EvidenceError(f"line {number}: boot boundary after PCM capture started")
            seen_loader = "u_bootloader enter" in line
            seen_nsh = False
        if NSH_BANNER.search(line):
            # AP startup can capture on the same boot before the CP starts NSH.
            if seen_capture and (not seen_loader or seen_nsh):
                raise EvidenceError(f"line {number}: boot boundary after PCM capture started")
            seen_nsh = True
        marker = MARKER.search(line)
        if marker is None:
            continue
        if not raw.endswith(("\r", "\n")):
            raise EvidenceError(f"line {number}: incomplete PCM line at end of log")
        payload = line[marker.end():].lstrip(" \t")
        for kind, pattern in RECORDS.items():
            match = pattern.fullmatch(payload)
            if match is not None:
                seen_capture = True
                yield Record(kind, number, {key: int(value) for key, value in match.groupdict().items()})
                break
        else:
            raise EvidenceError(f"line {number}: malformed BKCAPTURE record")


def require_record(record, kind, session=None):
    expected = kind if session is None else f"session {session} {kind}"
    if record is None:
        raise EvidenceError(f"log ended while expecting {expected}")
    record.require(record.kind == kind, f"expected {expected}, found {record.kind}")
    if session is not None:
        record.require(record.fields["session"] == session, f"expected {expected}")
    return record.fields


def read_session(records, record, session):
    require_record(record, "open", session)
    start_line = record.line
    reads = 0
    samples = 0
    peak = 0
    record = next(records, None)
    while record is not None and record.kind == "frame":
        frame = require_record(record, "frame", session)
        record.require(frame["result"] == 0, "PCM read reported a failure")
        record.require(frame["frame"] == reads, f"expected frame {reads}")
        record.require(frame["sample"] == samples, f"expected sample index {samples}")
        size = frame["bytes"]
        record.require(0 < size <= READ_BYTES_MAX and size % 2 == 0, "invalid S16 PCM read length")
        record.require(abs(frame["dc"]) <= frame["peak"] <= 32768, "invalid frame amplitude")
        record.require(-32768 <= frame["dc"] <= 32767, "frame DC outside S16 range")
        record.require(frame["clipped"] <= 10000, "invalid clipping permyriad")
        reads += 1
        samples += size // 2
        peak = max(peak, frame["peak"])
        record = next(records, None)

    summary = None
    if record is not None and record.kind == "summary":
        summary = require_record(record, "summary", session).copy()
        record.require((summary["rate"], summary["channels"], summary["bits"]) == (PCM_RATE, 1, 16),
                       "expected 16000 Hz mono S16 summary")
        record.require(reads > 0 and summary["reads"] == reads and summary["samples"] == samples,
                       "summary read and sample counts disagree with frame lines")
        record.require(summary["peak"] == peak and abs(summary["dc"]) <= peak,
                       "summary amplitude disagrees with frame lines")
        record.require(-32768 <= summary["dc"] <= 32767, "summary DC outside S16 range")
        record.require(summary["clipped_samples"] <= samples, "invalid summary clipping sample count")
        del summary["session"]
        record = next(records, None)

    fields = require_record(record, "abort-enter", session)
    record.require(summary is not None or reads == 10, "legacy session requires ten PCM reads")
    record.require(fields["result"] == 0 and fields["bytes"] == samples * 2,
                   "abort-entry status or byte count disagrees with capture")

    for phase in ("abort-return", "close-return"):
        record = next(records, None)
        fields = require_record(record, phase, session)
        record.require(fields["result"] == 0, f"{phase} reported a failure")

    record = next(records, None)
    fields = require_record(record, "session-end", session)
    record.require(fields["bytes"] == samples * 2, "final byte count disagrees with capture")
    record.require(all(fields[key] == 0 for key in ("result", "abort", "close", "cleanup")),
                   "session result, abort, close or cleanup reported a failure")
    return {
        "session": session,
        "lines": [start_line, record.line],
        "reads": reads,
        "samples": samples,
        "bytes": samples * 2,
        "peak": peak,
        "summary": summary,
        "target_3200_samples_met": samples == TARGET_SAMPLES if summary is not None else None,
    }


def validate_log(lines):
    records = iter(capture_records(lines))
    source = next(records, None)
    require_record(source, "source")
    sessions = [read_session(records, next(records, None), session) for session in (0, 1)]
    validation = next(records, None)
    fields = require_record(validation, "validation")
    validation.require(fields["result"] == 0, "PCM validation reported a failure")
    validation.require((sessions[0]["summary"] is None) == (sessions[1]["summary"] is None),
                       "only one session has the firmware summary")
    extra = next(records, None)
    if extra is not None:
        raise EvidenceError(f"line {extra.line}: extra BKCAPTURE record after completed validation")

    has_summaries = sessions[0]["summary"] is not None
    return {
        "valid": True,
        "format": "summary" if has_summaries else "legacy",
        "pcm": {"rate": PCM_RATE, "channels": 1, "bits": 16},
        "source_line": source.line,
        "validation_line": validation.line,
        "target_3200_samples_met": (all(session["target_3200_samples_met"] for session in sessions)
                                    if has_summaries else None),
        "sessions": sessions,
    }


def read_log(path):
    with path.open("rb") as raw:
        prefix = raw.peek(2)
        encoding = "utf-16" if prefix.startswith((b"\xff\xfe", b"\xfe\xff")) else "utf-8-sig"
        with io.TextIOWrapper(raw, encoding=encoding, errors="replace", newline="") as lines:
            return validate_log(lines)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("log", type=Path, help="one serial log file from the audio-validation build")
    parser.add_argument("--require-target", action="store_true",
                        help="require both firmware summaries and exactly 3200 samples per session")
    args = parser.parse_args(argv)
    try:
        report = read_log(args.log)
    except EvidenceError as error:
        print(json.dumps({"valid": False, "error": str(error)}))
        return 1
    except OSError as error:
        print(f"check_pcm_log: {error}", file=sys.stderr)
        return 2

    report["accepted"] = not args.require_target or report["target_3200_samples_met"] is True
    print(json.dumps(report, indent=2))
    return 0 if report["accepted"] else 1


if __name__ == "__main__":
    sys.exit(main())
