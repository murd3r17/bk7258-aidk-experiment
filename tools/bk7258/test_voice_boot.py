import unittest
from check_voice_boot import check


def example():
    sessions = []
    for i in range(3):
        cancel = int(i == 1)
        sessions.append(f"BKPIPE session={i} ret=0 complete={-125*cancel} idle=1 "
                        f"media=1 cancel={cancel} tool=0 asr=1 plan=1 final=1 "
                        f"tts={2-cancel} decision=0 tail_after_media={1-cancel} "
                        "samples=1 texts=1")
    return "\n".join(["BKAUDIO validation result=0", "BKPIPE begin=0",
                      *sessions, "BKPIPE restore=0 idle=1", "BKPIPE validation result=0",
                      "official Agent core ready", "active=B inactive=A cp=0 ap=0\r",
                      "pair=confirmed version=0.7.0+8 counter=8"])


class VoiceBoot(unittest.TestCase):
    def test_good(self):
        self.assertEqual(check(example()), [])

    def test_damaged_or_partial(self):
        for source, damaged in [("plan=1", "plan=0"), ("cancel=1", "cancel=0"),
                                ("tts=2", "tts=1"), ("samples=1", "samples=0"),
                                ("pair=confirmed", "pair=pending"),
                                ("active=B", "active=A"), ("session=2", "session=1"),
                                ("official Agent core ready", "Agent core init failed")]:
            self.assertTrue(check(example().replace(source, damaged, 1)), source)
        self.assertTrue(check(example() + "\ninput[0] write to mix failed, ret:-22"))
        self.assertTrue(check(example() + example()))
