"""Validate one exported AVI and generate the linked AIDK demo summary."""
import argparse
from pathlib import Path
import subprocess
import sys

from summarize_demo import VIDEO_NAME, load_report, require


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--boot", type=Path, required=True)
    parser.add_argument("--serial", type=Path, required=True)
    parser.add_argument("--recordings", type=Path, required=True,
                        help="directory holding the local copy of the board's recordings")
    parser.add_argument("--out-dir", type=Path, required=True, help="new evidence directory")
    parser.add_argument("--ffmpeg", type=Path, default=Path("/usr/local/bin/ffmpeg"))
    parser.add_argument("--ffprobe", type=Path, default=Path("/usr/local/bin/ffprobe"))
    parser.add_argument("--fixture", action="store_true")
    args = parser.parse_args()
    try:
        boot, boot_sha = load_report(args.boot)
        serial, _ = load_report(args.serial)
        expected_origin = "fixture" if args.fixture else "serial"
        require(boot["origin"] == serial["origin"] == expected_origin, "wrong evidence origin")
        require(boot["acceptance"]["verdict"] == serial["verdict"] == "pass",
                "run first-boot and camera acceptance before copying the recording")
        require(serial["first_boot"]["sha256"] == boot_sha, "wrong first-boot receipt")
        require(serial["check_record"] is not None, "run the camera stage with -CheckRecord")
        require(args.recordings.is_dir(), "provide the directory containing the copied AVI")
        path = serial["record"]["path"]
        require(VIDEO_NAME.fullmatch(path) is not None, "unexpected recording name")
        avi = args.recordings / path.rsplit("/", 1)[-1]
        require(avi.is_file(), f"copy the recorded AVI first: {avi.name}")
        output = args.out_dir.resolve()
        output.mkdir()
        scripts = Path(__file__).resolve().parent
        media = output / "media"
        fixture_flag = ["--fixture"] if args.fixture else []
        result = subprocess.run(
            [sys.executable, "-B", str(scripts / "validate_demo_avi.py"),
             "--avi", str(avi.resolve()), "--serial-json", str(args.serial.resolve()),
             "--ffmpeg", str(args.ffmpeg.resolve()), "--ffprobe", str(args.ffprobe.resolve()),
             "--out-dir", str(media), "--preview", *fixture_flag],
            check=False,
        )
        if result.returncode:
            return result.returncode
        return subprocess.run(
            [sys.executable, "-B", str(scripts / "summarize_demo.py"),
             "--boot", str(args.boot.resolve()), "--serial", str(args.serial.resolve()),
             "--media", str(media / "media-demo.json"),
             "--output", str(output / "demo-summary.json"), *fixture_flag],
            check=False,
        ).returncode
    except (ValueError, KeyError, TypeError, OSError, AttributeError) as error:
        print(f"Could not complete the demo evidence: {error}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
