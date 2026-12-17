import json
from pathlib import Path
import tempfile
import unittest

from heap_windows import analyze


class HeapWindowsTest(unittest.TestCase):
    def capture(self, lines):
        with tempfile.TemporaryDirectory() as d:
            p = Path(d) / "samples.jsonl"
            p.write_text("".join(json.dumps(dict(time=str(i), prior=prior, reply=reply)) + "\n"
                                 for i, (prior, reply) in enumerate(lines)), encoding="utf-8")
            return analyze([p])

    def test_radio_and_heap_order(self):
        def heap(used):
            return f"BKRESOURCE AP heap_total=1000 used={used} free={1000-used} peak=900 largest_free=100\n"

        stop = "BKPROV RADIO event=stop_end result=0\n"
        start = "BKPROV RADIO event=start_end result=0\n"
        result = self.capture([(start, heap(400) + stop), ("", heap(100)),
                               (start, heap(544)), ("", heap(544)),
                               (stop + start, heap(688)), ("", heap(700))])
        self.assertEqual(result["net_bytes"], 300)
        self.assertEqual(result["deltas_with_start"], [444, 144])
        self.assertEqual(result["deltas_without_start"], [-300, 0, 12])
        self.assertEqual([(r["events"], r["delta"]) for r in result["changes"]],
                         [(["stop_end"], -300), (["start_end"], 444),
                          (["stop_end", "start_end"], 144), ([], 12)])

    def test_invalid(self):
        with self.assertRaisesRegex(ValueError, "inconsistent"):
            self.capture([("", "BKRESOURCE AP heap_total=30 used=10 free=21 peak=15 largest_free=20")])


if __name__ == "__main__":
    unittest.main()
