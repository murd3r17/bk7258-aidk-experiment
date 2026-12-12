#!/usr/bin/env python3
"""H.264 LAN disconnect evidence checks without decoding unrelated clips."""

import errno
from pathlib import Path
import tempfile
import unittest

from verify_h264_board import analyze_step


class DisconnectIdentity(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.plan = {"receiver_log": "abort.log"}

    def analyze(self, device_identity, host_session="aabb1234",
                host_sequence="00000004"):
        transcript = [
            (
                f"[ap] BKH264 LAN step=payload ret={-errno.ECONNRESET} "
                f"close=0 bytes=1024{device_identity}"
            ).encode(),
            f"BKH264 LAN FAIL ret=0 rpc=0 operation={-errno.ECONNRESET}".encode(),
        ]
        (self.root / self.plan["receiver_log"]).write_text(
            f"ABORTED session={host_session} sequence={host_sequence} "
            "bytes=1024 received=64\n",
            encoding="ascii",
        )
        return analyze_step("disconnect", transcript, self.plan, self.root, None)

    def test_matching_identity_verifies_disconnect(self):
        report = self.analyze(" session=aabb1234 sequence=00000004")
        self.assertEqual(report["connection_identity"], "matched")
        self.assertEqual(report["session"], "aabb1234")
        self.assertEqual(report["received_bytes"], 64)

    def test_equal_size_does_not_hide_wrong_host_identity(self):
        for session, sequence in (("bbcc1234", "00000004"), ("aabb1234", "00000005")):
            with self.subTest(session=session, sequence=sequence):
                with self.assertRaisesRegex(ValueError, "session or sequence"):
                    self.analyze(" session=aabb1234 sequence=00000004", session, sequence)

    def test_legacy_device_evidence_is_unverified(self):
        report = self.analyze("")
        self.assertEqual(report["connection_identity"], "unverified")
        self.assertEqual(report["session"], None)
        self.assertEqual(report["receiver_identity"]["session"], "aabb1234")


if __name__ == "__main__":
    unittest.main()
