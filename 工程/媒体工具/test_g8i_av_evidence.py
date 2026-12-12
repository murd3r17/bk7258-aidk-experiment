"""Connect the D-G3-av calibration report to the original paged evidence."""

from pathlib import Path
import tempfile
import unittest

from analyze_record_av_board import sequence_stats, verify_serial_trace
from decode_bkvf import HEADER, MARK, decode
from extract_bkvf_serial import PAGE, fnv1a


class AVEvidence(unittest.TestCase):
    def test_bkvf_board_pages_match_every_byte(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "trace.log"
            blob = HEADER.pack(b"BKVF", 1, MARK.size, 0x11, 0x22, 512, 5000, 512, 0)
            blob += b"".join(MARK.pack(i * 10000, i, 1) for i in range(512))
            lines = [
                f"BKVF BEGIN session=00000011 sequence=00000022 bytes={len(blob)}",
                *(f"BKVF CHUNK offset={i} data={blob[i:i + PAGE].hex()}"
                  for i in range(0, len(blob), PAGE)),
                f"BKVF END bytes={len(blob)} fnv1a={fnv1a(blob):08x}",
            ]
            self.assertEqual(len(blob), 8224)
            path.write_text("\n".join(lines), encoding="ascii")
            self.assertEqual(len(verify_serial_trace(path, blob, decode(blob))), 64)
            modified = blob[:-8] + (999).to_bytes(4, "little") + blob[-4:]
            with self.assertRaisesRegex(ValueError, "differs"):
                verify_serial_trace(path, modified, decode(modified))
            path.write_text("\n".join(lines[:-2] + lines[-1:]), encoding="ascii")
            with self.assertRaisesRegex(ValueError, "size or checksum"):
                verify_serial_trace(path, blob, decode(blob))

    def test_capture_sequences_do_not_estimate_hardware_drops(self):
        trace = {"records": [{"sequence": i} for i in (2**32 - 1, 0, 3, 3, 2)],
                 "omitted": 4}
        self.assertEqual(sequence_stats(trace), {"observed_marks": 5, "omitted_marks": 4,
                                               "missing": 2, "repeats": 1, "backwards": 1,
                                               "hardware_drops": None})


if __name__ == "__main__":
    unittest.main()
