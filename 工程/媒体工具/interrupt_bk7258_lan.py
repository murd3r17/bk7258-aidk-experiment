#!/usr/bin/env python3
"""Read a prefix of one known BK7258 LAN capture and close it without ACK."""

import argparse
import ipaddress
import socket
import time

from receive_bk7258_lan import HEADER, MAX_SAMPLE, receive_exact

PRIVATE_LAB = tuple(map(ipaddress.IPv4Network, ("10.0.0.0/8", "172.16.0.0/12", "192.168.0.0/16")))


def abort_capture(connection, prefix, deadline):
    header = receive_exact(connection, HEADER.size, deadline)
    magic, version, codec, width, height, frames, size, _, session, seq = HEADER.unpack(header)
    if ((magic, version, codec, width, height, frames) != (b"BKL1", 1, 1, 640, 480, 3)
            or not session or not seq or not 0 < prefix < size <= MAX_SAMPLE):
        raise ValueError("invalid capture or prefix is not smaller than the payload")
    data = receive_exact(connection, prefix, deadline)
    return session, seq, size, len(data)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bind", type=ipaddress.IPv4Address, required=True)
    parser.add_argument("--peer", type=ipaddress.IPv4Address, required=True)
    parser.add_argument("--port", type=int, required=True)
    parser.add_argument("--prefix", type=int, default=64)
    args = parser.parse_args()
    if (not 1 <= args.port <= 65535 or not 1 <= args.prefix < MAX_SAMPLE
            or not all(any(ip in net for net in PRIVATE_LAB) for ip in (args.bind, args.peer))):
        parser.error("explicit RFC1918 bind/peer, valid port and bounded prefix are required")
    try:
        with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as server:
            server.bind((str(args.bind), args.port))
            server.listen(1)
            print(f"LISTEN {args.bind}:{args.port} peer={args.peer}", flush=True)
            deadline = time.monotonic() + 60
            while (remaining := deadline - time.monotonic()) > 0:
                server.settimeout(remaining)
                connection, peer = server.accept()
                with connection:
                    if peer[0] != str(args.peer):
                        continue
                    session, seq, size, received = abort_capture(
                        connection, args.prefix, min(deadline, time.monotonic()+8))
                    break
            else:
                raise TimeoutError("expected peer did not connect")
    except (OSError, ValueError) as error:
        parser.exit(1, f"{error}\n")
    print(f"ABORTED session={session:08x} sequence={seq:08x} bytes={size} received={received}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
