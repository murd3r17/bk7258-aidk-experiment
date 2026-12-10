#!/usr/bin/env python3
"""Check this Genie NOR baseline and, optionally, a full pre-flash candidate."""

import argparse
import csv
import hashlib
import json
import runpy
import sys
from dataclasses import dataclass
from pathlib import Path, PureWindowsPath

FLASH_SIZE = 0x800000
STOCK_SHA256 = "3c85ba9c426aacc911fb1cf970b16586b7323c2f51396f883bb376c586280074"
TARGET_REV = "e34ee013e2fdfc57cab9cce63da01aa631c2fce8"
TARGET_FILES = {
    "boards/bk7258/common/partitions/bk7258/bk7258_ab_fixed_block_full_release.csv":
        "a48c5e20e6ab6fc647ad984d9be389488686a47a1eed8880bc3962cd054028c5",
    "boards/bk7258/common/release/bk7258_aidk_firstboot.release.csv":
        "53dc5ea1f86983acb5e0965b05abcd77690521f3cef739efeed2a45eb44341fd",
    "tools/bk7258/_lib/layout.py":
        "4d6adb608af284c9365572b9d5b06e3710a559cd2349e48cc4d50331c1a3f3d3",
}
DEFAULT_TEAM = (
    Path.home() / "bk7258-aidk-first-20261203" / "workspace"
    / "contest2026_135_yongwangzhiqian"
)
DEFAULT_MANIFEST = (
    Path(__file__).resolve().parents[2] / "上板记录" / "20261203_首次启动"
    / "Genie双读校验.json"
)


@dataclass(frozen=True)
class Region:
    name: str
    start: int
    end: int

    def contents(self, image):
        return image[self.start:self.end]

    def erased(self, image):
        return self.contents(image) == b"\xff" * (self.end - self.start)

    def span(self):
        return f"[0x{self.start:06X}, 0x{self.end:06X})"


# Names and boundaries are from Genie原厂分区核对.md. The last five entries
# describe the ordinary Beken board table beyond the embedded bootloader table.
STOCK_DATA = (
    Region("Genie.download", 0x4C8000, 0x7E7000),
    Region("Genie.usr_config", 0x7E7000, 0x7F7000),
    Region("Genie.未分配", 0x7F7000, 0x7FA000),
    Region("Genie.easyflash", 0x7FA000, 0x7FE000),
    Region("Genie.sys_rf", 0x7FE000, 0x7FF000),
    Region("Genie.sys_net", 0x7FF000, FLASH_SIZE),
)


def load_target(team):
    layout_path, policy_path, parser_path = [team / name for name in TARGET_FILES]
    for path, expected in zip((layout_path, policy_path, parser_path), TARGET_FILES.values()):
        canonical = path.read_bytes().replace(b"\r\n", b"\n")
        if hashlib.sha256(canonical).hexdigest() != expected:
            raise ValueError(f"目标文件 {path.name} 与固定提交 {TARGET_REV[:8]} 不符")

    load = runpy.run_path(str(parser_path))["load"]
    layout = load(layout_path)
    policy_text = policy_path.read_text(encoding="utf-8")
    policy = dict(csv.reader(
        line for line in policy_text.splitlines() if line and not line.startswith("#")
    ))
    regions = [Region(row.name, row.offset, row.end) for row in layout.partitions]
    if layout.flash_size != FLASH_SIZE or set(policy) != {row.name for row in regions}:
        raise ValueError("目标容量或首刷策略与分区表不符")
    return regions, policy


def read_image(path, label):
    if path.is_symlink() or not path.is_file():
        raise ValueError(f"{label}须为常规文件")
    with path.open("rb") as stream:
        data = stream.read(FLASH_SIZE + 1)
    if len(data) != FLASH_SIZE:
        raise ValueError(f"{label}须恰为 8 MiB（{FLASH_SIZE} 字节）")
    return data


