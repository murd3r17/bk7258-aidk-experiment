#!/usr/bin/env python3
"""Decode AP MJPEG save-time frame markers and optionally bound sound/light offset."""
import argparse
import json
from pathlib import Path
import struct


HEADER = struct.Struct("<4sHH6I")
MARK = struct.Struct("<QII")
DEPTH = 512


def decode(blob):
    if len(blob) < HEADER.size:
        raise ValueError("truncated BKVF header")
    magic, version, width, session, request, frames, elapsed, count, omitted = (
        HEADER.unpack_from(blob))
    if (magic != b"BKVF" or version != 1 or width != MARK.size or
            not 0 < frames or not 0 < elapsed or count > DEPTH or
            frames != count + omitted or len(blob) != HEADER.size + count * width):
        raise ValueError("invalid BKVF header or snapshot length")
    records = []
    for index, (stamp, sequence, valid) in enumerate(
            MARK.iter_unpack(blob[HEADER.size:])):
        if valid not in (0, 1) or (not valid and stamp != 0):
            raise ValueError(f"invalid BKVF mark at index {index}")
        records.append(dict(frame=index, sequence=sequence,
                            ap_worker_us=stamp if valid else None))
    return dict(session=session, request=request, frames=frames,
                elapsed_ms=elapsed, omitted=omitted, records=records)


def interval_bounds(trace, calibration):
    """Bound the offset to the AP worker clock without using AVI PTS."""
    if (trace["session"], trace["request"]) != (
            calibration["session"], calibration["request"]):
        raise ValueError("calibration refers to another recording")
    rate = calibration["sample_rate"]
    if not isinstance(rate, int) or rate <= 0:
        raise ValueError("sample_rate must be a positive integer")
    events = []
    for edge in calibration["edges"]:
        audio = edge["audio_sample"]
        before = edge["before_frame"]
        after = edge["after_frame"]
        records = trace["records"]
        if (not all(isinstance(x, int) for x in (audio, before, after)) or
                audio < 0 or not 0 <= before < after < len(records) or
                after != before + 1):
            raise ValueError("edge must use adjacent saved frames and a PCM sample")
        dark = records[before]
        light = records[after]
        lo, hi = dark["ap_worker_us"], light["ap_worker_us"]
        if lo is None or hi is None or lo > hi:
            raise ValueError("annotation lacks valid ordered AP timestamps")
        audio_floor, remainder = divmod(audio * 1000000, rate)
        audio_ceil = audio_floor + bool(remainder)
        events.append(dict(audio_sample=audio, before_frame=before,
                           after_frame=after,
                           sequence_gap=(light["sequence"] - dark["sequence"]) % 2**32,
                           ap_offset_min_us=lo - audio_ceil,
                           ap_offset_max_us=hi - audio_floor))
    if not events:
        raise ValueError("at least one observed edge is required")
    lower = max(row["ap_offset_min_us"] for row in events)
    upper = min(row["ap_offset_max_us"] for row in events)
    return dict(audio_to_ap_worker_us=[lower, upper] if lower <= upper else None,
                events=events)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("snapshot", type=Path)
    parser.add_argument("--calibration", type=Path,
                        help="JSON with session/request, PCM sample rate and annotated edges")
    args = parser.parse_args()
    try:
        with args.snapshot.open("rb") as src:
            report = decode(src.read(HEADER.size + DEPTH * MARK.size + 1))
        if args.calibration is not None:
            calibration = json.loads(args.calibration.read_text(encoding="utf-8"))
            report["calibration"] = interval_bounds(report, calibration)
    except (OSError, KeyError, TypeError, ValueError) as err:
        parser.exit(1, f"{err}\n")
    print(json.dumps(report, indent=2))


if __name__ == "__main__":
    main()
