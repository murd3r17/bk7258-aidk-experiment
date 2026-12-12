#!/usr/bin/env python3
"""Receive one explicit H.264 lab sample from a BK7258 LAN candidate."""

import argparse
import hashlib
import ipaddress
import os
from pathlib import Path
import socket
import struct
import time


HEADER = struct.Struct("!4sBBHHHIIII")
ACK = struct.Struct("!4sIII")
MAX_SAMPLE = 128 * 1024


def fnv1a(data):
    value = 2166136261
    for byte in data:
        value = ((value ^ byte) * 16777619) & 0xFFFFFFFF
    return value


def receive_exact(connection, size, deadline):
    received = bytearray()
    while len(received) != size:
        remaining = deadline - time.monotonic()
        if remaining <= 0:
            raise TimeoutError("transfer deadline")
        connection.settimeout(remaining)
        data = connection.recv(size - len(received))
        if not data:
            raise ValueError("peer closed before announced length")
        received.extend(data)
    return received


def receive(connection, destination, deadline):
    header = receive_exact(connection, HEADER.size, deadline)
    magic, version, codec, width, height, buffers, size, fhash, session, sequence = HEADER.unpack(header)
    if (magic, version, codec, width, height, buffers) != (b"BKL1", 1, 1, 640, 480, 3):
        raise ValueError("unsupported H.264 sample header")
    if not 0 < size <= MAX_SAMPLE or not session or not sequence:
        raise ValueError("invalid size or transaction identity")
    data = receive_exact(connection, size, deadline)
    if fnv1a(data) != fhash:
        raise ValueError("payload hash mismatch")
    remaining = deadline - time.monotonic()
    if remaining <= 0:
        raise TimeoutError("transfer deadline")
    with destination.open("xb") as file:
        file.write(data)
        file.flush()
        os.fsync(file.fileno())
    remaining = deadline - time.monotonic()
    if remaining <= 0:
        raise TimeoutError("sample saved, but transfer deadline passed before ACK")
    connection.settimeout(remaining)
    connection.sendall(ACK.pack(b"BKA1", session, sequence, fhash))
    return session, sequence, size, buffers, hashlib.sha256(data).hexdigest()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bind", required=True, type=ipaddress.IPv4Address)
    parser.add_argument("--peer", required=True, type=ipaddress.IPv4Address)
    parser.add_argument("--port", required=True, type=int)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    if not 1 <= args.port <= 65535:
        parser.error("--port must be in 1..65535")
    if args.bind.is_unspecified or args.bind.is_multicast:
        parser.error("--bind must select one local interface address")
    if args.output.exists():
        parser.error("output already exists")

    try:
        with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as listener:
            listener.bind((str(args.bind), args.port))
            listener.listen(1)
            deadline = time.monotonic() + 60
            print(f"LISTEN {args.bind}:{args.port} peer={args.peer}", flush=True)
            while True:
                remaining = deadline - time.monotonic()
                if remaining <= 0:
                    raise TimeoutError("no connection from expected peer")
                listener.settimeout(remaining)
                connection, source = listener.accept()
                with connection:
                    if source[0] != str(args.peer):
                        continue
                    receipt = receive(connection, args.output, time.monotonic() + 8)
                    break
    except (OSError, ValueError) as error:
        parser.exit(1, f"{error}\n")
    session, sequence, size, buffers, sha = receipt
    print(f"RECEIVED session={session:08x} sequence={sequence:08x} "
          f"bytes={size} picture_buffers={buffers} sha256={sha}")


if __name__ == "__main__":
    main()
