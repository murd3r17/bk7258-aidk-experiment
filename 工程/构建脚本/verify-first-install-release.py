#!/usr/bin/env python3
"""Verify the frozen 2026-12-03 BK7258 private release without writing images."""

import argparse
import hashlib
import json
import runpy
import struct
import subprocess
import sys
import zlib
from datetime import datetime
from pathlib import Path, PurePosixPath
from zipfile import ZipFile

PROJECT = Path.home() / "bk7258-aidk-first-20261203"
TEAM = PROJECT / "workspace" / "contest2026_135_yongwangzhiqian"
RELEASE = PROJECT / "private-install-20261203.Hpb7rU" / "release"
TEAM_REV = "e34ee013e2fdfc57cab9cce63da01aa631c2fce8"
CANDIDATE_SHA = "75a4f9835b7c701ec4bca343ce1b975492924dab8fec6b4eebde3712e351d6ef"
PACKAGE_SHA = "953c5ea9352e21f6a68b7c53f687263da46ad732319cc534ef609a45ba6b8307"
BUILD_SHA = "8a7f375006af3b350e0651bc48aec681bc22c82c0c1c8f35f833ed4cad2692b3"
LAYOUT_SHA = "510173147382a879c3c3a1012a142bb5d87d64ffa8cb5881c27f1e289d8c1657"
LAYOUT = {"identity": "bk7258-510173147382a879", "sha256": LAYOUT_SHA}
TARGET = {"board_family": "bk7258", "physical_board": "aidk_ai_toy"}
VERSION = "0.7.0+1"


def require(condition, label):
    if not condition:
        raise ValueError(label)


def digest(data):
    return hashlib.sha256(data).hexdigest()


def regular(path):
    require(path.is_file() and not path.is_symlink(), f"regular file required: {path.name}")
    return path.read_bytes()


def release_member(row, expected_digest=None, expected_size=None):
    name = PurePosixPath(row["path"])
    require(not name.is_absolute() and ".." not in name.parts, "unsafe release path")
    path = RELEASE.joinpath(*name.parts)
    require(path.resolve().is_relative_to(RELEASE.resolve()), "release path escapes root")
    data = regular(path)
    actual = digest(data)
    require(row["sha256"] == actual, f"{name.name}: release SHA-256")
    if expected_digest is not None:
        require(actual == expected_digest, f"{name.name}: frozen SHA-256")
    if expected_size is not None:
        require(row["size"] == len(data) == expected_size, f"{name.name}: length")
    print(f"PASS {name}: {len(data)} bytes sha256={actual}", flush=True)
    return path, data


def run(*command):
    subprocess.run(command, cwd=TEAM, check=True)


def erased(size):
    return b"\xff" * size


def verify_members(package, document, build, release, stock, operator, candidate, partitions, policy):
    security = document["security"]
    signed_executables = sorted(
        (row["artifact"], row["version"], row["security_counter"])
        for row in security["images"]
    )
    require(signed_executables == [("ap", VERSION, 1), ("cp", VERSION, 1)], "signed CP/AP version and counter")
    require(security["bl1_security_counter"] == build["rollback_floor"] == 1, "BL1 counter and build floor")
    for name in ("bl1_public_fingerprint", "mcuboot_public_fingerprint"):
        require(security[name] == build["trust"][name] == release["security"][name], f"linked {name}")
    require(document["target"] == release["target"] == build["target"] == TARGET, "linked board")
    package_layout = {key: document["layout"][key] for key in LAYOUT}
    build_layout = {key: build["layout"][key] for key in LAYOUT}
    require(package_layout == release["layout"] == build_layout == LAYOUT, "linked layout")
    print("PASS release/build/package board, layout, trust fingerprints and generation/security counters")

    images = document["images"]
    persistent = document["full_update"]
    writes = sorted([*images, persistent], key=lambda row: (row.get("artifact") == "boot", row["offset"]))
    overlay = release["data_impact"]["full_bin"]["package_overlay"]
    require(writes == overlay["writes"] and document["erases"] == overlay["erases"] == [], "linked release overlay")
    require(len(images) == 8 and {row["partition"] for row in images} ==
            {name for name, rule in policy.items() if rule == "replace"}, "all eight replacement members")
    require(persistent["partition"] == "persistent_data", "full package same-board persistent payload")

    # Read-only equivalent of upstream materialize_full_image: keep the base,
    # erase the replace partition padding and transactional ranges, overlay members.
    reconstructed = bytearray(stock)
    for name, part in partitions.items():
        if policy[name] in {"replace", "transactional"}:
            reconstructed[part.start:part.end] = erased(part.end - part.start)
    for row in writes:
        name = row["partition"]
        part = partitions[name]
        start, size = row["offset"], row["size"]
        end = start + size
        payload = package.read(row["member"])
        require(part.start <= start < end <= part.end, f"{name}: member geometry")
        require(len(payload) == size and digest(payload) == row["sha256"], f"{name}: member digest")
        require(operator[start:end] == payload, f"{name}: normal operator member mismatch")
        if name == "persistent_data":
            require(payload == part.contents(stock), "persistent payload does not match same-board input")
            print(f"PASS {row['member']} matches same-board input and normal operator [{start:#08x}, {end:#08x})")
        else:
            require(candidate[start:end] == payload, f"{name}: factory candidate member mismatch")
            print(f"PASS {row['member']} matches normal operator and factory candidate [{start:#08x}, {end:#08x})")
        reconstructed[start:end] = payload
    require(reconstructed == operator, "whole normal operator differs from base + verified overlay")
    print("PASS normal operator exactly reconstructed in memory from the verified package and same-board NOR")


