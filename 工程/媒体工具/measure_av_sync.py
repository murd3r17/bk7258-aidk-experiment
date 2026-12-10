#!/usr/bin/env python3
"""Measure A/V offset and drift from manually paired event timestamps."""

import argparse
import csv
from decimal import Decimal
import hashlib
import io
import json
from pathlib import Path
import re
import sys


MAX_TIMESTAMP_MS = 1_800_000
MAX_CSV_BYTES = 256 * 1024
MAX_EVENTS = 10_000
COLUMNS = ["video_ms", "audio_ms"]


def milliseconds(value):
    if not re.fullmatch(r"[0-9]{1,7}(?:\.[0-9]{1,3})?", value):
        raise ValueError("expected nonnegative milliseconds with up to 3 decimal places")
    result = Decimal(value)
    if result > MAX_TIMESTAMP_MS:
        raise ValueError(f"milliseconds must be at most {MAX_TIMESTAMP_MS}")
    return result


def duration_ms(value):
    result = milliseconds(value)
    if result == 0:
        raise ValueError("duration must be positive")
    return result


def read_events(path, video_duration, audio_duration):
    if path.suffix.lower() != ".csv" or not path.is_file():
        raise ValueError("expected a local .csv file")
    with path.open("rb") as source:
        data = source.read(MAX_CSV_BYTES + 1)
    if not 0 < len(data) <= MAX_CSV_BYTES:
        raise ValueError(f"CSV must be nonempty and at most {MAX_CSV_BYTES} bytes")

    reader = csv.reader(io.StringIO(data.decode("utf-8-sig"), newline=""), strict=True)
    if next(reader, None) != COLUMNS:
        raise ValueError("expected the header video_ms,audio_ms")

    pairs = []
    for row in reader:
        line = reader.line_num
        if len(pairs) >= MAX_EVENTS:
            raise ValueError(f"expected at most {MAX_EVENTS} event pairs")
        if len(row) != 2:
            raise ValueError(f"line {line}: expected two timestamps")
        timestamps = []
        for column, (name, value, duration) in enumerate(zip(COLUMNS, row, (video_duration, audio_duration))):
            try:
                timestamp = milliseconds(value)
            except ValueError as error:
                raise ValueError(f"line {line}, {name}: {error}") from error
            if duration is not None and timestamp >= duration:
                raise ValueError(f"line {line}, {name}: timestamp must be before stream duration {duration} ms")
            if pairs and timestamp <= pairs[-1][column]:
                raise ValueError(f"line {line}, {name}: timestamps must be strictly increasing")
            timestamps.append(timestamp)
        pairs.append(tuple(timestamps))
    if len(pairs) < 2:
        raise ValueError("expected at least two event pairs")
    return pairs, hashlib.sha256(data).hexdigest()


def measure(args):
    pairs, checksum = read_events(args.csv, args.video_duration_ms, args.audio_duration_ms)
    offsets = [video_ms - audio_ms for video_ms, audio_ms in pairs]
    initial_offset = offsets[0]
    residuals = [offset - initial_offset for offset in offsets]
    video_span = pairs[-1][0] - pairs[0][0]
    audio_span = pairs[-1][1] - pairs[0][1]
    drift = residuals[-1]
    max_offset = max(map(abs, offsets))
    max_residual = max(map(abs, residuals))

    checks = {}
    for name, actual, limit in (
        ("max_abs_offset_ms", max_offset, args.max_offset_ms),
        ("max_abs_residual_ms", max_residual, args.max_residual_ms),
        ("abs_drift_ms", abs(drift), args.max_drift_ms),
    ):
        if limit is not None:
            checks[name] = {"actual_ms": float(actual), "limit_ms": float(limit), "passed": actual <= limit}

    return {
        "source": args.source,
        "events_file": str(args.csv),
        "events_sha256": checksum,
        "event_count": len(pairs),
        "video_duration_ms": float(args.video_duration_ms) if args.video_duration_ms is not None else None,
        "audio_duration_ms": float(args.audio_duration_ms) if args.audio_duration_ms is not None else None,
        "initial_audio_offset_ms": float(initial_offset),
        "video_event_span_ms": float(video_span),
        "audio_event_span_ms": float(audio_span),
        "drift_ms": float(drift),
        "drift_ms_per_video_second": float(drift * 1000 / video_span),
        "max_abs_offset_ms": float(max_offset),
        "max_abs_residual_ms": float(max_residual),
        "events": [
            {"event": number, "video_ms": float(video), "audio_ms": float(audio),
             "offset_ms": float(offset), "residual_ms": float(residual)}
            for number, ((video, audio), offset, residual) in enumerate(zip(pairs, offsets, residuals), 1)
        ],
        "checks": checks,
        "thresholds_passed": all(check["passed"] for check in checks.values()) if checks else None,
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("csv", type=Path, help="UTF-8 CSV with the header video_ms,audio_ms")
    parser.add_argument("--source", required=True, choices=("recording", "host-fixture"),
                        help="origin of the manually supplied event times")
    parser.add_argument("--video-duration-ms", type=duration_ms, help="exclusive upper bound for video times")
    parser.add_argument("--audio-duration-ms", type=duration_ms, help="exclusive upper bound for audio times")
    parser.add_argument("--max-offset-ms", type=milliseconds, help="limit on the largest absolute raw offset")
    parser.add_argument("--max-residual-ms", type=milliseconds, help="limit on the largest absolute residual")
    parser.add_argument("--max-drift-ms", type=milliseconds, help="limit on the absolute first-to-last drift")
    args = parser.parse_args()
    try:
        report = measure(args)
    except (OSError, ValueError, csv.Error) as error:
        print(f"measure_av_sync: {error}", file=sys.stderr)
        return 1
    print(json.dumps(report, ensure_ascii=True, indent=2))
    return 3 if report["thresholds_passed"] is False else 0


if __name__ == "__main__":
    sys.exit(main())
