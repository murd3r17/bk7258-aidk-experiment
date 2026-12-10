"""Synthetic transcript checks for check_pcm_log.py."""

import io
import tempfile
import unittest
from pathlib import Path

from check_pcm_log import EvidenceError, read_log, validate_log


SOURCE = "BKCAPTURE source=development-startup no-cloud\n"
FINAL = "BKCAPTURE validation result=0\n"


def session_log(session, read_sizes, summary=False):
    prefix = f"BKCAPTURE session={session}"
    lines = [f"{prefix} phase=open-enter\n"]
    samples = 0
    for index, size in enumerate(read_sizes):
        lines.append(f"[00:00:02.000] {prefix} frame={index} sample={samples} "
                     f"bytes={size} peak=100 dc=-5 clipped_permyriad=0 result=0\n")
        samples += size // 2
    if summary:
        lines.append(f"{prefix} summary rate=16000 channels=1 bits=16 "
                     f"reads={len(read_sizes)} samples={samples} elapsed_ms=220 "
                     "peak=100 dc=-5 clipped_samples=0\n")
    lines.extend([
        f"{prefix} phase=abort-enter bytes={samples * 2} result=0\n",
        f"{prefix} phase=abort-return result=0\n",
        f"{prefix} phase=close-return result=0\n",
        f"{prefix} bytes={samples * 2} result=0 abort=0 close=0 cleanup=0 no-cloud\n",
    ])
    return "".join(lines)


class PcmLogTests(unittest.TestCase):
    def test_legacy_counts_actual_samples(self):
        log = SOURCE + session_log(0, [640] * 9 + [320]) + session_log(1, [640] * 10) + FINAL
        result = validate_log(io.StringIO(log))
        self.assertEqual(result["format"], "legacy")
        self.assertIsNone(result["target_3200_samples_met"])
        self.assertEqual([entry["samples"] for entry in result["sessions"]], [3040, 3200])

    def test_summary_variable_reads_and_target(self):
        for tail, reaches_target in [(256, True), (254, False)]:
            with self.subTest(tail=tail), tempfile.TemporaryDirectory() as directory:
                log = SOURCE + session_log(0, [512] * 12 + [tail], True)
                log += session_log(1, [640] * 10, True) + FINAL
                path = Path(directory) / "uart.raw"
                path.write_bytes(log.replace("\n", "\r\n").encode("utf-16"))
                report = read_log(path)
                self.assertEqual(report["sessions"][0]["reads"], 13)
                self.assertEqual(report["target_3200_samples_met"], reaches_target)

    def test_bad_lengths_indices_and_summary(self):
        log = SOURCE + session_log(0, [640] * 10, True) + session_log(1, [640] * 10, True) + FINAL
        for old, new, message in [
            ("sample=320", "sample=321", "expected sample index"),
            ("bytes=640 peak", "bytes=639 peak", "invalid S16"),
            ("samples=3200 elapsed", "samples=3199 elapsed", "counts disagree"),
        ]:
            with self.subTest(old=old), self.assertRaisesRegex(EvidenceError, message):
                validate_log(io.StringIO(log.replace(old, new, 1)))

    def test_cleanup_failure_and_truncated_final(self):
        log = SOURCE + session_log(0, [640] * 10) + session_log(1, [640] * 10) + FINAL
        for broken, message in [
            (log.replace("cleanup=0", "cleanup=-5", 1), "cleanup reported a failure"),
            (log.removesuffix(FINAL), "expecting validation"),
            (log.rstrip("\n"), "incomplete PCM line"),
        ]:
            with self.subTest(message=message), self.assertRaisesRegex(EvidenceError, message):
                validate_log(io.StringIO(broken))

    def test_initial_nsh_banner_can_follow_ap_capture(self):
        first = "u_bootloader enter\n" + SOURCE + session_log(0, [640] * 10, True)
        banner = "NuttShell (NSH)\n"
        second = session_log(1, [640] * 10, True) + FINAL
        self.assertTrue(validate_log(io.StringIO(first + banner + second))["target_3200_samples_met"])
        with self.assertRaisesRegex(EvidenceError, "boot boundary"):
            validate_log(io.StringIO(first + banner + banner + second))
        with self.assertRaisesRegex(EvidenceError, "boot boundary"):
            validate_log(io.StringIO(first + "u_bootloader enter\n" + second))

    def test_reboots_duplicates_and_mixed_formats(self):
        log = SOURCE + session_log(0, [640] * 10)
        second = session_log(1, [640] * 10) + FINAL
        for tail, message in [
            ("NuttShell (NSH) NuttX-12.0.0\n" + second, "boot boundary"),
            (SOURCE + second, "expected session 1 open"),
            (session_log(1, [640] * 10, True) + FINAL, "only one session"),
        ]:
            with self.subTest(message=message), self.assertRaisesRegex(EvidenceError, message):
                validate_log(io.StringIO(log + tail))


if __name__ == "__main__":
    unittest.main()
