#!/usr/bin/env python3
"""Check one bounded, standalone Annex B H.264 capture before muxing."""

import argparse
from collections import Counter
import hashlib
from itertools import chain
import json
from pathlib import Path
import re
import subprocess
import sys


MAX_DUMP_BYTES = 32 * 1024**2
PROBE_TIMEOUT = 30
START_CODE = re.compile(rb"\x00\x00\x01")
REQUIRED_NAL_TYPES = {7: "SPS", 8: "PPS", 5: "IDR"}
VCL_TYPES = {1, 2, 3, 4, 5, 19, 20, 21}


class DumpError(ValueError):
    """The dump did not meet a standalone capture requirement."""


def read_dump(path):
    if not path.is_file():
        raise DumpError(f"expected a local regular file: {path}")
    with path.open("rb") as source:
        if not 0 < path.stat().st_size <= MAX_DUMP_BYTES:
            raise DumpError("dump must contain 1 byte to 32 MiB")
        data = source.read(MAX_DUMP_BYTES + 1)
    if not 0 < len(data) <= MAX_DUMP_BYTES:
        raise DumpError("dump must contain 1 byte to 32 MiB")
    return data


def check_annex_b(data):
    # Searching for the three-byte form also locates four-byte prefixes.
    # Any extra zero bytes before a prefix are Annex B padding.
    prefixes = START_CODE.finditer(data)
    first = next(prefixes, None)
    if first is None or data.count(0, 0, first.start()) != first.start():
        raise DumpError("expected an Annex B start code at the beginning")

    counts = Counter()
    first_vcl_seen = False
    start = first.end()
    for next_prefix in chain(prefixes, (None,)):
        end = len(data) if next_prefix is None else next_prefix.start()
        if start >= end:
            raise DumpError(f"empty NAL unit at offset {start}")
        header = data[start]
        kind = header & 0x1F
        if header & 0x80 or not 1 <= kind <= 23:
            raise DumpError(f"invalid H.264 NAL header 0x{header:02x} at offset {start}")
        if kind not in (10, 11) and data.count(0, start + 1, end) == end - start - 1:
            raise DumpError(f"NAL type {kind} has no payload at offset {start}")
        if kind in VCL_TYPES and not first_vcl_seen:
            if kind != 5 or not counts[7] or not counts[8]:
                raise DumpError("expected SPS and PPS followed by an IDR as the first picture")
            first_vcl_seen = True
        counts[kind] += 1
        if next_prefix is not None:
            start = next_prefix.end()

    missing = [name for kind, name in REQUIRED_NAL_TYPES.items() if not counts[kind]]
    if missing:
        raise DumpError(f"missing required NAL units: {', '.join(missing)}")
    return counts


def probe_frames(executable, data):
    command = [
        executable, "-v", "error", "-f", "h264", "-err_detect", "explode",
        "-threads", "1", "-show_streams", "-show_frames",
        "-show_entries", "stream=codec_type,codec_name,profile,width,height:"
        "frame=key_frame,width,height", "-of", "json", "-i", "pipe:0",
    ]
    try:
        result = subprocess.run(command, input=data, capture_output=True,
                                check=False, timeout=PROBE_TIMEOUT)
    except FileNotFoundError as error:
        raise DumpError(f"ffprobe executable not found: {executable}") from error
    except subprocess.TimeoutExpired as error:
        raise DumpError(f"ffprobe exceeded {PROBE_TIMEOUT} seconds") from error
    if result.returncode != 0 or result.stderr:
        detail = result.stderr.decode("utf-8", errors="replace").strip()
        raise DumpError(f"ffprobe reported a decoding error ({result.returncode}): {detail[-2000:]}")
    try:
        return json.loads(result.stdout)
    except ValueError as error:
        raise DumpError("ffprobe returned invalid JSON") from error


def check_dump(args):
    data = read_dump(args.dump)
    counts = check_annex_b(data)
    probe = probe_frames(args.ffprobe, data)
    streams = probe.get("streams", [])
    if len(streams) != 1:
        raise DumpError(f"expected one H.264 video stream, found {len(streams)} streams")
    stream = streams[0]
    if stream.get("codec_type") != "video" or stream.get("codec_name") != "h264":
        raise DumpError("expected the ffprobe decoder to report H.264 video")

    profile = stream.get("profile", "")
    if profile.casefold() != args.profile.casefold():
        raise DumpError(f"expected profile {args.profile!r}, found {profile or 'unknown'!r}")
    dimensions = (args.width, args.height)
    actual = (stream.get("width"), stream.get("height"))
    if actual != dimensions:
        raise DumpError(f"expected dimensions {args.width}x{args.height}, found {actual[0]}x{actual[1]}")

    frames = probe.get("frames", [])
    if not frames:
        raise DumpError("no decoded frames")
    if frames[0].get("key_frame") != 1:
        raise DumpError("first decoded frame was not marked as a key frame")
    for number, frame in enumerate(frames, start=1):
        actual = (frame.get("width"), frame.get("height"))
        if actual != dimensions:
            raise DumpError(f"frame {number} has unexpected dimensions {actual[0]}x{actual[1]}")
    if args.expected_frames is not None and len(frames) != args.expected_frames:
        raise DumpError(f"expected exactly {args.expected_frames} frames, decoded {len(frames)}")
    if args.min_frames is not None and len(frames) < args.min_frames:
        raise DumpError(f"expected at least {args.min_frames} frames, decoded {len(frames)}")

    return {
        "source": args.source,
        "input": str(args.dump),
        "size_bytes": len(data),
        "sha256": hashlib.sha256(data).hexdigest(),
        "codec": "h264",
        "profile": profile,
        "width": args.width,
        "height": args.height,
        "decoded_frames": len(frames),
        "key_frames": sum(frame.get("key_frame") == 1 for frame in frames),
        "nal_unit_count": sum(counts.values()),
        "nal_type_counts": dict(sorted(counts.items())),
        "required_nal_counts": {name: counts[kind] for kind, name in REQUIRED_NAL_TYPES.items()},
    }


def positive_int(value):
    try:
        number = int(value)
    except ValueError as error:
        raise argparse.ArgumentTypeError("expected a positive integer") from error
    if number < 1:
        raise argparse.ArgumentTypeError("expected a positive integer")
    return number


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("dump", type=Path, help="local raw Annex B dump, up to 32 MiB")
    parser.add_argument("--source", required=True, choices=("board-dump", "host-fixture"),
                        help="capture provenance supplied by the operator")
    parser.add_argument("--width", type=positive_int, required=True)
    parser.add_argument("--height", type=positive_int, required=True)
    parser.add_argument("--profile", required=True, help="expected ffprobe profile name")
    frame_count = parser.add_mutually_exclusive_group(required=True)
    frame_count.add_argument("--expected-frames", type=positive_int)
    frame_count.add_argument("--min-frames", type=positive_int)
    parser.add_argument("--ffprobe", default="ffprobe", help="path to the ffprobe executable")
    args = parser.parse_args()
    try:
        report = check_dump(args)
    except (DumpError, OSError) as error:
        print(f"H.264 check failed: {error}", file=sys.stderr)
        return 1
    print(json.dumps(report, indent=2))
    return 0


if __name__ == "__main__":
    sys.exit(main())
