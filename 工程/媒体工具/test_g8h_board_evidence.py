#!/usr/bin/env python3
"""G8-H pin and independent send/receive evidence tests."""

import errno
import hashlib
import json
import shutil
from pathlib import Path
import subprocess
import sys
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import patch

from verify_h264_board import (
    END_SCOPE, FIELDS, HEAP_SCOPE, analyze_step, audit, confirmed_status_brackets,
    expected_build, fnv1a, strict_decode,
)


def status_reply(tag, generation=3, slot="B", version="0.7.0+6", counter=6,
                 state="confirmed", trial=0):
    inactive = "A" if slot == "B" else "B"
    return (
        f"bkota-status-begin request={tag} generation={generation}\n"
        f"active={slot} inactive={inactive} cp=0x00352000+0x00132000 ap=0x00484000+0x0020f000\n"
        f"pair={state} version={version} counter={counter}\n"
        f"trial state={trial} slot={int(slot == 'B')} version={version} counter={counter}"
        " generation=0 sample=0 elapsed=0 stable=0 confirm=0 worker=0/0 error=0\n"
        f"bkota-status-end request={tag} generation={generation}\n"
    ).encode()


STATUS_TAGS = ("42a6f807b40c00e1", "b3edc449a52f0837")


def meminfo(token):
    rows = [f"BKVISION MEMINFO snapshot={token} unit=bytes".encode(), HEAP_SCOPE]
    for name, fields in FIELDS.items():
        values = " ".join(f"{field}={100 if field in ('total', 'stack') else 0}"
                          for field in fields)
        rows.append(f"{name} {values}".encode())
    return b"\n".join([*rows, END_SCOPE, b""])


