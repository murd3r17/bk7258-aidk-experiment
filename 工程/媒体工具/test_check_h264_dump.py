#!/usr/bin/env python3
"""Exercise the CLI with a locally encoded Annex B stream and damaged copies."""

import hashlib
import json
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import unittest


SCRIPT = Path(__file__).with_name("check_h264_dump.py")


class H264DumpTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        scratch = tempfile.TemporaryDirectory(prefix="bk7258-h264-")
        cls.addClassCleanup(scratch.cleanup)
        cls.path = Path(scratch.name) / "视频样本 Annex B.h264"
        cls.fixture = subprocess.run([
            "ffmpeg", "-v", "error", "-nostdin", "-f", "lavfi", "-i",
            "testsrc2=size=160x96:rate=12", "-frames:v", "12",
            "-c:v", "libx264", "-profile:v", "baseline", "-preset", "ultrafast",
            "-x264-params", "repeat-headers=1:keyint=6:min-keyint=6:scenecut=0",
            "-f", "h264", "pipe:1",
        ], check=True, capture_output=True, timeout=30).stdout
        cls.prefixes = list(re.finditer(rb"\x00\x00(?:\x00)?\x01", cls.fixture))

    def run_tool(self, data, frame_flag="--expected-frames", frame_count="12", **overrides):
        self.path.write_bytes(data)
        expectations = {
            "source": "host-fixture", "width": "160", "height": "96",
            "profile": "Constrained Baseline",
        }
        expectations.update(overrides)
        command = [sys.executable, str(SCRIPT), str(self.path), frame_flag, frame_count]
        for option, value in expectations.items():
            command.extend((f"--{option}", value))
        return subprocess.run(command, text=True, encoding="utf-8", errors="replace",
                              capture_output=True, timeout=40)

    def assert_failed(self, process, message):
        self.assertEqual(process.returncode, 1, process.stderr)
        self.assertEqual(process.stdout, "")
        self.assertIn(message, process.stderr)

    def test_reports_decoded_frames_and_required_nal_counts(self):
        result = self.run_tool(self.fixture)
        self.assertEqual(result.returncode, 0, result.stderr)
        report = json.loads(result.stdout)
        self.assertEqual(report["source"], "host-fixture")
        self.assertEqual(report["codec"], "h264")
        self.assertEqual(report["profile"], "Constrained Baseline")
        self.assertEqual((report["width"], report["height"]), (160, 96))
        self.assertEqual(report["decoded_frames"], 12)
        self.assertEqual(report["key_frames"], 2)
        self.assertEqual(report["required_nal_counts"], {"SPS": 2, "PPS": 2, "IDR": 2})
        self.assertEqual(report["sha256"], hashlib.sha256(self.fixture).hexdigest())

    def test_rejects_short_stream_cut_at_nal_boundary_by_exact_count(self):
        result = self.run_tool(self.fixture[:self.prefixes[-1].start()])
        self.assert_failed(result, "expected exactly 12 frames, decoded 11")

    def test_rejects_truncation_inside_final_slice(self):
        last_slice = self.prefixes[-1].end()
        truncated = self.fixture[:last_slice + (len(self.fixture) - last_slice) // 2]
        self.assert_failed(self.run_tool(truncated), "ffprobe reported a decoding error")

    def test_rejects_corrupt_slice_with_valid_nal_header(self):
        payload = self.prefixes[-1].end() + 1
        corrupt = self.fixture[:payload] + b"\xff" * 4 + self.fixture[payload + 4:]
        self.assert_failed(self.run_tool(corrupt), "ffprobe reported a decoding error")

    def test_rejects_stream_starting_without_parameter_sets(self):
        idr = next(start for start in self.prefixes if self.fixture[start.end()] & 0x1F == 5)
        self.assert_failed(self.run_tool(self.fixture[idr.start():]), "SPS and PPS followed by an IDR")

    def test_rejects_empty_nal_and_non_annex_b_prefix(self):
        for data, error in (
            (self.fixture + b"\x00\x00\x01", "empty NAL unit"),
            (b"junk" + self.fixture, "expected an Annex B start code"),
        ):
            with self.subTest(error=error):
                self.assert_failed(self.run_tool(data), error)

    def test_checks_stream_metadata(self):
        for config, error in (
            ({"width": "320"}, "expected dimensions 320x96, found 160x96"),
            ({"profile": "Main"}, "expected profile 'Main', found 'Constrained Baseline'"),
        ):
            with self.subTest(config=config):
                self.assert_failed(self.run_tool(self.fixture, **config), error)

    def test_enforces_minimum_count(self):
        result = self.run_tool(self.fixture, "--min-frames", "10")
        self.assertEqual(result.returncode, 0, result.stderr)
        result = self.run_tool(self.fixture, "--min-frames", "13")
        self.assert_failed(result, "expected at least 13 frames, decoded 12")


if __name__ == "__main__":
    unittest.main()
