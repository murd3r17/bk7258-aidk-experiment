"""Combine existing first-boot, camera and copied-file evidence for the AIDK demo."""
import argparse
import hashlib
import json
from pathlib import Path
import re
import sys

IMAGE_SHA = "75a4f9835b7c701ec4bca343ce1b975492924dab8fec6b4eebde3712e351d6ef"
BOOT_CHECKS = (
    "identity", "AP", "RPTUN", "CPU2", "health", "usb_rpmsg",
    "ota_pair", "ota_version", "data_littlefs", "same_boot_generation",
)
VIDEO_NAME = re.compile(r"/recordings/video-[0-9a-f]{8}-[0-9a-f]{8}\.avi\Z")
MAX_JSON = 8 * 1024 * 1024
MAX_RAW = 32 * 1024 * 1024

def require(condition, reason):
    if not condition:
        raise ValueError(reason)

def sha256(contents):
    return hashlib.sha256(contents).hexdigest()

def load_report(path):
    with path.open("rb") as handle:
        data = handle.read(MAX_JSON + 1)
    require(0 < len(data) <= MAX_JSON, "invalid evidence JSON size")
    report = json.loads(data.decode("utf-8-sig"))
    require(type(report) is dict and type(report.get("schema")) is int
            and report["schema"] == 1, "unsupported evidence schema")
    return report, sha256(data)

def verify_raw(parent, raw):
    require(raw["file"] == "serial.raw", "expected local serial.raw")
    length = raw["bytes"]
    require(type(length) is int and 0 < length <= MAX_RAW, "invalid raw capture length")
    with (parent / "serial.raw").open("rb") as handle:
        content = handle.read(length + 1)
    require(len(content) == length and sha256(content) == raw["sha256"],
            "raw serial evidence changed")

def assess(boot_path, serial_path, media_path, fixture=False):
    expected_origin = "fixture" if fixture else "serial"
    boot, boot_hash = load_report(boot_path)
    serial, serial_hash = load_report(serial_path)
    media, media_hash = load_report(media_path)
    core = boot["acceptance"]
    require(boot["origin"] == serial["origin"] == expected_origin, "wrong evidence origin")
    require(media["origin"] == "pc-media" and
            media["provenance"] == ("fixture" if fixture else "hardware"),
            "wrong media provenance")
    require(core["verdict"] == serial["verdict"] == media["verdict"] == "pass"
            and core["target"] == "aidk_ai_toy_nuttx", "an acceptance stage did not pass")
    require(all(core["checks"][name]["status"] == "pass" for name in BOOT_CHECKS),
            "incomplete first-boot checks")
    version = core["checks"]["ota_version"]["detail"]
    require(version["version"] == "0.7.0+1" and version["counter"] == 1,
            "unexpected firmware version or security counter")
    require(fixture or boot["image_sha256_operator_supplied"] == IMAGE_SHA,
            "supply the first-install image SHA in FirstBootAccept")
    require(boot["port"]["port"] == serial["port"]["port"] and
            serial["first_boot"]["sha256"] == boot_hash, "first-boot and camera evidence differ")
    require(media["serial_sha256"] == serial_hash, "serial and media evidence differ")
    verify_raw(boot_path.parent, boot["raw"])
    verify_raw(serial_path.parent, serial["raw"])

    record = serial["record"]
    check = serial["check_record"]
    avi = media["avi"]
    video = media["video"]
    require(check is not None and media["check_record_present"] is True,
            "run the serial stage with -CheckRecord")
    require(VIDEO_NAME.fullmatch(record["path"]) is not None and
            record["path"] == check["path"] == media["record"]["path"] and
            record["path"].rsplit("/", 1)[-1] == avi["name"], "recorded file identities differ")
    expected_frames = record["frames"]
    expected_dimensions = (record["width"], record["height"])
    require((video["width"], video["height"]) == expected_dimensions == (640, 480)
            and video["codec"] == "mjpeg", "unexpected decoded video format")
    require(type(expected_frames) is int and expected_frames > 0
            and expected_frames == check["header_frames"] == video["decoded_frames"],
            "video frame counts differ")
    require(type(record["bytes"]) is int and record["bytes"] > 0
            and record["bytes"] == check["bytes"] == avi["bytes"] and
            check["fnv1a32"] == avi["fnv1a32"], "recording size or FNV-1a differs")
    require(re.fullmatch("[0-9a-f]{64}", avi["sha256"]) is not None
            and re.fullmatch("[0-9a-f]{8}", avi["fnv1a32"]) is not None,
            "missing local media digests")
    return {
        "schema": 1, "origin": "demo-summary",
        "provenance": "fixture" if fixture else "hardware",
        "verdict": "pass", "boot_sha256": boot_hash,
        "serial_sha256": serial_hash, "media_sha256": media_hash,
        "image_sha256_operator_supplied": boot.get("image_sha256_operator_supplied"),
        "version": version["version"], "port": boot["port"]["port"],
        "checks": {name: core["checks"][name]["status"] for name in BOOT_CHECKS},
        "record": {"path": record["path"], "frames": expected_frames,
                   "width": record["width"], "height": record["height"],
                   "bytes": avi["bytes"], "fnv1a32": avi["fnv1a32"],
                   "sha256": avi["sha256"]},
    }

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--boot", type=Path, required=True)
    parser.add_argument("--serial", type=Path, required=True)
    parser.add_argument("--media", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--fixture", action="store_true")
    args = parser.parse_args()
    try:
        report = assess(args.boot, args.serial, args.media, args.fixture)
        with args.output.open("x", encoding="utf-8", newline="\n") as handle:
            json.dump(report, handle, ensure_ascii=False, indent=2)
            handle.write("\n")
    except (OSError, UnicodeError, ValueError, KeyError, TypeError, AttributeError) as error:
        print(f"Evidence incomplete: {error}", file=sys.stderr)
        return 2
    mode = "FIXTURE" if args.fixture else "HARDWARE EVIDENCE"
    details = report["record"]
    print(f"{mode}: {report['version']} {report['port']} · "
          f"{details['path']} · {details['width']}x{details['height']} · "
          f"{details['frames']} decoded frames")
    return 0

if __name__ == "__main__":
    sys.exit(main())
