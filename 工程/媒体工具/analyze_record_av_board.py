#!/usr/bin/env python3
"""Fit interval-valued D-G3-av calibration from a saved AVI/WAV and AP BKVF trace."""

import argparse
import csv
from fractions import Fraction
import hashlib
import io
import json
from pathlib import Path
import re
import subprocess
import wave

from decode_bkvf import DEPTH, HEADER, MARK, decode
from extract_bkvf_serial import extract
from mux_av import input_file, MAX_AUDIO_BYTES, MAX_VIDEO_BYTES, one_stream, probe


def sha(path):
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(block)
    return digest.hexdigest()


def bounded(path, limit):
    with path.open("rb") as stream:
        content = stream.read(limit + 1)
    if not content or len(content) > limit:
        raise ValueError(f"{path}: expected 1..{limit} bytes")
    return content




RECORD = re.compile(rb"BKVISION RECORD_AV frames=(\d+) elapsed_ms=(\d+) bytes=(\d+) "
                    rb"width=640 height=480 file=/recordings/(video-([a-f0-9]{8})-([a-f0-9]{8})\.avi) "
                    rb"audio=/recordings/(audio-[a-f0-9]{8}-[a-f0-9]{8}\.wav) "
                    rb"samples=(\d+) sample_rate=16000 channels=1 bits=16(?:\s|$)")
TRACE = re.compile(rb"BKVISION FRAME TRACE session=([a-f0-9]{8}) req=([a-f0-9]{8}) "
                   rb"frames=(\d+) elapsed_ms=(\d+) trace=(-?\d+)")
PCM = re.compile(rb"BKVISION AV PCM path=\S*/(audio-[a-f0-9]{8}-[a-f0-9]{8}\.wav) "
                 rb"samples=(\d+) first=(\d+) first_arrival_us=(\d+)")
COLUMNS = ["event", "last_old_frame", "first_new_frame", "audio_start_sample", "audio_end_sample"]
SAMPLE_RATE = 16000


def unique_for(pattern, raw, label, predicate):
    found = [m for m in pattern.finditer(raw) if predicate(m)]
    if len(found) != 1:
        raise ValueError(f"{label}: expected one receipt for this recording, found {len(found)}")
    return found[0]


def verify_serial_trace(path, blob, trace):
    raw = bounded(path, 16 * 1024 * 1024)
    decoded = extract(raw.decode("utf-8", "replace").splitlines(),
                      (trace["session"], trace["request"]))
    if decoded != blob:
        raise ValueError("paged CP trace differs from the supplied BKVF bytes")
    return hashlib.sha256(raw).hexdigest()


def sequence_stats(trace):
    marks = trace["records"]
    result = {"observed_marks": len(marks), "omitted_marks": trace["omitted"],
              "missing": 0, "repeats": 0, "backwards": 0, "hardware_drops": None}
    for previous, current in zip(marks, marks[1:]):
        delta = (current["sequence"] - previous["sequence"]) % 2**32
        if delta == 0:
            result["repeats"] += 1
        elif delta >= 2**31:
            result["backwards"] += 1
        else:
            result["missing"] += delta - 1
    return result


def save_receipts(path, avi, wav, trace):
    raw = bounded(path, 16 * 1024 * 1024)
    video_name, audio_name = avi.name.encode("ascii"), wav.name.encode("ascii")
    record = unique_for(RECORD, raw, "CP RECORD_AV", lambda m: m[4] == video_name)
    session, request = (int(record[i], 16) for i in (5, 6))
    expected_wav = f"audio-{session:08x}-{request:08x}.wav".encode()
    if (record[7] != audio_name or audio_name != expected_wav
            or (session, request) != (trace["session"], trace["request"])
            or (int(record[1]), int(record[2])) != (trace["frames"], trace["elapsed_ms"])
            or int(record[3]) != avi.stat().st_size):
        raise ValueError("trace, CP save receipt, AVI length or paired WAV identity differs")
    ap = unique_for(TRACE, raw, "AP BKVF publish",
                    lambda m: (int(m[1], 16), int(m[2], 16)) == (session, request))
    if tuple(map(int, ap.groups()[2:])) != (trace["frames"], trace["elapsed_ms"], 0):
        raise ValueError("AP frame trace publish failed or conflicts with the saved video")
    pcm = unique_for(PCM, raw, "AP PCM", lambda m: m[1] == audio_name)
    if int(pcm[2]) != int(record[8]) or int(pcm[4]) <= 0:
        raise ValueError("PCM sample count differs or first AP arrival is invalid")
    return {"session": f"{session:08x}", "request": f"{request:08x}",
            "frames": int(record[1]), "elapsed_ms": int(record[2]), "avi_bytes": int(record[3]),
            "samples": int(pcm[2]), "first_sample_counter": int(pcm[3]),
            "first_arrival_us": int(pcm[4]), "serial_sha256": hashlib.sha256(raw).hexdigest()}