class EvidenceTests(unittest.TestCase):
    def test_pinned_status_brackets_full_trial_idle_receipts(self):
        before, after = (status_reply(tag) for tag in STATUS_TAGS)
        media = b"".join(meminfo(token) for token in range(1, 7))
        result = confirmed_status_brackets(before + media + after, "0.7.0+6", "B", 6)
        self.assertEqual(result, {"active_slot": "B", "security_counter": 6,
                                  "ap_generation": 3, "request_before": STATUS_TAGS[0],
                                  "request_after": STATUS_TAGS[1]})
        prior_confirm = status_reply(STATUS_TAGS[0], trial=4)
        recent_confirm = status_reply(STATUS_TAGS[1], trial=4)
        self.assertEqual(confirmed_status_brackets(
            prior_confirm + media + recent_confirm, "0.7.0+6", "B", 6), result)

    def test_pinned_status_rejects_wrong_or_unscoped_evidence(self):
        before, after = (status_reply(tag) for tag in STATUS_TAGS)
        media = b"".join(meminfo(token) for token in range(1, 7))
        aged_version = b"archived update version=0.7.0+6\n"
        cases = {
            "unscoped version": (aged_version + media + aged_version, "two complete"),
            "old pair with target in unrelated log": (
                aged_version + status_reply(STATUS_TAGS[0], version="0.7.0+5") + media + after,
                "active confirmed pair"),
            "wrong slot": (status_reply(STATUS_TAGS[0], slot="A") + media + after, "active slot"),
            "wrong counter": (before + media + status_reply(STATUS_TAGS[1], counter=5),
                              "version or counter"),
            "trial active": (before + media + status_reply(STATUS_TAGS[1], trial=1),
                             "trial is still active"),
            "unconfirmed pair": (before + media + status_reply(STATUS_TAGS[1], state="pending"),
                                 "active confirmed pair"),
            "new AP generation": (before + media + status_reply(STATUS_TAGS[1], generation=4),
                                  "same AP generation"),
            "reused request": (before + media + before, "distinct requests"),
            "no matching end": (before + media + after.replace(
                b"end request=" + STATUS_TAGS[1].encode(), b"end request=0123456789abcdef"),
                                "does not match"),
            "end before last snapshot": (before + after + media, "must enclose"),
            "duplicate pair": (before + media + after.replace(b"trial state=",
                b"pair=confirmed version=0.7.0+6 counter=6\ntrial state="), "duplicate"),
        }
        for name, (blob, message) in cases.items():
            with self.subTest(case=name), self.assertRaisesRegex(ValueError, message):
                confirmed_status_brackets(blob, "0.7.0+6", "B", 6)

    def test_pinned_audit_rejects_archived_version_with_wrong_active_pair(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            commit, cp, ap = "1" * 40, "2" * 64, "3" * 64
            manifest = json.dumps({
                "format": "bk7258.build-manifest/3", "boot": "mcuboot",
                "provenance": {"source_commit": commit},
                "inputs": {"cp": {"sha256": cp}, "ap": {"sha256": ap}},
                "elfs": {"cp": {"sha256": "4" * 64}, "ap": {"sha256": "5" * 64}},
            }).encode()
            (root / "build-manifest.json").write_bytes(manifest)
            pair, serial, plan = (root / name for name in ("pair.json", "serial.log", "plan.json"))
            pair.write_text(json.dumps({
                "official_manifest": "build-manifest.json", "build_commit": commit,
                "requested_version": "0.7.0+6", "cp_raw_sha256": cp, "ap_raw_sha256": ap,
            }))
            serial.write_bytes(b"archived status version=0.7.0+6\n"
                               + status_reply(STATUS_TAGS[0], version="0.7.0+5")
                               + b"".join(meminfo(token) for token in range(1, 7))
                               + status_reply(STATUS_TAGS[1]))
            plan.write_text(json.dumps(dict.fromkeys(
                ("ram", "lan", "no_listener", "disconnect", "retry"), {})))
            args = SimpleNamespace(source="board", plan=plan, serial=serial, pair=pair,
                                   device_version="0.7.0+6", cp_sha256=cp, ap_sha256=ap,
                                   build_commit=commit, active_slot="B", security_counter=6,
                                   manifest_sha256=hashlib.sha256(manifest).hexdigest())
            with self.assertRaisesRegex(ValueError, "active confirmed pair"):
                audit(args)

    @unittest.skipUnless(shutil.which("ffmpeg") and shutil.which("ffprobe"),
                         "requires FFmpeg and FFprobe")
    def test_one_command_preserves_all_five_host_fixture_stages(self):
        command = ["ffmpeg", "-nostdin", "-v", "error", "-f", "lavfi",
                   "-i", "color=black:size=640x480:rate=5", "-frames:v", "3",
                   "-c:v", "libx264", "-threads", "1", "-preset", "ultrafast",
                   "-profile:v", "baseline", "-f", "h264", "pipe:1"]
        payload = subprocess.run(command, capture_output=True, check=True, timeout=30).stdout
        digest = hashlib.sha256(payload).hexdigest()
        fingerprint = f"{fnv1a(payload):08x}"
        size = len(payload)

        def ram(session):
            return "\n".join([
                f"BKH264 BEGIN id={session} bytes={size} frames=3 fnv1a={fingerprint}",
                *(f"BKH264 DATA id={session} offset={offset} hex={payload[offset:offset+32].hex()}"
                  for offset in range(0, size, 32)),
                f"BKH264 END id={session} bytes={size} fnv1a={fingerprint}", "",
            ]).encode()

        def failure(phase, code, identity):
            return (f"[ap] BKH264 LAN step={phase} ret={code} close=0 bytes={size} {identity}\n"
                    f"BKH264 LAN FAIL ret=0 rpc=0 operation={code}\n").encode()

        stages = [
            ram("aaaa0011"),
            (f"[ap] BKH264 LAN step=ack ret=0 close=0 bytes={size} "
             "session=aaaa0022 sequence=00000001\n"
             f"BKH264 LAN ACK session=aaaa0022 sequence=00000001 bytes={size} "
             f"picture_buffers=3 fnv1a={fingerprint}\n").encode(),
            failure("connect", -errno.ECONNREFUSED, "session=aaaa0033 sequence=00000002"),
            failure("payload", -errno.ECONNRESET, "session=aaaa0044 sequence=00000003"),
            ram("aaaa0055"),
        ]
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / "capture.h264").write_bytes(payload)
            (root / "ack.log").write_text(
                f"RECEIVED session=aaaa0022 sequence=00000001 bytes={size} "
                f"picture_buffers=3 sha256={digest}\n", encoding="ascii")
            (root / "abort.log").write_text(
                f"ABORTED session=aaaa0044 sequence=00000003 bytes={size} received=64\n",
                encoding="ascii")
            (root / "serial.log").write_bytes(
                b"".join(meminfo(i) + stage for i, stage in enumerate(stages, 1)) + meminfo(6))
            (root / "plan.json").write_text(json.dumps({
                "ram": {}, "lan": {"lan_file": "capture.h264", "receiver_log": "ack.log"},
                "no_listener": {"listener_closed": True},
                "disconnect": {"receiver_log": "abort.log"}, "retry": {"mode": "ram"},
            }), encoding="ascii")
            out = root / "evidence"
            script = Path(__file__).with_name("verify_h264_board.py")
            tested = subprocess.run(
                [sys.executable, "-B", str(script), "--source", "host-fixture",
                 "--plan", str(root / "plan.json"), "--serial", str(root / "serial.log"),
                 "--device-version", "fixture", "--cp-sha256", "1" * 64,
                 "--ap-sha256", "2" * 64, "--profile", "Constrained Baseline",
                 "--output-dir", str(out)],
                capture_output=True, check=False, timeout=45)
            self.assertEqual(tested.returncode, 0, tested.stdout.decode())
            result = json.loads(tested.stdout)
            self.assertEqual(result["source"], "host-fixture")
            self.assertTrue(result["passed"])
            self.assertEqual([step["status"] for step in result["steps"]], ["pass"] * 5)
            self.assertTrue(result["steps"][1]["ack"])
            self.assertEqual(result["steps"][3]["received_bytes"], 64)
            self.assertEqual(result["steps"][4]["decoded_frames"], 3)
            self.assertEqual((out / "ram.serial.h264").read_bytes(), payload)
            self.assertEqual((out / "disconnect.receiver.log").read_bytes(),
                             (root / "abort.log").read_bytes())
            self.assertEqual(len(json.loads((out / "meminfo.json").read_bytes())), 6)
            for entry in (out / "SHA256SUMS").read_text().splitlines():
                verified, file_name = entry.split("  ", 1)
                self.assertEqual(hashlib.sha256((out / file_name).read_bytes()).hexdigest(), verified)


    def test_exact_independent_build_pin(self):
        args = SimpleNamespace(build_commit="1" * 40, manifest_sha256="2" * 64)
        self.assertEqual(expected_build(args, "2" * 64), "1" * 40)
        with self.assertRaisesRegex(ValueError, "differs"):
            expected_build(args, "3" * 64)
        args.build_commit = "1111111"
        with self.assertRaisesRegex(ValueError, "full commit"):
            expected_build(args, "2" * 64)

    def test_ap_send_receipt_binds_receiver_and_media(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            evidence = root / "evidence"
            evidence.mkdir()
            payload = b"test fixture"
            sha = hashlib.sha256(payload).hexdigest()
            (root / "capture.h264").write_bytes(payload)
            receiver = (
                "RECEIVED session=aa001100 sequence=00000005 bytes=12 "
                f"picture_buffers=3 sha256={sha}\n"
            )
            (root / "receiver.log").write_text(receiver, encoding="ascii")
            ack = (
                "BKH264 LAN ACK session=aa001100 sequence=00000005 bytes=12 "
                f"picture_buffers=3 fnv1a={fnv1a(payload):08x}"
            ).encode()
            sender = (b"[ap] BKH264 LAN step=ack ret=0 close=0 bytes=12 "
                      b"session=aa001100 sequence=00000005")
            args = SimpleNamespace(build_commit="1" * 40, output_dir=evidence)
            plan = {"receiver_log": "receiver.log", "lan_file": "capture.h264"}
            with patch("verify_h264_board.strict_decode", return_value={"strict_decode": True}):
                result = analyze_step("lan", [ack, sender], plan, root, args)
                args.output_dir = None
                with self.assertRaisesRegex(ValueError, "AP send receipt differs"):
                    analyze_step("lan", [ack, sender[:-1] + b"6"], plan, root, args)
                with self.assertRaisesRegex(ValueError, "AP LAN success stage"):
                    analyze_step("lan", [ack], plan, root, args)
            self.assertEqual(result["receiver_sha256"], sha)
            self.assertEqual(result["sender_fnv1a"], f"{fnv1a(payload):08x}")
            self.assertEqual((evidence / "lan.h264").read_bytes(), payload)
            self.assertEqual((evidence / "lan.receiver.log").read_text(), receiver)

    @unittest.skipUnless(shutil.which("ffmpeg") and shutil.which("ffprobe"),
                         "requires FFmpeg and FFprobe")
    def test_real_decode_archives_three_host_generated_frames(self):
        command = ["ffmpeg", "-nostdin", "-v", "error", "-f", "lavfi",
                   "-i", "color=black:size=640x480:rate=5", "-frames:v", "3",
                   "-c:v", "libx264", "-threads", "1", "-preset", "ultrafast",
                   "-profile:v", "baseline", "-f", "h264", "pipe:1"]
        encoded = subprocess.run(command, capture_output=True, check=True, timeout=30)
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            args = SimpleNamespace(ffmpeg="ffmpeg", ffprobe="ffprobe",
                                   profile="Constrained Baseline", output_dir=root)
            report = strict_decode(encoded.stdout, args, 3, "lan")
            self.assertEqual(report["resolution"], [640, 480])
            self.assertEqual(report["decoded_frames"], 3)
            self.assertGreaterEqual(min(report[k] for k in ("SPS", "PPS", "IDR")), 1)
            self.assertEqual(json.loads((root / "lan.ffmpeg.json").read_bytes())["exit"], 0)
            self.assertEqual(len(json.loads((root / "lan.ffprobe.json").read_bytes())["frames"]), 3)

    def test_cli_failure_keeps_parseable_result_and_original_inputs(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / "plan.json").write_text(
                '{"ram":{},"lan":{},"no_listener":{},"disconnect":{},"retry":{"mode":"ram"}}',
                encoding="ascii")
            serial = b"deliberately incomplete host fixture\n"
            (root / "serial.log").write_bytes(serial)
            out = root / "evidence"
            script = Path(__file__).with_name("verify_h264_board.py")
            command = [sys.executable, "-B", str(script),
                       "--plan", str(root / "plan.json"), "--serial", str(root / "serial.log"),
                       "--source", "host-fixture", "--device-version", "fixture",
                       "--cp-sha256", "1" * 64, "--ap-sha256", "2" * 64,
                       "--profile", "Main", "--output-dir", str(out)]
            tested = subprocess.run(command, capture_output=True, check=False)
            self.assertEqual(tested.returncode, 1, tested.stderr)
            self.assertEqual(json.loads(tested.stdout)["source"], "host-fixture")
            self.assertFalse(json.loads((out / "result.json").read_bytes())["passed"])
            self.assertEqual((out / "serial.log").read_bytes(), serial)
            sums = (out / "SHA256SUMS").read_text(encoding="ascii").splitlines()
            self.assertIn(f"{hashlib.sha256(serial).hexdigest()}  serial.log", sums)
            collision = subprocess.run(command, capture_output=True, check=False)
            self.assertEqual(collision.returncode, 2)
            self.assertEqual((out / "serial.log").read_bytes(), serial)


if __name__ == "__main__":
    unittest.main()
