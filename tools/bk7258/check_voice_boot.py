"""Check one +8 H.264 LAN boot and its subsequent bkota status capture."""
import argparse
import json
from pathlib import Path
import re


def check(text):
    failures = []
    for marker in ("BKAUDIO validation result=0", "BKPIPE begin=0",
                   "BKPIPE restore=0 idle=1", "BKPIPE validation result=0",
                   "official Agent core ready"):
        if text.count(marker) != 1:
            failures.append(marker)
    for marker in ("write to mix failed", "official Agent core init failed",
                   "BOTA TRIAL RESET", "SECONDARY_TIMEOUT"):
        if marker in text:
            failures.append("observed " + marker)
    sessions = re.findall(r"BKPIPE session=[^\r\n]+", text)
    if len(sessions) != 3:
        failures.append("expected three fixture sessions")
    for index, line in enumerate(sessions):
        fields = dict(re.findall(r"(\w+)=(-?\d+)", line))
        cancel = index == 1
        expected = dict(session=index, ret=0, idle=1, media=1, cancel=int(cancel),
                        tool=0, asr=1, plan=1, final=1, tts=1 if cancel else 2,
                        decision=0, tail_after_media=int(not cancel), samples=1, texts=1)
        if any(fields.get(k) != str(v) for k, v in expected.items()):
            failures.append(line)
    if not re.search(r"active=B inactive=A [^\n]*\n+pair=confirmed version=0\.7\.0\+8 counter=8\b", text):
        failures.append("missing confirmed B +8")
    return failures


if __name__ == "__main__":
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("logs", type=Path, nargs="+", help="JSONL captures in chronological order")
    rows = [json.loads(s) for path in p.parse_args().logs
            for s in path.read_text(encoding="utf-8-sig").splitlines()]
    errors = check("\n".join(row.get("prior", "") + row["reply"] for row in rows))
    print(json.dumps(dict(passed=not errors, failures=errors), indent=2))
    raise SystemExit(bool(errors))
