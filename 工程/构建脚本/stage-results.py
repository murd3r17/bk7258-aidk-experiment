#!/usr/bin/env python3
"""Copy and check build manifest inputs and signed software for the course project."""

import hashlib
import json
import shutil
import sys
from pathlib import Path


def sha256(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def copy_checked(source, target, expected=None):
    if source.is_symlink() or not source.is_file():
        raise ValueError(f"expected a regular artifact: {source}")
    digest = sha256(source)
    if expected is not None and digest != expected:
        raise ValueError(f"unexpected source hash: {source}")
    target.parent.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(source, target)
    if sha256(target) != digest:
        raise ValueError(f"copied artifact hash differs: {target}")


project = Path(sys.argv[1]).resolve(strict=True)
destination = Path(sys.argv[2]).resolve(strict=True)
logs = project / "logs"
out = project / "workspace" / "out"
build_manifest = Path((logs / "build-manifest-path.txt").read_text().strip())
factory_software = Path((logs / "factory-software-path.txt").read_text().strip())
for path in (build_manifest, factory_software):
    if not path.resolve(strict=True).is_relative_to(out):
        raise ValueError(f"build record points outside output: {path}")

firmware = destination / "固件产物"
pair_root = build_manifest.parents[2]
image_root = firmware / "MCUboot"
manifest = json.loads(build_manifest.read_text())
if manifest["boot"] != "mcuboot" or manifest["target"]["physical_board"] != "aidk_ai_toy":
    raise ValueError("manifest does not identify the selected board and boot mode")

for section in ("inputs", "elfs", "finalized_flash"):
    for artifact in manifest[section].values():
        relative = Path(artifact["path"])
        source = pair_root / relative
        if not source.resolve(strict=True).is_relative_to(pair_root):
            raise ValueError(f"unsafe manifest artifact path: {relative}")
        copy_checked(source, image_root / relative, expected=artifact["sha256"])
copy_checked(build_manifest, image_root / build_manifest.relative_to(pair_root))

software = firmware / "工厂软件包"
packages = sorted((factory_software / "package").glob("*.bkpack"))
if len(packages) != 1:
    raise ValueError(f"expected one verified .bkpack, found {len(packages)}")
for source in [factory_software / "release.json", factory_software / "evidence/build-manifest.json", *packages]:
    copy_checked(source, software / source.relative_to(factory_software))

for name in ("declared-manifest.xml", "selected-projects.txt", "source-checkouts.tsv"):
    copy_checked(logs / name, destination / "构建记录" / name)

checksums = firmware / "SHA256SUMS.txt"
lines = [
    f"{sha256(path)}  {path.relative_to(firmware).as_posix()}"
    for root in (image_root, software)
    for path in sorted(root.rglob("*"))
    if path.is_file()
]
checksums.write_text("\n".join(lines) + "\n")
print(f"Copied and checked {len(lines)} firmware output files in {firmware}")