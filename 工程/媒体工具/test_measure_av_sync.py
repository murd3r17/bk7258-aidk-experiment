#!/usr/bin/env python3
"""Exercise the measurement CLI with synthetic timestamp pairs only."""

import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest


SCRIPT = Path(__file__).with_name("measure_av_sync.py")
FIXTURE = b"\xef\xbb\xbfvideo_ms,audio_ms\r\n750,400\r\n3750,3396.250\r\n6750,6392\r\n"


class MeasureAVSyncTest(unittest.TestCase):
    def setUp(self):
        scratch = tempfile.TemporaryDirectory(prefix="bk7258-av-sync-")
        self.addCleanup(scratch.cleanup)
        self.csv = Path(scratch.name) / "音画标记 fixture.csv"

    def run_tool(self, data=FIXTURE, *options, source="host-fixture"):
        self.csv.write_bytes(data)
        source_args = ("--source", source) if source is not None else ()
        return subprocess.run(
            [sys.executable, str(SCRIPT), str(self.csv), *source_args, *options],
            capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=15,
        )

    def assert_input_failure(self, result, diagnostic):
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertEqual(result.stdout, "")
        self.assertIn(diagnostic, result.stderr)

    def test_reports_first_offset_residuals_and_drift(self):
        result = self.run_tool()
        self.assertEqual(result.returncode, 0, result.stderr)
        report = json.loads(result.stdout)
        self.assertEqual(report["source"], "host-fixture")
        self.assertEqual(report["events_sha256"], hashlib.sha256(FIXTURE).hexdigest())
        self.assertEqual(report["event_count"], 3)
        self.assertEqual(report["initial_audio_offset_ms"], 350)
        self.assertEqual(report["video_event_span_ms"], 6000)
        self.assertEqual(report["audio_event_span_ms"], 5992)
        self.assertEqual(report["drift_ms"], 8)
        self.assertAlmostEqual(report["drift_ms_per_video_second"], 8 / 6)
        self.assertEqual([row["residual_ms"] for row in report["events"]], [0, 3.75, 8])
        self.assertEqual([row["offset_ms"] for row in report["events"]], [350, 353.75, 358])
        self.assertEqual(report["checks"], {})
        self.assertIsNone(report["thresholds_passed"])

    def test_preserves_negative_offset_and_drift(self):
        result = self.run_tool(b"video_ms,audio_ms\n0,250\n2000,2260\n")
        self.assertEqual(result.returncode, 0, result.stderr)
        report = json.loads(result.stdout)
        self.assertEqual(report["initial_audio_offset_ms"], -250)
        self.assertEqual(report["drift_ms"], -10)
        self.assertEqual(report["drift_ms_per_video_second"], -5)
        self.assertEqual(report["max_abs_offset_ms"], 260)
        self.assertEqual(report["max_abs_residual_ms"], 10)

    def test_supplied_limits_are_inclusive(self):
        result = self.run_tool(FIXTURE, "--max-offset-ms", "358", "--max-residual-ms", "8",
                               "--max-drift-ms", "8")
        self.assertEqual(result.returncode, 0, result.stderr)
        report = json.loads(result.stdout)
        self.assertTrue(report["thresholds_passed"])
        self.assertEqual(set(report["checks"]), {"max_abs_offset_ms", "max_abs_residual_ms", "abs_drift_ms"})

    def test_middle_excursion_fails_residual_even_if_endpoints_match(self):
        fixture = b"video_ms,audio_ms\n400,50\n1400,1000\n2400,2050\n"
        result = self.run_tool(fixture, "--max-offset-ms", "500", "--max-residual-ms", "49.999",
                               "--max-drift-ms", "0")
        self.assertEqual(result.returncode, 3, result.stderr)
        report = json.loads(result.stdout)
        self.assertFalse(report["thresholds_passed"])
        self.assertTrue(report["checks"]["abs_drift_ms"]["passed"])
        self.assertFalse(report["checks"]["max_abs_residual_ms"]["passed"])
        self.assertEqual(report["checks"]["max_abs_residual_ms"]["actual_ms"], 50)

    def test_rejects_invalid_cli_arguments(self):
        result = self.run_tool(source=None)
        self.assertEqual(result.returncode, 2)
        self.assertIn("--source", result.stderr)
        for option, value in (("--max-drift-ms", "-1"), ("--max-offset-ms", "NaN"),
                              ("--max-residual-ms", "1.0001"), ("--video-duration-ms", "0")):
            with self.subTest(option=option):
                result = self.run_tool(FIXTURE, option, value)
                self.assertEqual(result.returncode, 2)
                self.assertIn(option, result.stderr)

    def test_checks_each_optional_stream_duration(self):
        result = self.run_tool(FIXTURE, "--video-duration-ms", "6750.001", "--audio-duration-ms", "6500")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(json.loads(result.stdout)["audio_duration_ms"], 6500)
        for stream, duration in (("video", "6750"), ("audio", "6391.999")):
            with self.subTest(stream=stream):
                result = self.run_tool(FIXTURE, f"--{stream}-duration-ms", duration)
                self.assert_input_failure(result, f"line 4, {stream}_ms: timestamp must be before stream duration")

    def test_requires_strict_order_in_both_columns(self):
        for data, column in ((b"0,0\n0,1\n", "video_ms"), (b"0,2\n1,1\n", "audio_ms"),
                             (b"1,1\n0,2\n", "video_ms"), (b"0,1\n1,1\n", "audio_ms")):
            with self.subTest(data=data):
                result = self.run_tool(b"video_ms,audio_ms\n" + data)
                self.assert_input_failure(result, f"line 3, {column}: timestamps must be strictly increasing")

    def test_rejects_bad_csv_structure_and_encoding(self):
        for data, diagnostic in ((b"audio_ms,video_ms\n1,1\n2,2\n", "expected the header"),
                                 (b"video_ms,audio_ms\n1,1\n", "at least two event pairs"),
                                 (b"video_ms,audio_ms\n1,1,1\n", "line 2: expected two timestamps"),
                                 (b"video_ms,audio_ms\n\n1,1\n2,2\n", "line 2: expected two timestamps"),
                                 (b"video_ms,audio_ms\n\"1,1\n", "unexpected end of data"),
                                 (b"video_ms,audio_ms\n\xff", "can't decode byte")):
            with self.subTest(data=data):
                self.assert_input_failure(self.run_tool(data), diagnostic)

    def test_rejects_invalid_fields_and_enforces_absolute_bound(self):
        for value in (b"-1", b"+1", b"1e2", b"Inf", b"1.0001", b"", b" 1"):
            with self.subTest(value=value):
                result = self.run_tool(b"video_ms,audio_ms\n0,0\n" + value + b",1\n")
                self.assert_input_failure(result, "line 3, video_ms: expected nonnegative milliseconds")
        result = self.run_tool(b"video_ms,audio_ms\n0,0\n1800000.001,1\n")
        self.assert_input_failure(result, "milliseconds must be at most 1800000")
        result = self.run_tool(b"video_ms,audio_ms\n0,0\n1800000,1800000\n")
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_limits_csv_size_and_event_count(self):
        self.assert_input_failure(self.run_tool(b"0" * 262145), "at most 262144 bytes")
        rows = "".join(f"{n},{n}\n" for n in range(10001))
        fixture = ("video_ms,audio_ms\n" + rows).encode("ascii")
        self.assert_input_failure(self.run_tool(fixture), "at most 10000 event pairs")


if __name__ == "__main__":
    unittest.main()
