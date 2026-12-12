#!/usr/bin/env python3
"""Audit the ordered BK7258 C H.264 board evidence without opening a serial port."""

import argparse
import hashlib
import json
from pathlib import Path
import re
import subprocess

from check_h264_dump import check_annex_b, probe_frames
from extract_h264_ram import CAPACITY, MAX_TRANSCRIPT, extract, fnv1a
from prepare_g6b_c_handoff import COMMIT, MANIFEST_SHA


BOARD_BUILDS = {
    MANIFEST_SHA: COMMIT,
    # G7 diagnostic pair with session/sequence on AP failure receipts.
    "cdad8cadb5898af8f125a9bf53ccc51da01e94e548e709eb94a5d3e2ca8d2982":
        "acbb785cc07e8ec348f4a6dc8515912f38e2dfae",
}
HEAP = ("AP_INTERNAL_HEAP", "AP_SYSTEM_PSRAM")
POOL = ("DMA_DVP_MMAP", "VISION_JPEG_WRITER", "VISION_H264")
TASK = ("VISION_WORKER", "USBMODE_WORKER", "RPTUN_RX_WORKER", "RPTUN_WORKER")
FIELDS = {
    **dict.fromkeys(HEAP, ("total", "free", "largest_free", "minimum_sampled_free")),
    **dict.fromkeys(POOL, ("requested_bytes", "peak_requested_bytes", "buffers",
                          "failures", "accepted_frames")),
    **dict.fromkeys(TASK, ("pid", "stack", "high_water")),
}
STAGES = ("ram", "lan", "no_listener", "disconnect", "retry")
START = re.compile(rb"BKVISION MEMINFO snapshot=([1-9]\d*) unit=bytes")
ACK = re.compile(rb"BKH264 LAN ACK session=([0-9a-f]{8}) sequence=([0-9a-f]{8}) "
                 rb"bytes=(\d+) picture_buffers=(\d+) fnv1a=([0-9a-f]{8})")
RECEIVED = re.compile(rb"RECEIVED session=([0-9a-f]{8}) sequence=([0-9a-f]{8}) "
                      rb"bytes=(\d+) picture_buffers=(\d+) sha256=([0-9a-f]{64})")
ABORTED = re.compile(rb"ABORTED session=([0-9a-f]{8}) sequence=([0-9a-f]{8}) "
                     rb"bytes=(\d+) received=(\d+)")
FAIL = re.compile(rb"BKH264 LAN FAIL ret=(-?\d+) rpc=(-?\d+) operation=(-?\d+)")
LAN_STEP = re.compile(rb"BKH264 LAN step=(\w+) ret=(-?\d+) close=(-?\d+) bytes=(\d+)"
                      rb"(?: session=([0-9a-f]{8}) sequence=([0-9a-f]{8}))?[ \t]*$")
HEAP_SCOPE = b"AP_HEAP boot_lifetime_min=unavailable private_psram=unavailable"
END_SCOPE = b"DMA other_channels=unavailable TCP worker=shared_with_vision"

OTA_MARKER = re.compile(
    rb"bkota-status-(begin|end) request=([0-9a-f]{16}) generation=(\d{1,10})"
)
OTA_ACTIVE = re.compile(
    rb"active=([AB]) inactive=([AB]) cp=0x[0-9a-f]{8}\+0x[0-9a-f]{8} "
    rb"ap=0x[0-9a-f]{8}\+0x[0-9a-f]{8}"
)
OTA_PAIR = re.compile(rb"pair=(\w+) version=(\S+) counter=(\d{1,10})")
OTA_TRIAL = re.compile(rb"trial state=(\d+) slot=([01]) version=(\S+) counter=(\d{1,10}) .+ error=(-?\d+)")


def bounded(path, limit):
    with path.open("rb") as stream:
        blob = stream.read(limit + 1)
    if not blob or len(blob) > limit:
        raise ValueError(f"{path}: expected 1..{limit} bytes")
    return blob


def matches(pattern, lines):
    return [match for line in lines if (match := pattern.search(line))]


def one(pattern, lines, label):
    found = matches(pattern, lines)
    if len(found) != 1:
        raise ValueError(f"{label}: expected one record, found {len(found)}")
    return found[0]


