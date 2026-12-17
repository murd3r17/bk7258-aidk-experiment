# SPDX-License-Identifier: Apache-2.0
import unittest
from analyze_p0 import analyze


def event(i, cpu=8122, gen=1, tx=43298):
    return {"command": "apctl status", "time": f"2026-12-15T00:25:3{i}+08:00",
            "reply": f"""AP state=READY(2) error=0 generation={gen} heartbeat={14973+i}
CPU2 state=SCHEDULER_ONLINE(8) error=0 generation={gen} heartbeat={cpu}
RPTUN state=FAULTED(6) error=110 generation={gen} flags=0003ff3f
AP supervisor state=FAULTED(4) reason=SECONDARY_TIMEOUT(5) generation={gen} flags=00000009
RPTUN rx sequence cp/ap={92517+i}/{81972+i}
SMP tx/rx cpu0={tx}/33946 cpu1=33946/43297 coalesced=2/0 fail=0/0
"""}


class TestAnalysis(unittest.TestCase):
    def test_progress_requires_clean_continuous_samples(self):
        def healthy(i):
            e = event(i, cpu=8122+i)
            e["reply"] = (e["reply"].replace("FAULTED(6) error=110", "CONNECTED(4) error=0")
                          .replace("FAULTED(4) reason=SECONDARY_TIMEOUT(5)", "HEALTHY(2) reason=NONE(0)")
                          + "Supervisor faults/recoveries/consecutive=0/0/0 injection=NONE(0)\n")
            return e
        self.assertEqual(analyze([healthy(1), healthy(2)])["finding"],
                         "heartbeats_and_rptun_advancing_during_capture")
        for a, b in [("8124", "8123"), ("92519", "92518"), ("0/0/0 ", "1/0/0 ")]:
            e = healthy(2)
            e["reply"] = e["reply"].replace(a, b)
            self.assertEqual(analyze([healthy(1), e])["finding"], "inconclusive")
        e = dict(healthy(2), prior="AP HEALTH RETRY")
        self.assertEqual(analyze([healthy(1), e])["finding"], "inconclusive")

    def test_board_pattern(self):
        result = analyze([event(1), event(2)])
        self.assertEqual(result["finding"], "cpu2_stalled_secondary_timeout")
        self.assertTrue(result["fixed_tx0_rx1_gap"])

    def test_gap_is_independent(self):
        self.assertFalse(analyze([event(1), event(2, tx=43299)])["fixed_tx0_rx1_gap"])

    def test_insufficient_or_mixed_samples(self):
        for second in [event(0), event(1), event(2, gen=2), event(2, cpu=8123)]:
            self.assertEqual(analyze([event(1), second])["finding"], "inconclusive")

    def test_interleaved_log(self):
        bad = event(2)
        bad["reply"] = bad["reply"].replace("8122", "81[INFO] interrupted")
        result = analyze([event(1), bad])
        self.assertEqual(result["incomplete"], 1)
        self.assertEqual(result["finding"], "inconclusive")

    def test_different_fault(self):
        other = event(2)
        other["reply"] = other["reply"].replace("SECONDARY_TIMEOUT", "TRANSPORT_TIMEOUT")
        self.assertEqual(analyze([event(1), other])["finding"], "inconclusive")
