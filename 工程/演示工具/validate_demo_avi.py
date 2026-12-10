#!/usr/bin/env python3
"""Validate a copied BK7258 demo recording against serial evidence."""

import argparse
import hashlib
import json
from pathlib import Path
import re
import subprocess
import sys


TOOL_PINS = {
    "ffmpeg": ("6.1.4", "c60e1bba371b7ad98b393a9d4f90430dfefea4a83420db824e19f15cfc6d8172"),
    "ffprobe": ("6.1.4", "c16636390171d22a5bdf6e8a361456eedfd88ea1a17d73872d5e1870d9fe07d5"),
}


class InvalidEvidence(ValueError):
    """An input or decoder result fails an evidence check."""


def require(condition, message):
    if not condition:
        raise InvalidEvidence(message)


def uint_field(obj, key, minimum=1, maximum=0xFFFFFFFF):
    value = obj.get(key)
    require(type(value) is int and minimum <= value <= maximum,
            f"invalid integer field {key}")
    return value


def input_file(path):
    path = path.resolve(strict=True)
    require(path.is_file(), f"expected a regular file: {path}")
    return path


def sha256_file(path):
    digest = hashlib.sha256()
    with path.open("rb") as source:
        for chunk in iter(lambda: source.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def read_serial(path, fixture):
    raw = path.read_bytes()
    evidence = json.loads(raw)
    require(isinstance(evidence, dict), "expected a serial JSON object")
    expected_origin = "fixture" if fixture else "serial"
    require(type(evidence.get("schema")) is int and evidence["schema"] == 1
            and evidence.get("origin") == expected_origin
            and evidence.get("verdict") == "pass",
            f"expected a passing schema 1 serial stage with origin={expected_origin}")
    record = evidence.get("record")
    require(isinstance(record, dict), "serial evidence has no committed recording")
    session = uint_field(record, "session")
    sequence = uint_field(record, "sequence")
    filename = f"video-{session:08x}-{sequence:08x}.avi"
    require(record.get("path") == f"/recordings/{filename}",
            "serial recording path disagrees with session and sequence")
    fields = {
        "path": record["path"], "session": session, "sequence": sequence,
        "width": uint_field(record, "width", maximum=4096),
        "height": uint_field(record, "height", maximum=4096),
        "frames": uint_field(record, "frames", minimum=2),
        "bytes": uint_field(record, "bytes", minimum=225),
    }
    check = evidence.get("check_record")
    if "check_record_requested" in evidence:
        require(evidence["check_record_requested"] is (check is not None),
                "check_record_requested disagrees with the check_record result")
    expected_fnv = None
    if check is not None:
        require(isinstance(check, dict), "invalid check_record object")
        require(check.get("path") == fields["path"], "check_record path mismatch")
        require(check.get("mount") == "read-only", "check_record must report a read-only mount")
        for key in ("session", "sequence", "width", "height", "bytes"):
            require(uint_field(check, key) == fields[key],
                    f"check_record {key} mismatch")
        require(uint_field(check, "header_frames") == fields["frames"],
                "check_record header frame count mismatch")
        expected_fnv = check.get("fnv1a32")
        require(isinstance(expected_fnv, str)
                and re.fullmatch(r"(?:0[xX])?[0-9A-Fa-f]{8}", expected_fnv),
                "invalid check_record FNV-1a value")
        expected_fnv = f"{int(expected_fnv, 16):08x}"
    return hashlib.sha256(raw).hexdigest(), fields, filename, expected_fnv


def read_avi(path, expected_bytes, expected_fnv):
    require(path.stat().st_size == expected_bytes,
            f"copied AVI size disagrees with serial record ({expected_bytes} bytes)")
    digest = hashlib.sha256()
    fnv = 2166136261
    with path.open("rb") as source:
        header = source.read(12)
        require(len(header) == 12 and header[:4] == b"RIFF" and header[8:] == b"AVI ",
                "copied AVI has an invalid RIFF header")
        require(int.from_bytes(header[4:8], "little") + 8 == expected_bytes,
                "AVI RIFF length disagrees with the file size")
        source.seek(0)
        for chunk in iter(lambda: source.read(1024 * 1024), b""):
            digest.update(chunk)
            for byte in chunk:
                fnv = ((fnv ^ byte) * 16777619) & 0xFFFFFFFF
        require(source.tell() == expected_bytes, "copied AVI size changed while reading")
    fnv = f"{fnv:08x}"
    require(expected_fnv is None or fnv == expected_fnv,
            "copied AVI full-file FNV-1a disagrees with check_record")
    return {"name": path.name, "bytes": expected_bytes,
            "sha256": digest.hexdigest(), "fnv1a32": fnv}


def run_tool(path, *args):
    result = subprocess.run(
        [str(path), *map(str, args)], stdin=subprocess.DEVNULL,
        capture_output=True, text=True, encoding="utf-8", errors="replace",
        timeout=120, check=False,
    )
    require(result.returncode == 0,
            f"{path.name} exited {result.returncode}: {result.stderr.strip()[-1500:]}")
    return result


def pinned_tool(name, path):
    require(path.is_absolute(), f"--{name} requires an absolute executable path")
    path = input_file(path)
    version, expected_sha256 = TOOL_PINS[name]
    digest = sha256_file(path)
    require(digest == expected_sha256,
            f"{name} binary SHA-256 differs from the pinned WSL executable")
    version_line = run_tool(path, "-version").stdout.splitlines()[0]
    require(version_line.startswith(f"{name} version {version} "),
            f"{name} executable did not report version {version}")
    return path, {"path": str(path), "version": version, "sha256": digest}


def probe_video(tool, avi, record):
    response = run_tool(
        tool, "-v", "error", "-protocol_whitelist", "file",
        "-show_streams", "-show_format", "-show_frames",
        "-show_entries", "format=format_name:stream=codec_type,codec_name,codec_tag_string,width,height:"
        "frame=media_type,width,height", "-of", "json", avi,
    )
    require(not response.stderr.strip(), f"ffprobe reported decode errors: {response.stderr.strip()[-1500:]}")
    metadata = json.loads(response.stdout)
    require(metadata.get("format", {}).get("format_name") == "avi",
            "ffprobe did not recognize the AVI container")
    streams = metadata.get("streams", [])
    require(len(streams) == 1, "expected one stream in the board AVI")
    stream = streams[0]
    require(stream.get("codec_type") == "video" and stream.get("codec_name") == "mjpeg"
            and stream.get("codec_tag_string") == "MJPG", "expected a single MJPEG video stream")
    width, height = record["width"], record["height"]
    require((stream.get("width"), stream.get("height")) == (width, height),
            "AVI video stream dimensions disagree with the serial record")
    frames = metadata.get("frames", [])
    require(len(frames) == record["frames"], "ffprobe decoded frame count disagrees with the serial record")
    require(all((f.get("media_type"), f.get("width"), f.get("height")) == ("video", width, height)
                for f in frames), "decoded video frame dimensions disagree with the serial record")
    return {"codec": "mjpeg", "width": width, "height": height}


def decode_video(tool, avi, expected_frames):
    response = run_tool(
        tool, "-hide_banner", "-nostdin", "-loglevel", "error", "-xerror",
        "-err_detect", "explode", "-protocol_whitelist", "file", "-i", avi,
        "-map", "0:v:0", "-fps_mode", "passthrough", "-progress", "pipe:1", "-f", "null", "-",
    )
    require(not response.stderr.strip(), f"ffmpeg reported decode errors: {response.stderr.strip()[-1500:]}")
    progress = dict(line.split("=", maxsplit=1) for line in response.stdout.splitlines() if "=" in line)
    require(progress.get("progress") == "end", "ffmpeg did not finish the full decode")
    decoded = int(progress.get("frame", "0"))
    require(decoded == expected_frames and progress.get("dup_frames") == "0"
            and progress.get("drop_frames") == "0",
            f"ffmpeg decoded {decoded} frames; expected {expected_frames} with no drops or duplicates")
    return decoded


def preview_jpeg(tool, avi, destination):
    run_tool(
        tool, "-hide_banner", "-nostdin", "-loglevel", "error", "-xerror",
        "-err_detect", "explode", "-protocol_whitelist", "file", "-i", avi,
        "-map", "0:v:0", "-frames:v", "1", "-threads:v", "1",
        "-c:v", "mjpeg", "-update", "1", "-n", destination,
    )
    require(destination.is_file() and destination.stat().st_size > 0,
            "ffmpeg did not produce a JPEG preview")
    return {"name": destination.name, "sha256": sha256_file(destination)}


def validate(args, output, report):
    serial_path = input_file(args.serial_json)
    serial_sha, record, filename, expected_fnv = read_serial(serial_path, args.fixture)
    report.update(serial_sha256=serial_sha, record=record, check_record_present=expected_fnv is not None)

    avi = input_file(args.avi)
    require(args.avi.name == filename and avi.name == filename,
            f"copied AVI filename must match the committed recording: {filename}")
    report["avi"] = read_avi(avi, record["bytes"], expected_fnv)

    ffmpeg, report["ffmpeg"] = pinned_tool("ffmpeg", args.ffmpeg)
    ffprobe, report["ffprobe"] = pinned_tool("ffprobe", args.ffprobe)
    report["video"] = probe_video(ffprobe, avi, record)
    report["video"]["decoded_frames"] = decode_video(ffmpeg, avi, record["frames"])
    if args.preview:
        report["preview"] = preview_jpeg(ffmpeg, avi, output / "preview.jpg")
    require(sha256_file(avi) == report["avi"]["sha256"],
            "copied AVI changed during validation")
    require(sha256_file(serial_path) == serial_sha, "serial JSON changed during validation")


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--avi", type=Path, required=True, help="local copy with the original AVI filename")
    parser.add_argument("--serial-json", type=Path, required=True)
    parser.add_argument("--ffmpeg", type=Path, required=True, help="absolute path of the pinned WSL executable")
    parser.add_argument("--ffprobe", type=Path, required=True, help="absolute path of the pinned WSL executable")
    parser.add_argument("--out-dir", type=Path, required=True, help="new directory inside an existing PC directory")
    parser.add_argument("--preview", action="store_true", help="save the first decoded frame as JPEG")
    parser.add_argument("--fixture", action="store_true", help="accept only evidence explicitly labelled as a fixture")
    args = parser.parse_args(argv)

    output = args.out_dir.resolve()
    try:
        output.mkdir()
    except OSError as exc:
        parser.exit(2, f"Cannot create output directory: {exc}\n")

    report = {
        "schema": 1, "origin": "pc-media", "verdict": "fail",
        "provenance": "fixture" if args.fixture else "hardware",
    }
    try:
        validate(args, output, report)
        report["verdict"] = "pass"
    except (OSError, ValueError, subprocess.SubprocessError) as exc:
        report["error"] = str(exc)
        report.pop("preview", None)
        (output / "preview.jpg").unlink(missing_ok=True)

    try:
        partial = output / "media-demo.json.part"
        partial.write_text(json.dumps(report, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
        partial.rename(output / "media-demo.json")
    except OSError as exc:
        parser.exit(2, f"Cannot publish media evidence: {exc}\n")

    if report["verdict"] == "pass":
        print(output / "media-demo.json")
        return 0

    print(f"Validation failed: {report['error']}", file=sys.stderr)
    return 1


if __name__ == "__main__":
    sys.exit(main())
