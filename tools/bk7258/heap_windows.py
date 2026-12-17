"""Summarize AP heap deltas between samples, including observed BLE restarts."""
import argparse
import json
import re
from pathlib import Path


def analyze(paths):
    rows = []
    starts = 0
    events = []
    changes = []
    for path in paths:
        with path.open(encoding="utf-8-sig") as stream:
            for event in map(json.loads, stream):
                text = event.get("prior", "") + event["reply"]
                for line in text.splitlines():
                    transition = re.search(r"BKPROV RADIO event=(start_end|stop_end) result=0\b", line)
                    if transition:
                        events.append(transition[1])
                        starts += int(transition[1] == "start_end")
                    hit = re.search(r"BKRESOURCE AP heap_total=(\d+) used=(\d+) "
                                    r"free=(\d+) peak=(\d+) largest_free=(\d+)", line)
                    if not hit:
                        continue
                    total, used, free, peak, largest = map(int, hit.groups())
                    if total != used + free or largest > free:
                        raise ValueError("inconsistent heap reading")
                    if rows and (events or used != rows[-1]["used"]):
                        changes.append(dict(time=event["time"], events=events,
                                            before=rows[-1]["used"], after=used,
                                            delta=used - rows[-1]["used"]))
                    events = []
                    rows.append(dict(time=event["time"], used=used, free=free,
                                     peak=peak, largest=largest, starts=starts))
                    starts = 0
    if len(rows) < 2:
        raise ValueError("need at least two complete readings")
    intervals = [(b["starts"], b["used"] - a["used"]) for a, b in zip(rows, rows[1:])]
    return dict(samples=len(rows), first=rows[0], last=rows[-1], changes=changes,
                net_bytes=rows[-1]["used"] - rows[0]["used"],
                min_largest=min(row["largest"] for row in rows),
                deltas_with_start=[d for count, d in intervals if count],
                deltas_without_start=[d for count, d in intervals if not count])


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("captures", type=Path, nargs="+", help="ordered captures from one boot")
    print(json.dumps(analyze(parser.parse_args().captures), indent=2))