def verify_factory(operator, candidate, factory, partitions):
    mutable = [partitions[name] for name in ("usr_config", "persistent_data", "factory_state")]
    expected_impact = [
        {"partition": part.name, "offset": part.start, "size": part.end - part.start, "operation": "initialize"}
        for part in mutable
    ]
    require(factory["data_impact"] == expected_impact, "factory data impact geometry")
    position = 0
    for part in mutable:
        require(operator[position:part.start] == candidate[position:part.start], "factory changed protected bytes")
        position = part.end
    require(operator[position:] == candidate[position:], "factory changed protected tail")
    user, data, journal = mutable
    reset = partitions["reset_marker"]
    for part in (user, data, reset):
        require(part.erased(candidate), f"{part.name}: factory erased state")
    require(reset.contents(operator) == reset.contents(candidate), "factory changed reset_marker")
    print("PASS factory delta stays within usr_config, persistent_data and factory_state")
    print("PASS usr_config, persistent_data and reset_marker are entirely FF")

    journal_bytes = journal.contents(candidate)
    record = journal_bytes[:128]
    require(len(journal_bytes) == 8192 and journal_bytes[128:] == erased(8192 - 128), "SFJ1 erased slots")
    require(struct.unpack_from(">4sIIIII", record) == (b"SFJ1", 1, 1, 1, data.start, data.end - data.start),
            "SFJ1 magic, format, sequence, phase or persistent data geometry")
    require(record[24:56] == bytes.fromhex(LAYOUT_SHA), "SFJ1 layout SHA-256")
    transaction = record[56:72]
    require(any(transaction) and transaction.hex() == factory["transaction"], "SFJ1 transaction")
    require(record[72:124] == bytes(52), "SFJ1 reserved field")
    require(struct.unpack_from(">I", record, 124)[0] == zlib.crc32(record[:124]), "SFJ1 CRC-32")
    print(f"PASS SFJ1 format=1 sequence=1 phase=1 data_offset={data.start:#08x} data_size={data.end-data.start:#08x}")
    print("PASS SFJ1 layout digest, nonzero release transaction, CRC-32, 52 zero-reserved bytes, remaining 8064 bytes FF")
    for part in mutable:
        count = sum(left != right for left, right in zip(part.contents(operator), part.contents(candidate)))
        print(f"PASS factory delta {part.name} {part.span()} changed_bytes={count}")