def snapshot(lines, token):
    rows = {}
    for line in lines:
        prefix, _, payload = line.partition(b" ")
        name = prefix.decode("ascii", errors="ignore")
        if name not in FIELDS:
            continue
        if name in rows:
            raise ValueError(f"snapshot {token}: duplicate {name}")
        if payload == b"unavailable" and name not in POOL:
            rows[name] = None
            continue
        columns = b" ".join(key.encode() + rb"=(\d+)" for key in FIELDS[name])
        match = re.fullmatch(columns, payload)
        if not match:
            raise ValueError(f"snapshot {token}: malformed {name}")
        rows[name] = dict(zip(FIELDS[name], map(int, match.groups())))
        values = rows[name]
        if name in HEAP and not (0 <= values["largest_free"] <= values["free"] <= values["total"]
                                 and values["minimum_sampled_free"] <= values["free"]):
            raise ValueError(f"snapshot {token}: inconsistent {name}")
        if name in TASK and values["high_water"] > values["stack"]:
            raise ValueError(f"snapshot {token}: invalid stack high-water")
        if name in POOL and (values["requested_bytes"] > values["peak_requested_bytes"] or
                             bool(values["buffers"]) != bool(values["requested_bytes"])):
            raise ValueError(f"snapshot {token}: inconsistent pool allocation")
    if set(rows) != set(FIELDS) or lines.count(HEAP_SCOPE) != 1 or lines.count(END_SCOPE) != 1:
        raise ValueError(f"snapshot {token}: incomplete nine-page report")
    return {"token": token, "pools": rows}


def timeline(raw):
    lines = [line.strip() for line in raw.splitlines()]
    if any(b"BKVISION MEMINFO FAIL" in line for line in lines):
        raise ValueError("serial transcript includes a failed meminfo exchange")
    heads = [(i, int(m[1])) for i, line in enumerate(lines) if (m := START.fullmatch(line))]
    if len(heads) != 6 or len({token for _, token in heads}) != 6:
        raise ValueError("expected six distinct meminfo snapshots in A, C, E, G, I, K order")
    snapshots, stages = [], []
    boundaries = [i for i, _ in heads[1:]] + [len(lines)]
    for (start, token), stop in zip(heads, boundaries):
        block = lines[start + 1:stop]
        if END_SCOPE not in block:
            raise ValueError(f"snapshot {token} is missing its final scope line")
        end = block.index(END_SCOPE) + 1
        if any(b"BKH264 " in line for line in block[:end]):
            raise ValueError("capture receipt overlaps a meminfo command")
        snapshots.append(snapshot(block[:end], token))
        stages.append(block[end:])
    if any(b"BKH264 " in line for line in stages.pop()):
        raise ValueError("unexpected H.264 receipt after final snapshot")
    return snapshots, stages


def save_evidence(args, name, blob):
    """Write a captured input or decoder result into a new evidence directory."""
    directory = getattr(args, "output_dir", None)
    if directory is not None:
        with (directory / name).open("xb") as output:
            output.write(blob)


def strict_decode(blob, args, frames, stage):
    nal = check_annex_b(blob)
    report = probe_frames(args.ffprobe, blob)
    save_evidence(args, f"{stage}.ffprobe.json", json.dumps(report, indent=2).encode())
    streams, decoded = report.get("streams", []), report.get("frames", [])
    if len(streams) != 1:
        raise ValueError("expected one H.264 stream")
    stream = streams[0]
    if ((stream.get("codec_name"), stream.get("width"), stream.get("height")) != ("h264", 640, 480)
            or stream.get("profile", "").casefold() != args.profile.casefold()):
        raise ValueError("unexpected H.264 codec, profile or dimensions")
    if (len(decoded) != frames or decoded[0].get("key_frame") != 1
            or any((f.get("width"), f.get("height")) != (640, 480) for f in decoded)):
        raise ValueError("decoded picture count, first key frame, or dimensions differ")
    command = [args.ffmpeg, "-nostdin", "-v", "error", "-xerror", "-err_detect", "explode",
               "-f", "h264", "-threads", "1", "-i", "pipe:0", "-map", "0:v:0", "-f", "null", "-"]
    checked = subprocess.run(command, input=blob, capture_output=True, timeout=30, check=False)
    log = {"argv": command, "exit": checked.returncode,
           "stdout": checked.stdout.decode("utf-8", "replace"),
           "stderr": checked.stderr.decode("utf-8", "replace")}
    save_evidence(args, f"{stage}.ffmpeg.json", json.dumps(log, indent=2).encode())
    if checked.returncode or checked.stderr:
        raise ValueError("strict FFmpeg decode failed: " +
                         checked.stderr.decode("utf-8", "replace")[-1000:])
    return {"decoded_frames": len(decoded), "resolution": [640, 480], "profile": stream["profile"],
            "SPS": nal[7], "PPS": nal[8], "IDR": nal[5], "strict_decode": True}


