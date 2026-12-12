#!/usr/bin/env python3
"""Reconstruct one complete BKH264 RAM export from a CP serial transcript."""

import argparse
import hashlib
import re
from pathlib import Path


CAPACITY = 128 * 1024
CHUNK = 32
FRAME_BUFFERS = 3
MAX_TRANSCRIPT = 16 * 1024 * 1024

BEGIN = re.compile(
    rb"BKH264 BEGIN id=([0-9a-f]{8}) bytes=([0-9]{1,6}) "
    rb"frames=([0-9]{1,2}) fnv1a=([0-9a-f]{8})"
)
DATA = re.compile(
    rb"BKH264 DATA id=([0-9a-f]{8}) offset=([0-9]{1,6}) hex=([0-9a-f]{2,64})"
)
END = re.compile(
    rb"BKH264 END id=([0-9a-f]{8}) bytes=([0-9]{1,6}) fnv1a=([0-9a-f]{8})"
)


def fnv1a(data):
    value = 2166136261
    for byte in data:
        value = ((value ^ byte) * 16777619) & 0xFFFFFFFF
    return value


def extract(raw, identity=None):
    lines = raw.splitlines()
    sessions = [
        (index, match)
        for index, line in enumerate(lines)
        if (match := BEGIN.fullmatch(line)) is not None
        and (identity is None or match[1] == identity)
    ]
    if len(sessions) != 1:
        raise ValueError(f"expected one BEGIN for selected capture, found {len(sessions)}")
    start, begin = sessions[0]
    capture_id, size, frames, expected_hash = begin.groups()
    size, frames, expected_hash = int(size), int(frames), int(expected_hash, 16)
    if int(capture_id, 16) == 0 or not 0 < size <= CAPACITY or frames != FRAME_BUFFERS:
        raise ValueError("invalid BEGIN fields")

    collected = bytearray()
    for line in lines[start + 1:]:
        if line.startswith((b"BKH264 BEGIN", b"BKH264 FAIL", b"BKH264 RELEASE FAIL")):
            raise ValueError("capture interrupted before END")
        if line.startswith(b"BKH264 DATA"):
            match = DATA.fullmatch(line)
            if match is None or match[1] != capture_id or int(match[2]) != len(collected):
                raise ValueError(f"invalid or out-of-order chunk at offset {len(collected)}")
            chunk = bytes.fromhex(match[3].decode("ascii"))
            if len(chunk) != min(CHUNK, size - len(collected)) or not chunk:
                raise ValueError(f"incorrect chunk length at offset {len(collected)}")
            collected.extend(chunk)
        elif line.startswith(b"BKH264 END"):
            end = END.fullmatch(line)
            if (end is None or end[1] != capture_id or int(end[2]) != size
                    or int(end[3], 16) != expected_hash or len(collected) != size
                    or fnv1a(collected) != expected_hash):
                raise ValueError("END does not match the captured bytes")
            return capture_id.decode("ascii"), frames, bytes(collected)
    raise ValueError("missing END")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("serial_log", type=Path)
    parser.add_argument("output_h264", type=Path)
    parser.add_argument("--id", type=lambda value: value.lower().encode("ascii"))
    args = parser.parse_args()
    if args.id is not None and re.fullmatch(rb"[0-9a-f]{8}", args.id) is None:
        parser.error("--id must contain eight hexadecimal digits")
    try:
        with args.serial_log.open("rb") as file:
            raw = file.read(MAX_TRANSCRIPT + 1)
        if len(raw) > MAX_TRANSCRIPT:
            raise ValueError("serial transcript exceeds 16 MiB")
        identity, frames, data = extract(raw, args.id)
        with args.output_h264.open("xb") as output:
            output.write(data)
    except (OSError, ValueError) as error:
        parser.exit(1, f"{error}\n")
    print(f"id={identity} bytes={len(data)} picture_buffers={frames} "
          f"sha256={hashlib.sha256(data).hexdigest()}")


if __name__ == "__main__":
    main()