def verify(range_check):
    print(f"Offline verification started {datetime.now().astimezone().isoformat(timespec='seconds')}", flush=True)
    observed_rev = subprocess.check_output(["git", "rev-parse", "HEAD"], cwd=TEAM, text=True).strip()
    require(observed_rev == TEAM_REV, "fixed team commit")
    run("git", "diff", "--quiet", "HEAD", "--", "tools/bk7258", "boards/bk7258/common", "chips/bk7258/cp/bk7258_factory.c")
    print(f"PASS fixed team commit and verifier files {observed_rev}", flush=True)

    baseline = runpy.run_path(str(range_check))
    flash_size = baseline["FLASH_SIZE"]
    regions, policy = baseline["load_target"](TEAM)
    parts = {part.name: part for part in regions}
    stock = baseline["load_stock"](baseline["DEFAULT_MANIFEST"])
    release_bytes = regular(RELEASE / "release.json")
    release = json.loads(release_bytes)
    identity = release["identity"]
    require(release["format"] == "bk7258.release/2" and release["mode"] == "full", "private full release")
    require(release["version"] == identity["version"] == VERSION and
            release["generation"] == identity["security_counter"] == 1 and
            identity["board"] == TARGET["physical_board"], "release identity, version and generation")
    print(f"PASS private release {VERSION} generation=1 sha256={digest(release_bytes)}", flush=True)
    factory = release["factory_operator"]
    operator_row = release["operator"]
    require(release["recommended_flash"] == factory["path"] and factory["path"] != operator_row["path"],
            "recommended path is the distinct factory derivative")
    require(factory["format"] == "bk7258.factory-image/1" and
            factory["mode"] == "factory-only-not-ota" and
            factory["layout_sha256"] == LAYOUT_SHA and factory["device_unique_preserved"] is True,
            "factory metadata format, mode, layout and device preservation")
    require(factory["source_sha256"] == operator_row["sha256"], "linked factory source")
    candidate_path, candidate = release_member(factory, CANDIDATE_SHA, flash_size)
    _, operator = release_member(operator_row, expected_size=flash_size)
    package_path, _ = release_member(release["package"], PACKAGE_SHA)
    _, build_bytes = release_member(release["build_manifest"], BUILD_SHA)
    build_path = Path((PROJECT / "logs" / "build-manifest-path.txt").read_text(encoding="utf-8").strip())
    require(regular(build_path) == build_bytes, "private build evidence differs from live build manifest")
    build = json.loads(build_bytes)
    materialization = release["materialization"]
    require((materialization["flash_offset"], materialization["flash_end"], materialization["flash_size"]) ==
            (0, flash_size, flash_size), "release materialization geometry")
    accepted_row = materialization["accepted_base"]
    _, accepted_bytes = release_member(accepted_row, expected_size=accepted_row["size"])
    require(regular(RELEASE.parent / "accepted-base.json") == accepted_bytes, "local accepted base evidence differs")
    accepted = json.loads(accepted_bytes)
    require(accepted["format"] == "bk7258.accepted-base/1" and accepted["target"] == TARGET and
            accepted["layout"] == {**LAYOUT, "flash_size": flash_size}, "accepted same-board target and layout")
    require(accepted["base"] == {"sha256": digest(stock), "size": flash_size}, "accepted base differs from dual-read NOR")
    require(accepted["capture"]["device_id"] == accepted_row["device_id"] == factory["device_id"], "same-board identity")
    print("PASS accepted-base evidence is bound to the dual-read NOR and factory device metadata", flush=True)

    cli = [sys.executable, str(TEAM / "tools" / "bk7258" / "bk7258.py"), "verify"]
    run(*cli, "package", "--package", str(package_path))
    run(*cli, "trust", "--package", str(package_path), "--openssl", "/usr/bin/openssl")
    run(*cli, "build-manifest", "--manifest", str(build_path))
    run(sys.executable, str(range_check), "--candidate", str(candidate_path))
    require(digest(regular(package_path)) == PACKAGE_SHA, "package bytes changed during verification")
    with ZipFile(package_path) as package:
        document = json.loads(package.read("manifest.json"))
        verify_members(package, document, build, release, stock, operator, candidate, parts, policy)
    verify_factory(operator, candidate, factory, parts)
    print("PASS offline candidate verification", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--range-check", type=Path, default=Path(__file__).with_name("verify-first-flash.py"))
    args = parser.parse_args()
    try:
        verify(args.range_check.resolve())
    except (OSError, ValueError, KeyError, TypeError, subprocess.CalledProcessError) as error:
        print(f"FAIL offline candidate verification: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
