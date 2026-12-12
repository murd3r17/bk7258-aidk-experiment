#!/usr/bin/env python3
"""Prepare the unsigned C pair for delivery to an authorized BK7258 release operator."""

import argparse
import csv
import hashlib
import json
from pathlib import Path, PurePosixPath
import shutil

COMMIT = "73d3e004288a47757e6e38c970ae56643a4c6132"
MANIFEST_SHA = "36b87ed945d09af681ca3621472df0b20a1cf42531db27454f622c0ee7c75633"
TEAM = "e34ee013e2fdfc57cab9cce63da01aa631c2fce8"
NUTTX = "892be7ba7dc468f11f32eade4c553cc76b0219c3"
SDK_REV = "d6a9d1672534392e2f428751ba7c3b01920a2471"
LAYOUT = "bk7258-510173147382a879"
PROFILE_PAIR = "app_h264_lan_validation__openvela_ap_h264_lan_validation"
MANIFEST = Path("releases/mcuboot/build-manifest.json")
RAW_LIMIT = {"cp": 1_171_456, "ap": 2_023_424}


def sha(path):
    with path.open("rb") as stream:
        digest = hashlib.sha256()
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(block)
        return digest.hexdigest()


def check_file(path, expected, length=None):
    if not path.is_file() or (length is not None and length != path.stat().st_size) or sha(path) != expected:
        raise ValueError(f"size or SHA256 mismatch: {path}")


def collect(evidence):
    src = evidence / "C-resource"
    manifest = src / MANIFEST
    check_file(manifest, MANIFEST_SHA)
    data = json.loads(manifest.read_text(encoding="utf-8"))
    if (data["format"] != "bk7258.build-manifest/3" or data["boot"] != "mcuboot"
            or data["target"]["physical_board"] != "aidk_ai_toy"
            or data["layout"]["identity"] != LAYOUT or data["rollback_floor"] != 1
            or data["finalized_flash"] or data["provenance"]["source_commit"] != COMMIT
            or data["provenance"]["dependencies"]["nuttx"]["source_commit"] != NUTTX):
        raise ValueError("frozen build identity differs")
    deps = evidence / "logs/C-resource-dependencies.tsv"
    with deps.open(encoding="utf-8", newline="") as source:
        rows = {row["path"]: (row["frozen"], row["actual"])
                for row in csv.DictReader(source, delimiter="\t")}
    if (len(rows) != 41 or rows.get("contest2026_135_yongwangzhiqian") != (TEAM, COMMIT)
            or rows.get("nuttx") != (NUTTX, NUTTX)
            or any(x != y for name, (x, y) in rows.items() if name != "contest2026_135_yongwangzhiqian")):
        raise ValueError("frozen dependency receipt does not represent the expected build")
    with (src / "pair.tsv").open(encoding="utf-8", newline="") as source:
        facts = {row["role"]: row for row in csv.DictReader(source, delimiter="\t")}

    files = {MANIFEST}
    identity = {"requested_version": "0.7.0+6", "current_version": "0.7.0+5",
                "requested_security_counter": 6, "rollback_floor": 1,
                "build_commit": COMMIT, "team_revision": TEAM, "nuttx_revision": NUTTX,
                "sdk_revision": SDK_REV, "dependency_count": len(rows), "board": "aidk_ai_toy",
                "layout": data["layout"], "manifest_sha256": MANIFEST_SHA,
                "sdk_bundles": data["sdk"], "official_manifest": str(
                    (Path("out/bk7258/aidk_ai_toy") / PROFILE_PAIR / LAYOUT / MANIFEST).as_posix()),
                "trust_fingerprints": data["trust"], "update": "apps-only",
                "preserve": ["A", "BL1", "BL2", "OTP"]}
    for item in [*data["elfs"].values(), *data["inputs"].values()]:
        relative = PurePosixPath(item["path"])
        if relative.is_absolute() or ".." in relative.parts or "\\" in item["path"]:
            raise ValueError("unsafe manifest member path")
        path = Path(*relative.parts)
        check_file(src / path, item["sha256"], item["size"])
        files.add(path)
    for role in ("cp", "ap"):
        elf, raw, fact = data["elfs"][role], data["inputs"][role], facts[role]
        role_dir = Path(elf["path"]).parent
        if (elf["sha256"] != fact["elf_sha256"] or raw["sha256"] != fact["bin_sha256"]
                or raw["size"] != int(fact["raw_bytes"]) or raw["size"] >= RAW_LIMIT[role]
                or data["roles"][role]["build_identity"] != fact["identity"]):
            raise ValueError(f"inconsistent {role} pair receipt or raw capacity")
        for file, field in ((".config", "config_sha256"), ("nuttx.map", "map_sha256")):
            path = role_dir / file
            check_file(src / path, fact[field])
            files.add(path)
        config = (src / role_dir / ".config").read_text(encoding="utf-8")
        if ("CONFIG_BK7258_MCUBOOT_IMAGE=y" not in config
                or "CONFIG_BK7258_VISION_MEMINFO=y" not in config
                or ("CONFIG_BK7258_AP_CORE=y" in config) != (role == "ap")
                or fact["config_sha256"] != data["roles"][role]["resolved_config_sha256"]):
            raise ValueError(f"wrong {role} MCUboot resource profile")
        identity[f"{role}_raw_sha256"] = raw["sha256"]
        identity[f"{role}_elf_sha256"] = elf["sha256"]
        identity[role] = {"elf": elf, "raw": raw, "map_sha256": fact["map_sha256"],
                          "config_sha256": fact["config_sha256"], "vectors": fact["vectors"],
                          "raw_headroom_before_header_tlv": RAW_LIMIT[role] - raw["size"]}
    return src, deps, identity, sorted(files)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("g6a_evidence", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--official-verify-log", type=Path, required=True)
    args = parser.parse_args()
    try:
        src, deps, identity, files = collect(args.g6a_evidence)
        if "bk7258 verify build-manifest: PASS boot=mcuboot board=aidk_ai_toy layout=" + LAYOUT not in (
                args.official_verify_log.read_text(encoding="utf-8")):
            raise ValueError("missing official verifier receipt")
        args.output.mkdir()
        pair_root = (args.output / identity["official_manifest"]).parents[2]
        for relative in files:
            target = pair_root / relative
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(src / relative, target)
            check_file(target, sha(src / relative))
        for path, name in ((deps, "dependency-revisions.tsv"), (src / "pair.tsv", "pair.tsv"),
                           (args.official_verify_log, "verify-build-manifest.log")):
            shutil.copyfile(path, args.output / name)
        (args.output / "pair.json").write_text(json.dumps(identity, indent=2) + "\n", encoding="utf-8")
    except (OSError, ValueError, TypeError, KeyError) as error:
        parser.exit(1, f"{error}\n")
    print(json.dumps(identity, indent=2))


if __name__ == "__main__":
    main()
