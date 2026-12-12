# SPDX-License-Identifier: Apache-2.0
"""Exercise D-G3-av's real recording service, writers, lease and flash-free recovery."""

import argparse
import hashlib
import json
import os
from pathlib import Path
import shlex
import shutil
import subprocess
import wave

from test_bk7258_frame_trace import FS, KMALLOC


BASELINE_MANIFEST = "c4f8aad8ecb173f2124b51fe84757f2fbeba8446abdbbb826b7b6e0c6b392002"
BASELINE_COMMIT = "f149c99b899819852042572db111a59e9bfc9e98"
SOURCES = (
    "bk7258_vision_core", "bk7258_vision_record", "bk7258_vision_av",
    "bk7258_capture_wav", "bk7258_vision_frame_trace", "bk7258_media_volume",
)


def write_header(headers, name, data):
    target = headers / name
    target.parent.mkdir(parents=True, exist_ok=True)
    target.write_text(data, encoding="ascii")


def copy_header(headers, name, source):
    target = headers / name
    target.parent.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(source, target)


def run(command, log=None):
    if log is None:
        return subprocess.run(command, check=True, timeout=60)
    with log.open("wb") as output:
        return subprocess.run(command, stdout=output, stderr=subprocess.STDOUT,
                              check=True, timeout=60)


