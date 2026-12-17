# SPDX-License-Identifier: Apache-2.0
"""Read capture_p0.ps1 JSONL. Never infer a lost IRQ from a counter gap."""
import argparse
from datetime import datetime
import json
from pathlib import Path
import re


def sample(text):
    def fields(pattern):
        hits = re.findall("^" + pattern + r"\r*$", text, re.M)
        if len(hits) != 1:
            raise ValueError("missing or ambiguous status field")
        return hits[0]

    ap_gen, ap = fields(r"AP state=READY\(2\) error=0 generation=(\d+) heartbeat=(\d+)")
    cpu_gen, cpu = fields(r"CPU2 state=SCHEDULER_ONLINE\(8\) error=0 generation=(\d+) heartbeat=(\d+)")
    link, error, gen = fields(r"RPTUN state=(\w+)\(\d+\) error=(\d+) generation=(\d+) flags=\w+")
    state, reason, sup_gen = fields(
        r"AP supervisor state=(\w+)\(\d+\) reason=(\w+)\(\d+\) generation=(\d+) flags=\w+")
    if len({gen, ap_gen, cpu_gen, sup_gen}) != 1:
        raise ValueError("inconsistent generation")
    cp_rx, ap_rx = fields(r"RPTUN rx sequence cp/ap=(\d+)/(\d+)")
    tx, rx, peer_tx, peer_rx = fields(
        r"SMP tx/rx cpu0=(\d+)/(\d+) cpu1=(\d+)/(\d+) coalesced=\d+/\d+ fail=\d+/\d+")
    return dict(generation=int(gen), ap=int(ap), cpu2=int(cpu), link=link,
                error=int(error), supervisor=state, reason=reason,
                cp_rx=int(cp_rx), ap_rx=int(ap_rx), tx0=int(tx), rx1=int(peer_rx),
                tx1=int(peer_tx), rx0=int(rx))


def analyze(events):
    rows = []
    rejected = 0
    clean = True
    for event in events:
        if re.search(r"AP HEALTH (?:STALL|RETRY)|SECONDARY_TIMEOUT",
                     event.get("prior", "") + event["reply"]):
            clean = False
        if event["command"] != "apctl status":
            continue
        if not re.search(r"^Supervisor faults/recoveries/consecutive=0/0/0\s",
                         event["reply"], re.M):
            clean = False
        try:
            row = sample(event["reply"])
        except ValueError:
            rejected += 1
            continue
        row["time"] = event["time"]
        rows.append(row)
    result = dict(complete=len(rows), incomplete=rejected, finding="inconclusive")
    if len(rows) < 2:
        return result
    first, last = rows[0], rows[-1]
    times = [datetime.fromisoformat(r["time"]) for r in rows]
    if len({r["generation"] for r in rows}) != 1 or any(
            b <= a for a, b in zip(times, times[1:])):
        return result
    result.update(first=first, last=last, seconds=(times[-1]-times[0]).total_seconds())
    counters = ("ap", "cpu2", "cp_rx", "ap_rx")
    if clean and not rejected and all(
            r["link"] == "CONNECTED" and r["error"] == 0 and
            r["supervisor"] == "HEALTHY" and r["reason"] == "NONE"
            for r in rows) and all(
                b[key] > a[key] for a, b in zip(rows, rows[1:]) for key in counters):
        result["finding"] = "heartbeats_and_rptun_advancing_during_capture"
        result["max_sample_gap_s"] = max(
            (b-a).total_seconds() for a, b in zip(times, times[1:]))
    if all(b["ap"] > a["ap"] for a, b in zip(rows, rows[1:])) and all(
            r["cpu2"] == first["cpu2"] and r["link"] == "FAULTED" and
            r["error"] == 110 and r["supervisor"] == "FAULTED" and
            r["reason"] == "SECONDARY_TIMEOUT" for r in rows):
        result["finding"] = "cpu2_stalled_secondary_timeout"
        result["fixed_tx0_rx1_gap"] = all(
            r["tx0"] == first["tx0"] and r["rx1"] == first["rx1"] and
            r["tx0"] == r["rx1"] + 1 for r in rows)
    return result


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("capture", type=Path)
    args = parser.parse_args()
    with args.capture.open(encoding="utf-8-sig") as source:
        print(json.dumps(analyze(map(json.loads, source)), indent=2))