def receiver_lines(directory, step, args, stage):
    raw = bounded(directory / step["receiver_log"], 65536)
    save_evidence(args, f"{stage}.receiver.log", raw)
    return raw.splitlines()


def analyze_step(stage, lines, step, directory, args):
    mode = step["mode"] if stage == "retry" else stage
    if mode not in ("ram", "lan", "no_listener", "disconnect"):
        raise ValueError("unknown operation")
    result = {"mode": mode, "ack": False, "capture_bytes": None, "received_bytes": None,
              "decoded_frames": None, "resolution": None, "SPS": None, "PPS": None,
              "IDR": None, "strict_decode": None, "sha256": None, "session": None}
    data = b"\n".join(lines)
    if mode == "ram":
        if matches(ACK, lines) or matches(FAIL, lines):
            raise ValueError("LAN result within RAM capture window")
        session, frames, payload = extract(data)
        if any(b"BKH264 FAIL" in line or b"BKH264 RELEASE FAIL" in line for line in lines):
            raise ValueError("RAM operation or release failed")
        save_evidence(args, f"{stage}.serial.h264", payload)
        if "raw" in step:
            supplied = bounded(directory / step["raw"], CAPACITY)
        elif getattr(args, "output_dir", None) is not None:
            supplied = payload
        else:
            raise ValueError("provide a RAM raw file or an evidence output directory")
        save_evidence(args, f"{stage}.h264", supplied)
        if payload != supplied:
            raise ValueError("RAM Annex B file differs from the reconstructed serial payload")
        result.update(session=session, capture_bytes=len(payload), sha256=hashlib.sha256(payload).hexdigest(),
                      fnv1a=f"{fnv1a(payload):08x}", serial_end=True,
                      **strict_decode(payload, args, frames, stage))
    elif mode == "lan":
        if matches(FAIL, lines) or b"BKH264 BEGIN" in data:
            raise ValueError("contradictory operation result within LAN success window")
        session, sequence, length, frames, fhash = one(ACK, lines, "device ACK").groups()
        host = one(RECEIVED, receiver_lines(directory, step, args, stage), "receiver ACK receipt")
        payload = bounded(directory / step["lan_file"], CAPACITY)
        save_evidence(args, f"{stage}.h264", payload)
        sha = hashlib.sha256(payload).hexdigest()
        if (host.groups()[:4] != (session, sequence, length, frames)
                or not int(session, 16) or not int(sequence, 16)
                or host[5].decode() != sha or int(length) != len(payload)
                or int(frames) != 3 or int(fhash, 16) != fnv1a(payload)):
            raise ValueError("LAN length, session, picture buffers, SHA256 or FNV differs")
        sender_steps = matches(LAN_STEP, lines)
        if (any(item[5] is not None for item in sender_steps)
                or getattr(args, "build_commit", None)):
            sender = one(LAN_STEP, lines, "AP LAN success stage")
            if sender.groups() != (b"ack", b"0", b"0", length, session, sequence):
                raise ValueError("AP send receipt differs from device ACK or receiver")
        result.update(session=session.decode(), sequence=sequence.decode(), ack=True,
                      capture_bytes=int(length), received_bytes=len(payload), sha256=sha,
                      sender_fnv1a=fhash.decode(), receiver_sha256=host[5].decode(),
                      **strict_decode(payload, args, int(frames), stage))
    else:
        if matches(ACK, lines) or b"BKH264 BEGIN" in data:
            raise ValueError("unexpected capture success during the injected failure")
        outer, rpc, operation = map(int, one(FAIL, lines, "device LAN failure").groups())
        where = one(LAN_STEP, lines, "AP LAN failure stage")
        if (outer, rpc) != (0, 0) or operation >= 0 or int(where[2]) != operation:
            raise ValueError("LAN failure is not proven to originate in the observed AP stage")
        if int(where[3]) != 0:
            raise ValueError("AP socket cleanup reported a secondary error")
        device_id = where.groups()[4:]
        if device_id[0] is None and getattr(args, "build_commit", None):
            raise ValueError("AP failure receipt lacks session and sequence")
        if device_id[0] is not None:
            if any(int(part, 16) == 0 for part in device_id):
                raise ValueError("AP failure receipt has a zero session or sequence")
            result.update(session=device_id[0].decode(), sequence=device_id[1].decode())
        payload_size = int(where[4])
        if not 0 < payload_size <= CAPACITY:
            raise ValueError("AP failure receipt has invalid captured payload length")
        result["capture_bytes"] = payload_size
        if mode == "no_listener":
            if where[1] != b"connect" or step.get("listener_closed") is not True:
                raise ValueError("no-listener injection requires connect-stage failure and host observation")
            result["received_bytes"] = 0
        else:
            abort = one(ABORTED, receiver_lines(directory, step, args, stage), "partial receiver disconnect")
            announced, partial = int(abort[3]), int(abort[4])
            if (where[1] not in (b"payload", b"ack") or not int(abort[1], 16)
                    or not int(abort[2], 16) or not 0 < partial < announced <= CAPACITY
                    or payload_size != announced):
                raise ValueError("receiver evidence does not prove a partial payload disconnect")
            receiver_id = abort.groups()[:2]
            if device_id[0] is not None and device_id != receiver_id:
                raise ValueError("AP and receiver session or sequence differ")
            result.update(
                connection_identity="matched" if device_id[0] is not None else "unverified",
                receiver_identity={"session": abort[1].decode(), "sequence": abort[2].decode()},
                received_bytes=partial,
            )
        result.update(expected_failure=True, failure_stage=where[1].decode(),
                      failure_reason=f"device operation={operation}")
    return result


