#!/usr/bin/env python3
"""Run host-only acceptance cases with the pinned WSL decoders and a synthetic AVI."""

import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest


HERE = Path(__file__).resolve().parent
FIXTURE = HERE / "media-fixtures"
FILENAME = "video-0000002a-00000007.avi"
SHA256 = "eb203fcb05563763cc1d0f6038f3128e9105019c7273d39d37c0d54b0c7a23e6"


class ValidateDemoAviTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.folder = Path(self.tmp.name)
        self.avi = self.folder / FILENAME
        shutil.copyfile(FIXTURE / FILENAME, self.avi)
        self.serial_path = self.folder / "serial-demo.json"
        self.serial = json.loads((FIXTURE / "serial-demo.json").read_text(encoding="utf-8"))
        self.output = self.folder / "result"

    def run_cli(self, *extra, fixture=True, ffmpeg="/usr/local/bin/ffmpeg"):
        self.serial_path.write_text(json.dumps(self.serial), encoding="utf-8")
        command = [
            sys.executable, str(HERE / "validate_demo_avi.py"), "--avi", str(self.avi),
            "--serial-json", str(self.serial_path), "--ffmpeg", ffmpeg,
            "--ffprobe", "/usr/local/bin/ffprobe", "--out-dir", str(self.output),
        ]
        if fixture:
            command.append("--fixture")
        result = subprocess.run([*command, *extra], capture_output=True, text=True, check=False)
        return result, json.loads((self.output / "media-demo.json").read_text(encoding="utf-8"))

    def assert_rejected(self, reason, **kwargs):
        result, report = self.run_cli(**kwargs)
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertEqual(report["verdict"], "fail")
        self.assertIn(reason, report["error"])
        self.assertFalse((self.output / "preview.jpg").exists())

    def without_check(self):
        self.serial["check_record"] = None
        self.serial["check_record_requested"] = False

    def test_c_writer_avi_passes_and_preview_has_hash(self):
        result, report = self.run_cli("--preview")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(report["verdict"], "pass")
        self.assertEqual(report["origin"], "pc-media")
        self.assertEqual(report["provenance"], "fixture")
        self.assertTrue(report["check_record_present"])
        self.assertEqual(report["serial_sha256"], hashlib.sha256(self.serial_path.read_bytes()).hexdigest())
        self.assertEqual(report["avi"]["sha256"], SHA256)
        self.assertEqual(report["avi"]["fnv1a32"], "e8042125")
        self.assertEqual(report["avi"]["bytes"], 81418)
        self.assertEqual(report["video"], {"codec": "mjpeg", "width": 640, "height": 480, "decoded_frames": 40})
        self.assertEqual(report["ffmpeg"]["version"], "6.1.4")
        self.assertEqual(report["ffprobe"]["version"], "6.1.4")
        preview = (self.output / "preview.jpg").read_bytes()
        self.assertTrue(preview.startswith(b"\xff\xd8") and preview.endswith(b"\xff\xd9"))
        self.assertEqual(report["preview"]["sha256"], hashlib.sha256(preview).hexdigest())
        self.assertEqual(hashlib.sha256(self.avi.read_bytes()).hexdigest(), SHA256)

    def test_matching_avi_without_optional_check(self):
        self.without_check()
        result, report = self.run_cli()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertFalse(report["check_record_present"])
        self.assertNotIn("preview", report)

    def test_fixture_rejected_in_live_mode(self):
        self.assert_rejected("origin=serial", fixture=False)

    def test_renamed_avi_rejected(self):
        self.avi = self.avi.rename(self.folder / "video-0000002a-00000008.avi")
        self.assert_rejected("filename must match")

    def test_same_size_tampered_avi_rejected_by_board_hash(self):
        data = bytearray(self.avi.read_bytes())
        data[250] ^= 1
        self.avi.write_bytes(data)
        self.assert_rejected("full-file FNV-1a")

    def test_truncated_avi_rejected_from_actual_size(self):
        self.avi.write_bytes(self.avi.read_bytes()[:-50])
        self.assert_rejected("size disagrees with serial record")

    def test_truncated_avi_with_modified_serial_size_rejected_by_riff_length(self):
        self.without_check()
        data = self.avi.read_bytes()[:-50]
        self.avi.write_bytes(data)
        self.serial["record"]["bytes"] = len(data)
        self.assert_rejected("RIFF length disagrees")

    def test_copied_avi_with_wrong_serial_frame_count_rejected(self):
        self.without_check()
        self.serial["record"]["frames"] = 39
        self.assert_rejected("decoded frame count disagrees")

    def test_last_frame_jpeg_damage_rejected_without_board_hash(self):
        self.without_check()
        data = bytearray(self.avi.read_bytes())
        last_jpeg = data.rindex(b"\xff\xd8")
        jpeg_end = data.index(b"\xff\xd9", last_jpeg) + 2
        data[last_jpeg:jpeg_end] = bytes(jpeg_end - last_jpeg)
        self.avi.write_bytes(data)
        self.assert_rejected("reported decode errors")

    def test_unpinned_decoder_rejected(self):
        self.assert_rejected("binary SHA-256 differs", ffmpeg="/usr/local/bin/ffprobe")


if __name__ == "__main__":
    unittest.main(verbosity=2)