def probe(path, log):
    checked = subprocess.run(
        ["ffprobe", "-v", "error", "-count_frames", "-show_streams", "-of", "json", path],
        capture_output=True, timeout=30, check=True,
    )
    assert not checked.stderr, checked.stderr
    log.write_bytes(checked.stdout)
    streams = json.loads(checked.stdout)["streams"]
    assert len(streams) == 1
    return streams[0]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--workspace", type=Path, required=True)
    parser.add_argument("--manifest", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--manifest-sha256", default=BASELINE_MANIFEST,
                        help="expected SHA256 of the official D build manifest")
    parser.add_argument("--check-trial", action="store_true",
                        help="also run the trial assertions against the historical baseline")
    args = parser.parse_args()
    manifest = args.manifest.read_bytes()
    assert hashlib.sha256(manifest).hexdigest() == args.manifest_sha256
    check_trial = args.check_trial or args.manifest_sha256 != BASELINE_MANIFEST
    build = json.loads(manifest)
    for relative, pin in (("nuttx", "892be7ba7dc468f11f32eade4c553cc76b0219c3"),
                          ("packages/ai_agent", "76c65bc6231a7eeb49c32f8938a3d005a4221776")):
        revision = subprocess.check_output(
            ["git", "-C", args.workspace / relative, "rev-parse", "HEAD"],
            text=True, timeout=10,
        ).strip()
        assert revision == pin
    commit = build["provenance"]["source_commit"]
    if args.manifest_sha256 == BASELINE_MANIFEST:
        assert commit == BASELINE_COMMIT
    ap = args.manifest.parents[2] / build["elfs"]["ap"]["path"]
    config = ap.with_name(".config").read_bytes()
    assert hashlib.sha256(config).hexdigest() == build["roles"]["ap"]["resolved_config_sha256"]
    options = dict(line.split("=", 1) for line in config.decode().splitlines()
                   if line.startswith("CONFIG_"))
    switches = (
        "VISION_SERVICE", "VISION_FRAME_TRACE", "VISION_FRAME_TRACE_EXPORT",
        "VISION_RECORD_AV", "USBMODE", "AP_CORE", "MCUBOOT_IMAGE", "OTA_RPMSG",
    )
    settings = (
        "VISION_DEVPATH", "VISION_WIDTH", "VISION_HEIGHT", "VISION_JPEG_BUFFER_BYTES",
        "VISION_RECORD_BUFFERS", "VISION_CAPTURE_TIMEOUT_MS", "VISION_FPS",
        "VISION_RPC_PRIORITY", "VISION_RPC_STACKSIZE",
    )
    flags = []
    for option in switches:
        name = "CONFIG_BK7258_" + option
        assert options[name] == "y"
        flags.append(f"-D{name}=1")
    for option in settings:
        name = "CONFIG_BK7258_" + option
        flags.append(f"-D{name}={options[name]}")

    tests = Path(__file__).resolve().parent
    team = tests.parents[2]
    app = team / "app/bk7258"
    for option in ("BK7258_DVP_H264_COMPAT", "BK7258_YUV_H264",
                   "BK7258_AIDK_CAMERA_H264", "BK7258_VISION_H264_RAM",
                   "BK7258_VISION_H264_LAN"):
        assert options.get("CONFIG_" + option) != "y", option
    # Bind the real sources and headers to the firmware described by the manifest.
    # This permits a separately committed fixture, but rejects a mixed source tree.
    diff = ["git", "-C", team, "diff", "--exit-code", commit, "--",
            "app/bk7258", "chips/bk7258/include"]
    run(diff)
    args.output.mkdir(mode=0o700)
    headers = args.output / "include"
    for name in ("sys/videoio.h", "sys/video_controls.h", "nuttx/fs/ioctl.h",
                 "nuttx/serial/tioctl.h"):
        copy_header(headers, name, args.workspace / "nuttx/include" / name)
    copy_header(headers, "voice/audio_capture.h",
                args.workspace / "packages/ai_agent/include/voice/audio_capture.h")
    copy_header(headers, "arch/chip/bk7258_usbmode.h",
                team / "chips/bk7258/include/bk7258_usbmode.h")
    write_header(headers, "sys/ioctl.h", "int ioctl(int fd, int request, ...);\n")
    write_header(headers, "nuttx/fs/fs.h", FS)
    write_header(headers, "nuttx/kmalloc.h", KMALLOC)
    fixture = args.output / "frame.jpg"
    run(["ffmpeg", "-nostdin", "-v", "error", "-f", "lavfi", "-i",
         "color=black:size=640x480:rate=10", "-frames:v", "1",
         "-c:v", "mjpeg", "-threads", "1", fixture], args.output / "fixture-ffmpeg.log")

    executable = args.output / "record-av"
    wrappers = ("open", "close", "write", "fsync", "unlink", "mkdir", "mount", "umount",
                "mmap", "munmap", "ioctl", "pthread_attr_setstacksize")
    run([*shlex.split(os.environ.get("CC", "cc")), "-std=gnu11", "-Wall", "-Wextra", "-Werror",
         "-D_GNU_SOURCE", "-DFAR=", "-DTICK2MSEC(ticks)=(ticks)", "-pthread", "-no-pie",
         "-fsanitize=address,undefined", "-fno-omit-frame-pointer",
         "-ffunction-sections", "-fdata-sections", "-Wl,--gc-sections",
         *flags, "-I", headers, "-I", tests / "mocks", "-I", app,
         "-I", team / "chips/bk7258/include", tests / "test_bk7258_record_av.c",
         *(app / (name + ".c") for name in SOURCES),
         *(f"-Wl,--wrap={symbol}" for symbol in wrappers), "-o", executable],
        args.output / "compile.log")
    files = args.output / "captures"
    files.mkdir()
    command = [executable, files, fixture]
    if check_trial:
        command.append("trial")
    run(command, args.output / "stress.log")

    sequences = [*range(1, 26, 2), 28, 30]
    pairs = []
    for sequence in sequences:
        avi = files / f"video-aabb00cc-{sequence:08x}.avi"
        wav = files / f"audio-aabb00cc-{sequence:08x}.wav"
        video = probe(avi, args.output / f"probe-{sequence:02d}-avi.json")
        assert (video["codec_name"], video["width"], video["height"],
                int(video["nb_read_frames"])) == ("mjpeg", 640, 480, 10)
        audio = probe(wav, args.output / f"probe-{sequence:02d}-wav.json")
        assert audio["codec_name"] == "pcm_s16le"
        with wave.open(str(wav), "rb") as stream:
            assert (stream.getframerate(), stream.getnchannels(), stream.getsampwidth(),
                    stream.getnframes()) == (16000, 1, 2, 16320)
            assert len(stream.readframes(16321)) == 32640
        run(["ffmpeg", "-nostdin", "-v", "error", "-xerror", "-err_detect", "explode",
             "-i", avi, "-i", wav, "-map", "0:v", "-map", "1:a", "-f", "null", "-"],
            args.output / f"decode-{sequence:02d}.log")
        pairs.append({"sequence": sequence, "avi": avi.name, "wav": wav.name,
                      "avi_sha256": hashlib.sha256(avi.read_bytes()).hexdigest(),
                      "wav_sha256": hashlib.sha256(wav.read_bytes()).hexdigest()})
    assert len(list(files.iterdir())) == 2 * len(sequences)
    (args.output / "result.json").write_text(json.dumps({
        "source": "host-fixture",
        "source_commit": commit,
        "build_manifest_sha256": args.manifest_sha256,
        "trial_gate_checked": check_trial,
        "synthetic_jpeg_sha256": hashlib.sha256(fixture.read_bytes()).hexdigest(),
        "decoded_pairs": pairs,
        "aborted_busy_unmount_sequence": 28,
    }, indent=2) + "\n", encoding="utf-8")
    print((args.output / "stress.log").read_text(), end="")
    print(f"{len(pairs)} complete JPEG/PCM output pairs strictly decoded")


if __name__ == "__main__":
    main()