def media(args, receipt):
    input_file(args.avi, ".avi", MAX_VIDEO_BYTES)
    input_file(args.wav, ".wav", MAX_AUDIO_BYTES)
    result = subprocess.run(
        [args.ffprobe, "-v", "error", "-protocol_whitelist", "file", "-f", "avi", "-err_detect", "explode", "-count_frames",
         "-show_entries", "stream=codec_name,codec_type,width,height,nb_read_frames",
         "-of", "json", str(args.avi.resolve())],
        capture_output=True, check=False, timeout=90)
    if result.returncode or result.stderr:
        raise ValueError("FFprobe failed while decoding the AVI")
    video = one_stream(json.loads(result.stdout), "video", "mjpeg")
    if (video.get("width"), video.get("height"), int(video.get("nb_read_frames", 0))) != (
            640, 480, receipt["frames"]):
        raise ValueError("AVI geometry or decoded frame count disagrees with the receipt")
    pcm = one_stream(probe(args.ffprobe, args.wav.resolve(), "wav"), "audio", "pcm_s16le")
    with wave.open(str(args.wav), "rb") as audio:
        fields = audio.getframerate(), audio.getnchannels(), audio.getsampwidth(), audio.getnframes()
        if fields != (SAMPLE_RATE, 1, 2, receipt["samples"]) or (
                int(pcm.get("sample_rate", 0)), int(pcm.get("channels", 0))) != (SAMPLE_RATE, 1):
            raise ValueError("WAV is not the expected 16 kHz mono PCM or sample count differs")
        if len(audio.readframes(audio.getnframes())) != receipt["samples"] * 2:
            raise ValueError("WAV data is shorter than the header sample count")


def csv_events(path):
    data = bounded(path, 256 * 1024).decode("utf-8-sig")
    reader = csv.DictReader(io.StringIO(data, newline=""))
    if reader.fieldnames != COLUMNS:
        raise ValueError("required CSV header is " + ",".join(COLUMNS))
    for row in reader:
        if None in row or any(value is None for value in row.values()):
            raise ValueError(f"row {reader.line_num}: wrong number of columns")
        try:
            yield row["event"].strip(), *(int(row[column]) for column in COLUMNS[1:])
        except ValueError as error:
            raise ValueError(f"row {reader.line_num}: expected integer indices") from error