def changes(base, later):
    fields = {"requested_bytes", "buffers", "largest_free", "minimum_sampled_free", "high_water"}
    return {name: ({key: later[name][key] - value for key, value in entry.items() if key in fields}
                   if entry is not None and later[name] is not None else None)
            for name, entry in base.items()}


def confirmed_status_brackets(raw, version, slot, counter):
    if slot not in ("A", "B") or counter is None or not 0 <= counter <= 0xFFFFFFFF:
        raise ValueError("pinned board evidence requires an approved slot and security counter")
    lines = [line.strip() for line in raw.splitlines()]
    snapshots = [i for i, line in enumerate(lines) if START.fullmatch(line)]
    if len(snapshots) != 6:
        raise ValueError("expected six meminfo snapshot starts for the status brackets")
    try:
        final_scope = lines.index(END_SCOPE, snapshots[-1] + 1)
    except ValueError as error:
        raise ValueError("final meminfo snapshot is incomplete") from error

    spans = []
    started = None
    for index, line in enumerate(lines):
        if not line.startswith(b"bkota-status-"):
            continue
        marker = OTA_MARKER.fullmatch(line)
        if marker is None:
            raise ValueError("invalid or untagged bkota status marker")
        direction, request, generation = marker.groups()
        if direction == b"begin":
            if started is not None:
                raise ValueError("unterminated bkota status reply")
            started = index, request, generation
            continue
        if started is None or started[1:] != (request, generation):
            raise ValueError("bkota status end does not match request and generation")
        spans.append((started[0], index, request, int(generation)))
        started = None

    if started is not None or len(spans) != 2:
        raise ValueError("expected two complete tagged bkota status replies")
    before, after = spans
    if before[1] >= snapshots[0] or after[0] <= final_scope:
        raise ValueError("bkota status replies must enclose all six meminfo snapshots")
    if before[2] == after[2] or not 0 < before[3] == after[3] <= 0xFFFFFFFF:
        raise ValueError("bkota status requires distinct requests in the same AP generation")

    def row(pattern, prefix, block, name):
        candidates = [line for line in block if line.startswith(prefix)]
        if len(candidates) != 1 or (match := pattern.fullmatch(candidates[0])) is None:
            raise ValueError(f"missing, duplicate or malformed {name} in bkota status")
        return match.groups()

    slot_byte = slot.encode("ascii")
    other = b"B" if slot == "A" else b"A"
    approved_version = version.encode("ascii")
    approved_counter = str(counter).encode("ascii")
    trial_slot = b"0" if slot == "A" else b"1"
    for start, stop, _, _ in spans:
        block = lines[start + 1:stop]
        if row(OTA_ACTIVE, b"active=", block, "active slot") != (slot_byte, other):
            raise ValueError("bkota active slot differs from the approved slot")
        if row(OTA_PAIR, b"pair=", block, "active pair") != (
                b"confirmed", approved_version, approved_counter):
            raise ValueError("bkota active confirmed pair differs from the approved version or counter")
        state, *trial_identity = row(OTA_TRIAL, b"trial", block, "trial state")
        # The fixed trial worker retains CONFIRMED (4) until a normal boot.
        if state not in (b"0", b"4") or trial_identity != [
                trial_slot, approved_version, approved_counter, b"0"]:
            raise ValueError("bkota trial is still active or failed for the approved pair")

    return {"active_slot": slot, "security_counter": counter, "ap_generation": before[3],
            "request_before": before[2].decode(), "request_after": after[2].decode()}


