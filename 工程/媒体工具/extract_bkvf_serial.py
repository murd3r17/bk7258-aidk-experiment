#!/usr/bin/env python3
"""Reassemble one complete CP frame-trace response into BKVF bytes."""

import argparse
import hashlib
from pathlib import Path
import re

from decode_bkvf import DEPTH, HEADER, MARK, decode


PAGE = 128
MAX_BYTES = HEADER.size + DEPTH * MARK.size
BEGIN = re.compile(r"BKVF BEGIN session=([0-9a-f]{8}) sequence=([0-9a-f]{8}) bytes=(\d{1,5})")
CHUNK = re.compile(r"BKVF CHUNK offset=(\d{1,5}) data=([0-9a-f]{2,256})")
END = re.compile(r"BKVF END bytes=(\d{1,5}) fnv1a=([0-9a-f]{8})")


def fnv1a(data):
    digest = 2166136261
    for byte in data:
        digest = ((digest ^ byte) * 16777619) & 0xFFFFFFFF
    return digest


def extract(lines, identity):
    output = bytearray()
    total = None
    result = None
    for line in lines:
        line = line.strip()
        if line.startswith("BKVF BEGIN"):
            match = BEGIN.fullmatch(line)
            if total is not None:
                raise ValueError("another trace began before the current trace ended")
            if match is None:
                raise ValueError("malformed trace header")
            first, second, length = match.groups()
            if (int(first, 16), int(second, 16)) != identity:
                continue
            if result is not None:
                raise ValueError("more than one export has the requested identity")
            total = int(length)
            if not HEADER.size <= total <= MAX_BYTES:
                raise ValueError("trace byte count outside supported range")
            continue
        if total is None:
            continue
        if line.startswith("BKVF FAIL"):
            raise ValueError(f"device aborted trace export: {line}")
        if line.startswith("BKVF CHUNK"):
            match = CHUNK.fullmatch(line)
            if match is None:
                raise ValueError("malformed trace page")
            offset, encoded = match.groups()
            page = bytes.fromhex(encoded)
            if (int(offset) != len(output) or not page or
                    len(page) != min(PAGE, total - len(output))):
                raise ValueError("trace page missing, duplicated, or out of range")
            output.extend(page)
        if line.startswith("BKVF END"):
            match = END.fullmatch(line)
            if match is None:
                raise ValueError("malformed trace footer")
            length, hash_text = match.groups()
            if len(output) != total or int(length) != total or fnv1a(output) != int(hash_text, 16):
                raise ValueError("trace size or checksum mismatch")
            trace = decode(output)
            if (trace["session"], trace["request"]) != identity:
                raise ValueError("BKVF payload has a different recording identity")
            result = bytes(output)
            total = None
    if total is not None or result is None:
        raise ValueError("complete requested trace was not found")
    return result


def record_id(value):
    if re.fullmatch(r"[0-9A-Fa-f]{8}", value) is None or int(value, 16) == 0:
        raise argparse.ArgumentTypeError("expected eight nonzero-base hexadecimal digits")
    return int(value, 16)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("serial", type=Path, help="original CP serial capture")
    parser.add_argument("output", type=Path, help="new .bkvf file")
    parser.add_argument("--session", type=record_id, required=True)
    parser.add_argument("--sequence", type=record_id, required=True)
    args = parser.parse_args()

    try:
        with args.serial.open(encoding="utf-8", errors="replace") as source:
            blob = extract(source, (args.session, args.sequence))
        with args.output.open("xb") as destination:
            destination.write(blob)
    except (OSError, ValueError) as err:
        parser.exit(1, f"{err}\n")
    print(f"bytes={len(blob)} sha256={hashlib.sha256(blob).hexdigest()}")


if __name__ == "__main__":
    main()
