"""Exercise the completed trace and reject damaged serial receipts."""

import unittest

from decode_bkvf import HEADER, MARK
from extract_bkvf_serial import PAGE, extract, fnv1a


class TraceSerialTest(unittest.TestCase):
    identity = (0x11, 0x22)

    def setUp(self):
        self.data = HEADER.pack(b"BKVF", 1, MARK.size, *self.identity, 10, 1111, 10, 0)
        self.data += b"".join(MARK.pack(i * 100000, i, 1) for i in range(10))
        self.lines = [
            f"BKVF BEGIN session=00000011 sequence=00000022 bytes={len(self.data)}",
            *(f"BKVF CHUNK offset={i} data={self.data[i:i + PAGE].hex()}"
              for i in range(0, len(self.data), PAGE)),
            f"BKVF END bytes={len(self.data)} fnv1a={fnv1a(self.data):08x}",
        ]

    def test_complete_trace_with_unrelated_log(self):
        lines = [self.lines[0], "AP background log", *self.lines[1:]]
        self.assertEqual(extract(lines, self.identity), self.data)

    def test_missing_or_duplicate_page(self):
        for lines in (self.lines[:1] + self.lines[2:],
                      self.lines[:2] + self.lines[1:]):
            with self.subTest(lines=lines), self.assertRaises(ValueError):
                extract(lines, self.identity)

    def test_missing_end_or_device_abort(self):
        for lines in (self.lines[:-1], self.lines[:-1] + ["BKVF FAIL offset=128"]):
            with self.subTest(lines=lines), self.assertRaises(ValueError):
                extract(lines, self.identity)

    def test_mismatched_identity_or_checksum(self):
        with self.assertRaises(ValueError):
            extract(self.lines, (0x11, 0x23))
        with self.assertRaises(ValueError):
            extract(self.lines[:-1] + [self.lines[-1][:-8] + "00000000"], self.identity)

    def test_payload_identity_and_duplicate_export(self):
        different = [self.lines[0].replace("00000022", "00000023"), *self.lines[1:]]
        with self.assertRaisesRegex(ValueError, "payload has a different"):
            extract(different, (0x11, 0x23))
        with self.assertRaisesRegex(ValueError, "more than one export"):
            extract(self.lines * 2, self.identity)


if __name__ == "__main__":
    unittest.main()