def expected_build(args, manifest_sha256):
    commit = getattr(args, "build_commit", None)
    expected = getattr(args, "manifest_sha256", None)
    if commit is None and expected is None:
        return BOARD_BUILDS.get(manifest_sha256)
    if (not re.fullmatch(r"[a-f0-9]{40}", commit or "")
            or not re.fullmatch(r"[a-f0-9]{64}", expected or "")):
        raise ValueError("pinned board evidence requires a full commit and manifest SHA256")
    if manifest_sha256 != expected:
        raise ValueError("official manifest SHA256 differs from the pin")
    return commit


def audit(args):
    plan_data = bounded(args.plan, 1048576)
    save_evidence(args, "plan.json", plan_data)
    plan = json.loads(plan_data)
    if set(plan) != set(STAGES):
        raise ValueError("plan must contain exactly ram, lan, no_listener, disconnect, retry")
    source = args.source
    identity = {"device_version": args.device_version, "cp_raw_sha256": args.cp_sha256.lower(),
                "ap_raw_sha256": args.ap_sha256.lower()}
    if any(not re.fullmatch(r"[a-f0-9]{64}", identity[key]) for key in ("cp_raw_sha256", "ap_raw_sha256")):
        raise ValueError("CP/AP raw SHA256 must use 64 hexadecimal characters")
    raw = bounded(args.serial, MAX_TRANSCRIPT)
    save_evidence(args, "serial.log", raw)
    if source == "board":
        if not args.pair:
            raise ValueError("board evidence requires the handoff pair.json")
        pair_data = bounded(args.pair, 1048576)
        save_evidence(args, "pair.json", pair_data)
        pair = json.loads(pair_data)
        relative = Path(pair["official_manifest"])
        if relative.is_absolute() or ".." in relative.parts:
            raise ValueError("handoff manifest must be a relative local file")
        manifest_data = bounded(args.pair.parent / relative, 1048576)
        save_evidence(args, "build-manifest.json", manifest_data)
        manifest_sha256 = hashlib.sha256(manifest_data).hexdigest()
        build_commit = expected_build(args, manifest_sha256)
        if build_commit is None or pair["build_commit"] != build_commit:
            raise ValueError("handoff commit differs from the expected C build pair")
        manifest = json.loads(manifest_data)
        if (getattr(args, "build_commit", None)
                and (manifest.get("format"), manifest.get("boot"))
                != ("bk7258.build-manifest/3", "mcuboot")):
            raise ValueError("expected official MCUboot build manifest v3")
        if manifest["provenance"]["source_commit"] != build_commit:
            raise ValueError("official manifest commit differs from the handoff")
        identity["manifest_sha256"] = manifest_sha256
        for role in ("cp", "ap"):
            key = f"{role}_raw_sha256"
            if pair[key] != identity[key] or manifest["inputs"][role]["sha256"] != identity[key]:
                raise ValueError("operator CP/AP hash does not match expected handoff")
            identity[f"{role}_elf_sha256"] = manifest["elfs"][role]["sha256"]
        if identity["device_version"] != pair["requested_version"]:
            raise ValueError("operator device version differs from intended handoff version")
        if getattr(args, "build_commit", None):
            identity["confirmed_status"] = confirmed_status_brackets(
                raw, args.device_version, args.active_slot, args.security_counter)
        else:
            version = re.escape(args.device_version.encode("ascii"))
            if not re.search(rb"(?:^|\s)version=" + version + rb"(?:\s|$)", raw):
                raise ValueError("serial log is missing the declared device version")
            identity["confirmed_status"] = None
        identity["build_commit"] = pair["build_commit"]
    if plan["retry"].get("mode") not in ("ram", "lan"):
        raise ValueError("retry must be a successful ram or lan operation")
    snapshots, operations = timeline(raw)
    save_evidence(args, "meminfo.json", json.dumps(snapshots, indent=2).encode())
    idle = snapshots[0]["pools"]
    rows = []
    for i, (stage, lines) in enumerate(zip(STAGES, operations), 1):
        later = snapshots[i]["pools"]
        row = {"step": stage, **identity, "before": snapshots[i - 1], "after": snapshots[i],
               "delta_from_idle": changes(idle, later)}
        state = "pass"
        try:
            row.update(analyze_step(stage, lines, plan[stage], args.plan.parent, args))
            if row.get("connection_identity") == "unverified":
                state = "unverified"
                row["evidence_gap"] = "legacy AP receipt lacks session and sequence"
        except (OSError, ValueError, KeyError, TypeError, subprocess.TimeoutExpired) as error:
            row["failure_reason"] = str(error)
            state = "fail"
        row["quiescent_pools_match_idle"] = all(
            idle[name][key] == later[name][key] for name in POOL for key in ("requested_bytes", "buffers"))
        row["status"] = state if row["quiescent_pools_match_idle"] else "fail"
        rows.append(row)
    observed = [(row["session"], row.get("sequence")) for row in rows
                if row["status"] == "pass" and row["session"] is not None]
    if len(set(observed)) != len(observed):
        raise ValueError("duplicate capture identity across operations")
    return {"source": source, **identity, "serial_sha256": hashlib.sha256(raw).hexdigest(),
            "identity_basis": "operator supplied or compared with handoff, no live attestation",
            "measurement_gaps": {phase["token"]: [k for k, v in phase["pools"].items() if v is None]
                                 for phase in snapshots if any(v is None for v in phase["pools"].values())},
            "idle": snapshots[0], "steps": rows, "passed": all(row["status"] == "pass" for row in rows)}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--plan", type=Path, required=True)
    parser.add_argument("--serial", type=Path, required=True)
    parser.add_argument("--source", choices=("board", "host-fixture"), required=True)
    parser.add_argument("--device-version", required=True)
    parser.add_argument("--cp-sha256", required=True, help="CP raw BIN SHA256")
    parser.add_argument("--ap-sha256", required=True, help="AP raw BIN SHA256")
    parser.add_argument("--pair", type=Path, help="known C build handoff pair.json, required for board evidence")
    parser.add_argument("--build-commit", help="full commit from the approved board handoff")
    parser.add_argument("--manifest-sha256", help="official manifest SHA256 from the approved handoff")
    parser.add_argument("--active-slot", choices=("A", "B"),
                        help="approved active slot for pinned board evidence")
    parser.add_argument("--security-counter", type=int,
                        help="approved security counter for pinned board evidence")
    parser.add_argument("--output-dir", type=Path, help="new private evidence directory")
    parser.add_argument("--profile", required=True, help="expected H.264 decoder profile")
    parser.add_argument("--ffmpeg", default="ffmpeg")
    parser.add_argument("--ffprobe", default="ffprobe")
    args = parser.parse_args()
    if args.source == "host-fixture" and any(value is not None for value in
            (args.build_commit, args.manifest_sha256, args.active_slot, args.security_counter)):
        parser.error("board pins require --source board")
    if (args.active_slot is not None or args.security_counter is not None) and not args.build_commit:
        parser.error("approved slot and counter require --build-commit")
    if args.output_dir is not None:
        try:
            args.output_dir.mkdir(mode=0o700)
        except OSError as error:
            parser.error(str(error))
    try:
        report = audit(args)
    except (OSError, ValueError, KeyError, TypeError) as error:
        report = {"source": args.source, "passed": False, "failure_reason": str(error)}
    encoded = json.dumps(report, indent=2) + "\n"
    save_evidence(args, "result.json", encoded.encode())
    if args.output_dir is not None:
        sums = [f"{hashlib.sha256(path.read_bytes()).hexdigest()}  {path.name}"
                for path in sorted(args.output_dir.iterdir()) if path.is_file()]
        save_evidence(args, "SHA256SUMS", ("\n".join(sums) + "\n").encode())
    print(encoded, end="")
    return 0 if report["passed"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