def load_stock(manifest):
    record = json.loads(manifest.read_text(encoding="utf-8-sig"))
    if (
        not isinstance(record, dict)
        or record.get("sha256") != STOCK_SHA256
        or record.get("bytes") != FLASH_SIZE
        or record.get("two_reads_byte_identical") is not True
    ):
        raise ValueError("双读清单与固定基线不符")
    names = record.get("dumps")
    if not isinstance(names, list) or len(names) != 2 or not all(isinstance(x, str) for x in names):
        raise ValueError("双读清单须引用两份独立备份")
    folder = manifest.parent.resolve()
    files = []
    for name in names:
        relative = PureWindowsPath(name)
        path = folder.joinpath(*relative.parts)
        if relative.anchor or ".." in relative.parts or not path.resolve().is_relative_to(folder):
            raise ValueError("双读清单只能引用本记录目录内的相对路径")
        files.append(path)
    if files[0].samefile(files[1]):
        raise ValueError("双读清单引用了同一文件")
    first, second = (read_image(path, f"原厂备份 {i}") for i, path in enumerate(files, 1))
    if first != second or hashlib.sha256(first).hexdigest() != STOCK_SHA256:
        raise ValueError("两份原厂备份不一致，或 SHA-256 与固定基线不符")
    return first


def require_erased(image, regions, label):
    for region in regions:
        if not region.erased(image):
            raise ValueError(f"{label} {region.name} {region.span()} 含已编程字节")


def target_clear_regions(regions, policy):
    return [row for row in regions if policy[row.name] in {"factory-init", "transactional"}]


def check_stock_ranges(stock, regions, policy):
    overlaps = []
    for target in regions:
        if policy[target.name] != "replace":
            continue
        for source in STOCK_DATA:
            a, b = max(source.start, target.start), min(source.end, target.end)
            if a < b:
                overlaps.append(Region(f"{target.name} 与 {source.name}", a, b))
    require_erased(stock, overlaps, "目标工件替换范围覆盖原厂非程序区")
    require_erased(stock, STOCK_DATA[:3], "原厂数据范围")
    preinitial_regions = [row for row in regions if row.name == "factory_state"]
    require_erased(stock, target_clear_regions(regions, policy) + preinitial_regions, "目标初始地址")
    return overlaps


def check_candidate(candidate, stock, regions, policy):
    if len(candidate) != FLASH_SIZE:
        raise ValueError("候选须恰为 8 MiB")
    if candidate == stock:
        raise ValueError("原厂整片备份不属于 openVela 候选")

    require_erased(candidate, target_clear_regions(regions, policy), "候选首次初始化范围")
    position = 0
    for row in regions:
        if position < row.start and candidate[position:row.start] != stock[position:row.start]:
            raise ValueError(f"候选改变目标未分配区 {Region('', position, row.start).span()}")
        rule = policy[row.name]
        if rule == "device-unique" and row.contents(candidate) != row.contents(stock):
            raise ValueError(f"候选未原样保留 {row.name} {row.span()}")
        # The official factory derivative programs factory_state on purpose.
        if (rule == "replace" or row.name == "factory_state") and row.erased(candidate):
            raise ValueError(f"候选 {row.name} {row.span()} 仍为空白")
        position = row.end
    if candidate[position:] != stock[position:]:
        raise ValueError("候选改变尾部未分配区")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--team", type=Path, default=DEFAULT_TEAM, help="fixed openVela checkout")
    parser.add_argument("--manifest", type=Path, default=DEFAULT_MANIFEST, help="Genie dual-read record")
    parser.add_argument("--candidate", type=Path, help="complete pre-flash raw NOR image")
    args = parser.parse_args()
    try:
        regions, policy = load_target(args.team)
        stock = load_stock(args.manifest)
        overlaps = check_stock_ranges(stock, regions, policy)
        print("基线核验通过，两份 8 MiB 备份与固定 SHA-256 一致。")
        print(f"目标分区表和首刷策略已按提交 {TARGET_REV[:8]} 校验。")
        for overlap in overlaps:
            print(f"原厂非程序交集全 FF  {overlap.name} {overlap.span()}")
        print("原厂用户区、目标初始化地址及原厂空档均为全 FF。")
        for row in regions:
            if policy[row.name] == "device-unique":
                state = "全 FF" if row.erased(stock) else "含已编程字节"
                print(f"原厂物理尾区  {row.name} {row.span()} {state}")
        if args.candidate is None:
            print("本次只校验原厂基线。")
        else:
            candidate = read_image(args.candidate, "候选镜像")
            check_candidate(candidate, stock, regions, policy)
            print("候选保留区核验通过，目标初始化区、工件占位及原厂物理尾区符合检查。")
            print("签名、事务格式和硬件兼容性须另行验证。")
    except OSError:
        print("核验失败，无法读取指定的常规本地文件。", file=sys.stderr)
        return 1
    except ValueError as exc:
        if isinstance(exc, json.JSONDecodeError):
            print("核验失败，双读清单 JSON 格式错误。", file=sys.stderr)
        else:
            print(f"核验失败，{exc}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
