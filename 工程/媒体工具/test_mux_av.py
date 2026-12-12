#!/usr/bin/env python3
"""Exercise the CLI against locally generated video and audio markers."""

from array import array
import json
import math
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
import wave


SCRIPT = Path(__file__).with_name("mux_av.py")
RATE = 16000
SIZE = 64
FPS = 20


def ffmpeg(*options):
    return subprocess.run(["ffmpeg", "-v", "error", "-nostdin", *options], check=True,
                          capture_output=True, timeout=30).stdout


def write_audio(path, marker_ms, rate=RATE):
    samples = array("h", [0]) * (2 * rate)
    start = marker_ms * rate // 1000
    for sample in range(rate // 10):
        samples[start + sample] = int(12000 * math.sin(2 * math.pi * 960 * sample / rate))
    if sys.byteorder == "big":
        samples.byteswap()
    with wave.open(str(path), "wb") as wav:
        wav.setparams((1, 2, rate, 0, "NONE", "not compressed"))
        wav.writeframes(samples.tobytes())


class MuxTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        scratch = tempfile.TemporaryDirectory(prefix="bk7258-mux-")
        cls.addClassCleanup(scratch.cleanup)
        cls.root = Path(scratch.name) / "音视频 样本"
        cls.root.mkdir()
        cls.video = cls.root / "测试画面.avi"
        ffmpeg("-f", "lavfi", "-i", f"color=black:s={SIZE}x{SIZE}:r={FPS}:d=2",
               "-vf", "drawbox=color=white:t=fill:enable='between(n,15,17)'",
               "-c:v", "mjpeg", "-threads:v", "1", str(cls.video))
        cls.later = cls.root / "later.wav"
        cls.earlier = cls.root / "earlier.wav"
        cls.bad_rate = cls.root / "bad-rate.wav"
        write_audio(cls.later, 400)
        write_audio(cls.earlier, 1000)
        write_audio(cls.bad_rate, 400, rate=8000)

    def run_tool(self, video, audio, offset, output):
        return subprocess.run([
            sys.executable, str(SCRIPT), "--video", str(video), "--audio", str(audio),
            f"--audio-offset-ms={offset}", "--output", str(output),
        ], text=True, encoding="utf-8", errors="replace", capture_output=True, timeout=40)

    def check_alignment(self, audio, offset, duration, frame_range, sample_range, marker):
        output = self.root / f"aligned-{offset}.mp4"
        process = self.run_tool(self.video, audio, offset, output)
        self.assertEqual(process.returncode, 0, process.stderr)
        report = json.loads(process.stdout)
        self.assertEqual(report["requested_audio_offset_ms"], offset)
        self.assertEqual(report["video_source_frame_range"], frame_range)
        self.assertEqual(report["audio_source_sample_range"], sample_range)
        for key in ("exported_video_duration_s", "exported_audio_duration_s",
                    "exported_container_duration_s"):
            self.assertAlmostEqual(report[key], duration, places=3)

        video = ffmpeg("-i", str(output), "-map", "0:v:0", "-pix_fmt", "gray",
                       "-c:v", "rawvideo", "-threads:v", "1", "-f", "rawvideo", "-")
        frame_bytes = SIZE * SIZE
        self.assertEqual(len(video), report["exported_video_frames"] * frame_bytes)
        first_white = next(frame for frame in range(len(video) // frame_bytes)
                           if video[frame * frame_bytes] > 180)
        picture_marker = first_white / FPS

        pcm = array("h", ffmpeg("-i", str(output), "-map", "0:a:0", "-f", "s16le", "-"))
        if sys.byteorder == "big":
            pcm.byteswap()
        window = RATE // 100
        first_tone = next(sample for sample in range(0, len(pcm), window)
                          if sum(value * value for value in pcm[sample:sample + window])
                          > window * 1500**2)
        sound_marker = first_tone / RATE
        self.assertAlmostEqual(picture_marker, marker, places=3)
        self.assertLessEqual(abs(picture_marker - sound_marker), 0.011)

    def test_positive_offset(self):
        self.check_alignment(self.later, 350, 1.65, [7, 40], [0, 26400], 0.4)

    def test_negative_offset(self):
        self.check_alignment(self.earlier, -250, 1.75, [0, 35], [4000, 32000], 0.75)

    def test_subframe_offset(self):
        self.check_alignment(self.later, 350.125, 1.60, [8, 40], [798, 26398], 0.35)

    def test_no_overlap_and_partial_frame(self):
        output = self.root / "missing.mp4"
        for offset in (2000, -2000, 1990):
            with self.subTest(offset=offset):
                process = self.run_tool(self.video, self.later, offset, output)
                self.assertNotEqual(process.returncode, 0)
                self.assertIn("no complete video frame", process.stderr)
                self.assertFalse(output.exists())

    def test_wrong_audio_format(self):
        output = self.root / "wrong-audio.mp4"
        process = self.run_tool(self.video, self.bad_rate, 0, output)
        self.assertNotEqual(process.returncode, 0)
        self.assertIn("16 kHz mono", process.stderr)
        self.assertFalse(output.exists())

    def test_corrupt_avi(self):
        video = self.root / "corrupt.avi"
        video.write_bytes(b"not an avi")
        output = self.root / "corrupt.mp4"
        process = self.run_tool(video, self.later, 0, output)
        self.assertNotEqual(process.returncode, 0)
        self.assertIn("ffprobe", process.stderr)
        self.assertFalse(output.exists())

    def test_malformed_offsets(self):
        for offset in ("nan", "1e2", "1800000.001"):
            with self.subTest(offset=offset):
                output = self.root / "invalid-offset.mp4"
                process = self.run_tool(self.video, self.later, offset, output)
                self.assertEqual(process.returncode, 2)
                self.assertIn("--audio-offset-ms", process.stderr)
                self.assertFalse(output.exists())

    def test_never_overwrite_output(self):
        output = self.root / "already-there.mp4"
        output.write_bytes(b"existing output")
        process = self.run_tool(self.video, self.later, 0, output)
        self.assertNotEqual(process.returncode, 0)
        self.assertIn("already exists", process.stderr)
        self.assertEqual(output.read_bytes(), b"existing output")


if __name__ == "__main__":
    unittest.main(verbosity=2)