def intervals(trace, receipt, annotations, lag_bounds=None, audio_bounds=None):
    """Return proxy intervals; physical bounds require two calibrated latency intervals."""
    marks = trace["records"]
    last_stamped = None
    for mark in marks:
        stamp = mark["ap_worker_us"]
        if stamp is None:
            continue
        if last_stamped is not None and stamp < last_stamped:
            raise ValueError("AP frame timestamps regress within the recording")
        last_stamped = stamp
    result = []
    for label, old, new, first, last in annotations:
        if (not label or new != old + 1 or not 0 <= old < new < len(marks)
                or not 0 <= first <= last < receipt["samples"]):
            raise ValueError(f"{label or '<empty>'}: invalid adjacent frame or WAV sample interval")
        if result and (old < result[-1]["first_new_frame"] or first <= result[-1]["audio_end_sample"]):
            raise ValueError(f"{label}: annotations must be separate and in temporal order")
        lower, upper = (marks[index]["ap_worker_us"] for index in (old, new))
        if lower is None or upper is None or lower >= upper:
            raise ValueError(f"{label}: missing or non-increasing AP timestamps")
        sequence = [marks[index]["sequence"] for index in (old, new)]
        gap = (sequence[1] - sequence[0]) % 2**32
        if not 0 < gap < 2**31:
            raise ValueError(f"{label}: invalid V4L2 sequence progression")

        # Every selected sample occupies a cell of duration 1 / sample rate.
        # The inclusive last sample closes at the next sample boundary.
        audio_lo, audio_hi = (Fraction(index * 1_000_000, SAMPLE_RATE) for index in (first, last+1))
        estimated_origin = receipt["first_arrival_us"]
        # Positive means delay the audio track. Convert the AP frame times to
        # a timeline whose zero is the first saved video's AP mark.
        video_origin = marks[0]["ap_worker_us"]
        if video_origin is None:
            raise ValueError("first decoded AVI frame has no AP timestamp")
        offset = (lower - video_origin - audio_hi, upper - video_origin - audio_lo)
        arrival_proxy = (lower - estimated_origin - audio_hi, upper - estimated_origin - audio_lo)
        physical = None
        if lag_bounds is not None and audio_bounds is not None:
            min_lag, max_lag = lag_bounds
            min_audio_bias, max_audio_bias = audio_bounds
            physical = [arrival_proxy[0] - max_lag + min_audio_bias,
                        arrival_proxy[1] - min_lag + max_audio_bias]

        result.append({"event": label, "last_old_frame": old, "first_new_frame": new,
                       "v4l2_sequence": sequence, "v4l2_sequence_gap": gap,
                       "video_event_ap_mark_us": [lower, upper],
                       "video_event_relative_first_mark_us": [lower-video_origin, upper-video_origin],
                       "audio_start_sample": first, "audio_end_sample": last,
                       "audio_onset_window_wav_us": [float(audio_lo), float(audio_hi)],
                       "audio_arrival_proxy_ap_us": [float(audio_lo+estimated_origin),
                                                     float(audio_hi+estimated_origin)],
                       "audio_delay_on_frame_mark_timeline_us": list(map(float, offset)),
                       "video_minus_audio_ap_arrival_proxy_us": list(map(float, arrival_proxy)),
                       "physical_video_minus_audio_us": None if physical is None else list(map(float, physical))})
    if not result:
        raise ValueError("at least one annotated event is required")
    output = {"events": result, "first_to_last_delay_change_us": None,
              "constant_audio_delay_interval_us": None,
              "uncertainty": "deterministic localization interval; no statistical confidence level"}
    source = [row["audio_delay_on_frame_mark_timeline_us"] for row in result]
    low, high = max(pair[0] for pair in source), min(pair[1] for pair in source)
    if low <= high:
        output["constant_audio_delay_interval_us"] = [low, high]
    if len(source) > 1:
        start, end = source[0], source[-1]
        output["first_to_last_delay_change_us"] = [end[0]-start[1], end[1]-start[0]]
    return output


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for field in ("avi", "wav", "trace", "serial", "events"):
        parser.add_argument("--" + field, required=True, type=Path)
    parser.add_argument("--source", choices=("board", "host-fixture"), required=True)
    parser.add_argument("--trace-export", type=Path,
                        help="original CP BKVF page log if kept apart from --serial")
    parser.add_argument("--ffprobe", default="ffprobe")
    parser.add_argument("--video-completion-lag-us", type=int, nargs=2, metavar=("MIN", "MAX"))
    parser.add_argument("--audio-arrival-bias-us", type=int, nargs=2, metavar=("MIN", "MAX"))
    args = parser.parse_args()
    try:
        limits = (args.video_completion_lag_us, args.audio_arrival_bias_us)
        if (any(value is not None for value in limits)
                and not all(value is not None and 0 <= value[0] <= value[1] for value in limits)):
            raise ValueError("provide both ordered, non-negative calibrated latency intervals")
        raw = bounded(args.trace, HEADER.size + DEPTH * MARK.size)
        trace = decode(raw)
        if any(trace[k] == 0 for k in ("session", "request")):
            raise ValueError("invalid AP capture identity")
        export_hash = None
        if args.source == "board" or args.trace_export is not None:
            export_hash = verify_serial_trace(args.trace_export or args.serial, raw, trace)
        receipt = save_receipts(args.serial, args.avi, args.wav, trace)
        media(args, receipt)
        report = {"source": args.source, "trace_sha256": hashlib.sha256(raw).hexdigest(),
                  "receipt": receipt, "avi_sha256": sha(args.avi), "wav_sha256": sha(args.wav),
                  "omitted_trace_frames": trace["omitted"], "v4l2_sequences": sequence_stats(trace),
                  "trace_export_serial_sha256": export_hash,
                  "calibrated_latency_inputs_us": {"video": limits[0], "audio": limits[1]},
                  **intervals(trace, receipt, csv_events(args.events), *limits)}
    except (OSError, ValueError, TypeError, KeyError, EOFError, wave.Error,
            subprocess.TimeoutExpired) as error:
        print(json.dumps({"source": args.source, "failure_reason": str(error)}, indent=2))
        return 1
    print(json.dumps(report, indent=2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
