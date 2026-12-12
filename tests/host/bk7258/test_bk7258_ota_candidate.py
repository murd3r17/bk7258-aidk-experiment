# SPDX-License-Identifier: Apache-2.0
"""Exercise exact raw-image admission separately from public crypto verification."""

import hashlib
import json
import struct
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "tools/bk7258"))
from _lib import build, image, package, product, trust  # noqa: E402


def digest(data):
    return hashlib.sha256(data).hexdigest()


def fixture_image(payload):
    header = bytearray(trust.MCUBOOT_HEADER_SIZE)
    struct.pack_into("<IIHHI", header, 0, 0x96F3B83D, 0, len(header), 0, len(payload))
    return image.crc_encode(
        bytes(header) + payload + struct.pack("<HH", 0x6907, 4), 32, 34
    )


class CandidateTest(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        root = Path(temporary.name)
        self.manifest = root / "build-manifest.json"
        self.package = root / "candidate.bkpack"
        self.package.write_bytes(b"package fixture")
        self.payloads = {"cp": b"frozen cp", "ap": b"frozen ap"}
        self.security = {
            "mcuboot_public_fingerprint": "c" * 64,
            "images": [
                {"version": "1.2.3+4", "security_counter": 4}
                for _ in self.payloads
            ],
        }
        self.target = {"board_family": "bk7258", "physical_board": "aidk_ai_toy"}
        self.layout = {
            "identity": "fixture", "sha256": "d" * 64,
            "crc_data_size": 32, "crc_total_size": 34,
            "partitions": [
                {"artifact": role, "type": "code"} for role in self.payloads
            ],
        }
        self.build = {
            "format": build.BUILD_MANIFEST_FORMAT,
            "boot": "mcuboot",
            "layout": self.layout,
            "target": self.target,
            "rollback_floor": 1,
            "trust": {"mcuboot_public_fingerprint": "c" * 64},
            "provenance": {
                "source_commit": "a" * 40, "dirty": False, "input_count": 1,
                "input_tree_sha256": "b" * 64,
                "scope": ["app/bk7258"], "product": None,
                "profiles": {"cp": "configs/cp", "ap": "configs/ap"},
                "dependencies": {
                    name: {"source_commit": "a" * 40, "dirty": False,
                           "input_tree_sha256": "e" * 64, "input_count": 0}
                    for name in ("nuttx", "apps")
                },
            },
            "inputs": {
                role: {"kind": "raw-build", "size": len(payload), "sha256": digest(payload)}
                for role, payload in self.payloads.items()
            },
        }

    def verify(self, pin=None, version="1.2.3+4"):
        data = json.dumps(self.build).encode()
        self.manifest.write_bytes(data)
        members = {role: fixture_image(payload) for role, payload in self.payloads.items()}
        members[package.OTA_CATALOG] = b"fixture catalog"
        members[package.OTA_SIGNATURE] = b"fixture signature"
        document = {
            "target": self.target, "layout": self.layout, "security": self.security,
            "images": [{"artifact": role, "member": role} for role in self.payloads],
        }
        report = {
            "physical_board": "aidk_ai_toy", "layout": "fixture",
            "security": "signed-ota", "sha256": digest(self.package.read_bytes()),
        }
        with (
            patch.object(product, "_package_target_layout", return_value=(document, members, report)),
            patch.object(trust, "verify_signed_material") as public_verification,
        ):
            result = product.verify_ota_candidate(
                self.package, self.manifest, pin or digest(data), version,
                official_imgtool=Path("imgtool"), openssl=Path("openssl"),
            )
            public_verification.assert_called_once()
        return result

    def test_accepts_each_exact_raw_payload(self):
        result = self.verify()
        self.assertEqual(result["source_commit"], "a" * 40)
        self.assertEqual(result["target"], "inactive")
        self.assertEqual(result["raw_sha256"], {
            role: digest(payload) for role, payload in self.payloads.items()
        })

    def test_same_size_and_version_do_not_hide_the_wrong_ap(self):
        self.payloads["ap"] = b"anotherAP"
        with self.assertRaisesRegex(product.ProductError, "signed ap payload differs"):
            self.verify()

    def test_rejects_wrong_pin_signer_and_version(self):
        with self.assertRaisesRegex(product.ProductError, "pinned SHA-256"):
            self.verify(pin="0" * 64)
        with self.assertRaisesRegex(product.ProductError, "version or security counter"):
            self.verify(version="1.2.3+5")
        self.security["mcuboot_public_fingerprint"] = "0" * 64
        with self.assertRaisesRegex(product.ProductError, "signer differs"):
            self.verify()


if __name__ == "__main__":
    unittest.main()
