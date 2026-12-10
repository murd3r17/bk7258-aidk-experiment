import json
from pathlib import Path
import tempfile
import unittest

from summarize_demo import BOOT_CHECKS, IMAGE_SHA, assess, sha256


class EvidenceTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.boot = self.root / "boot" / "acceptance.json"
        self.serial = self.root / "serial" / "serial-demo.json"
        self.media = self.root / "media-demo.json"
        self.boot.parent.mkdir()
        self.serial.parent.mkdir()
        raw = b"simulated evidence"
        raw_meta = {"file": "serial.raw", "bytes": len(raw), "sha256": sha256(raw)}
        for path in (self.boot, self.serial):
            (path.parent / "serial.raw").write_bytes(raw)
        self.record = {"path": "/recordings/video-01020304-00000002.avi",
                       "width": 640, "height": 480, "frames": 45, "bytes": 43210}
        port = {"port": "COM7"}
        checks = {name: {"status": "pass"} for name in BOOT_CHECKS}
        checks["ota_version"]["detail"] = {"version": "0.7.0+1", "counter": 1}
        self.boot_data = {"schema": 1, "origin": "fixture", "raw": raw_meta, "port": port,
                          "image_sha256_operator_supplied": IMAGE_SHA,
                          "acceptance": {"verdict": "pass", "target": "aidk_ai_toy_nuttx",
                                         "checks": checks}}
        self.serial_data = {"schema": 1, "origin": "fixture", "verdict": "pass",
                            "port": port.copy(), "raw": raw_meta, "first_boot": {},
                            "record": self.record.copy(),
                            "check_record": {"path": self.record["path"], "header_frames": 45,
                                             "bytes": 43210, "fnv1a32": "ab987654"}}
        self.media_data = {"schema": 1, "origin": "pc-media", "provenance": "fixture",
                           "verdict": "pass", "check_record_present": True,
                           "record": self.record.copy(),
                           "avi": {"name": self.record["path"].rsplit("/", 1)[-1],
                                   "bytes": 43210, "sha256": "b" * 64, "fnv1a32": "ab987654"},
                           "video": {"width": 640, "height": 480, "codec": "mjpeg",
                                     "decoded_frames": 45}}
        self.write_chain()

    def write_chain(self):
        self.boot.write_text(json.dumps(self.boot_data), encoding="utf-8")
        self.serial_data["first_boot"]["sha256"] = sha256(self.boot.read_bytes())
        self.serial.write_text(json.dumps(self.serial_data), encoding="utf-8")
        self.media_data["serial_sha256"] = sha256(self.serial.read_bytes())
        self.media.write_text(json.dumps(self.media_data), encoding="utf-8")

    def assess(self, fixture=True):
        return assess(self.boot, self.serial, self.media, fixture)

    def test_fixture_tag_and_pass(self):
        result = self.assess()
        self.assertEqual(result["provenance"], "fixture")
        self.assertEqual(result["record"]["frames"], 45)

    def test_fixture_cannot_claim_hardware(self):
        with self.assertRaisesRegex(ValueError, "origin"):
            self.assess(fixture=False)

    def test_raw_file_modified(self):
        (self.serial.parent / "serial.raw").write_bytes(b"wrong")
        with self.assertRaisesRegex(ValueError, "raw serial"):
            self.assess()

    def test_wrong_chain(self):
        self.serial.write_bytes(self.serial.read_bytes() + b" ")
        with self.assertRaisesRegex(ValueError, "serial and media"):
            self.assess()

    def test_file_needs_board_readback(self):
        self.media_data["check_record_present"] = False
        self.write_chain()
        with self.assertRaisesRegex(ValueError, "CheckRecord"):
            self.assess()

    def test_decoded_frame_mismatch(self):
        self.media_data["video"]["decoded_frames"] = 44
        self.write_chain()
        with self.assertRaisesRegex(ValueError, "frame counts"):
            self.assess()

    def test_hardware_requires_image_sha(self):
        self.boot_data["origin"] = self.serial_data["origin"] = "serial"
        self.media_data["provenance"] = "hardware"
        self.boot_data["image_sha256_operator_supplied"] = None
        self.write_chain()
        with self.assertRaisesRegex(ValueError, "image SHA"):
            self.assess(fixture=False)

if __name__ == "__main__":
    unittest.main(verbosity=2)
