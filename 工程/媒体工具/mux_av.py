#!/usr/bin/env python3
"""Trim an exported BK7258 MJPEG AVI and a PCM WAV to their common timeline."""

import argparse
import json
import math
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
from fractions import Fraction


SAMPLE_RATE = 16000
MAX_DURATION = 1800
MAX_VIDEO_BYTES = 2 * 1024**3
MAX_AUDIO_BYTES = 64 * 1024**2
PROBE_TIMEOUT = 30
MUX_TIMEOUT = 1800
PROBE_ENTRIES = (
    "format=format_name,duration:"
    "stream=codec_type,codec_name,start_time,duration_ts,time_base,"
    "width,height,avg_frame_rate,nb_frames,sample_rate,channels"
)


class MediaError(ValueError):
    pass


def offset_seconds(value):
    if not re.fullmatch(r"[+-]?[0-9]{1,7}(?:\.[0-9]{1,3})?", value):
        raise argparse.ArgumentTypeError("use signed milliseconds, with up to 3 decimal places")
    offset = Fraction(value) / 1000
    if abs(offset) > MAX_DURATION:
        raise argparse.ArgumentTypeError("absolute offset must be at most 1800000 ms")
    return offset


def input_file(path, suffix, limit):
    path = path.resolve(strict=True)
    if not path.is_file() or path.suffix.lower() != suffix:
        raise MediaError(f"expected a local {suffix} file: {path}")
    if not 0 < path.stat().st_size <= limit:
        raise MediaError(f"file must be nonempty and at most {limit // 1024**2} MiB: {path}")
    return path


def run_media(command, timeout):
    try:
        result = subprocess.run(command, stdin=subprocess.DEVNULL, capture_output=True,
                                timeout=timeout, check=False)
    except FileNotFoundError as error:
        raise MediaError(f"executable not found: {command[0]}") from error
    except subprocess.TimeoutExpired as error:
        raise MediaError(f"{command[0]} exceeded its {timeout}-second timeout") from error
    if result.returncode or result.stderr:
        detail = result.stderr.decode("utf-8", errors="replace").strip()
        raise MediaError(f"{Path(command[0]).name} failed ({result.returncode}): {detail[-1600:]}")
    return result.stdout


def probe(executable, path, demuxer):
    stdout = run_media([
        executable, "-v", "error", "-protocol_whitelist", "file", "-f", demuxer,
        "-show_entries", PROBE_ENTRIES, "-of", "json", str(path),
    ], PROBE_TIMEOUT)
    return json.loads(stdout)


def timestamp(stream, field):
    try:
        return Fraction(str(stream[field]))
    except (KeyError, ValueError, ZeroDivisionError) as error:
        raise MediaError(f"media inspection did not provide a valid {field}") from error


def stream_duration(stream):
    duration = timestamp(stream, "duration_ts") * timestamp(stream, "time_base")
    if not 0 < duration <= MAX_DURATION:
        raise MediaError(f"stream duration must be positive and at most {MAX_DURATION} s")
    return duration


def one_stream(info, kind, codec):
    streams = info.get("streams", [])
    if len(streams) != 1:
        raise MediaError(f"expected one {kind} stream, found {len(streams)} streams")
    stream = streams[0]
    if stream.get("codec_type") != kind or stream.get("codec_name") != codec:
        raise MediaError(f"expected {codec} {kind}")
    if "start_time" in stream and timestamp(stream, "start_time") != 0:
        raise MediaError(f"expected {kind} timestamps beginning at zero")
    return stream


def mux(args):
    video = input_file(args.video, ".avi", MAX_VIDEO_BYTES)
    audio = input_file(args.audio, ".wav", MAX_AUDIO_BYTES)
    output = args.output.parent.resolve(strict=True) / args.output.name
    if output.suffix.lower() != ".mp4" or not output.parent.is_dir():
        raise MediaError("output must be an .mp4 file in an existing directory")
    if os.path.lexists(output):
        raise MediaError(f"output already exists: {output}")

    picture = one_stream(probe(args.ffprobe, video, "avi"), "video", "mjpeg")
    sound = one_stream(probe(args.ffprobe, audio, "wav"), "audio", "pcm_s16le")
    if sound.get("sample_rate") != str(SAMPLE_RATE) or sound.get("channels") != 1:
        raise MediaError("expected 16 kHz mono signed 16-bit PCM WAV")
    if not (2 <= picture.get("width", 0) <= 4096 and 2 <= picture.get("height", 0) <= 4096):
        raise MediaError("video dimensions must be between 2 and 4096 pixels per side")

    frame_rate = timestamp(picture, "avg_frame_rate")
    if not 1 <= frame_rate <= 120 or frame_rate * timestamp(picture, "time_base") != 1:
        raise MediaError("expected a fixed-rate MJPEG AVI (1 to 120 fps, one timestamp tick per frame)")
    video_duration = stream_duration(picture)
    audio_duration = stream_duration(sound)
    offset = args.audio_offset_ms

    # Keep only complete source frames inside both clips. The audio follows that
    # same interval, with its start rounded forward to the next PCM sample.
    first_frame = math.ceil(max(Fraction(0), offset) * frame_rate)
    end_frame = math.floor(min(video_duration, offset + audio_duration) * frame_rate)
    if end_frame <= first_frame:
        raise MediaError("the overlap contains no complete video frame")
    video_start = first_frame / frame_rate
    video_end = end_frame / frame_rate
    first_sample = math.ceil((video_start - offset) * SAMPLE_RATE)
    end_sample = math.floor((video_end - offset) * SAMPLE_RATE)
    frame_count = end_frame - first_frame
    expected_video = video_end - video_start
    expected_audio = Fraction(end_sample - first_sample, SAMPLE_RATE)

    with tempfile.TemporaryDirectory(prefix=".mux-av-", dir=output.parent) as scratch:
        temporary = Path(scratch) / "clip.mp4"
        run_media([
            args.ffmpeg, "-v", "error", "-nostdin", "-xerror", "-n",
            "-protocol_whitelist", "file", "-err_detect", "explode", "-f", "avi",
            "-i", str(video), "-protocol_whitelist", "file", "-err_detect", "explode",
            "-f", "wav", "-i", str(audio), "-map", "0:v:0", "-map", "1:a:0",
            "-vf", f"trim=start_pts={first_frame}:end_pts={end_frame},setpts=PTS-STARTPTS,"
                   "pad=ceil(iw/2)*2:ceil(ih/2)*2",
            "-af", f"atrim=start_sample={first_sample}:end_sample={end_sample},asetpts=PTS-STARTPTS",
            "-map_metadata", "-1", "-map_chapters", "-1",
            "-c:v", "libx264", "-preset", "fast", "-crf", "20", "-pix_fmt", "yuv420p",
            "-fps_mode", "passthrough", "-c:a", "aac", "-b:a", "48k",
            "-movflags", "+faststart", "-movie_timescale", "1000000",
            "-f", "mp4", str(temporary),
        ], MUX_TIMEOUT)
        check = probe(args.ffprobe, temporary, "mov")
        streams = check.get("streams", [])
        if len(streams) != 2:
            raise MediaError("export does not contain two streams")
        out_video = one_stream({"streams": [streams[0]]}, "video", "h264")
        out_audio = one_stream({"streams": [streams[1]]}, "audio", "aac")
        actual_video = stream_duration(out_video)
        actual_audio = stream_duration(out_audio)
        if timestamp(out_video, "nb_frames") != frame_count:
            raise MediaError("exported video frame count differs from the selected interval")
        if abs(actual_video - expected_video) > Fraction(1, 1000):
            raise MediaError("exported video duration differs from the selected interval")
        if abs(actual_audio - expected_audio) > Fraction(1, 1000):
            raise MediaError("exported audio duration differs from the selected interval")
        if out_audio.get("sample_rate") != str(SAMPLE_RATE) or out_audio.get("channels") != 1:
            raise MediaError("exported audio format differs from the expected format")
        container_duration = timestamp(check.get("format", {}), "duration")

        # Publish the complete, verified file without overwriting a concurrent writer.
        if os.name == "nt":
            temporary.rename(output)
        else:
            os.link(temporary, output)

    return {
        "output": str(output),
        "requested_audio_offset_ms": float(offset * 1000),
        "input_video_duration_s": float(video_duration),
        "input_audio_duration_s": float(audio_duration),
        "video_source_frame_range": [first_frame, end_frame],
        "audio_source_sample_range": [first_sample, end_sample],
        "source_video_fps": str(frame_rate),
        "exported_video_frames": frame_count,
        "exported_video_duration_s": float(actual_video),
        "exported_audio_duration_s": float(actual_audio),
        "exported_container_duration_s": float(container_duration),
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--video", type=Path, required=True, help="exported single-stream MJPEG AVI")
    parser.add_argument("--audio", type=Path, required=True, help="16 kHz mono signed 16-bit PCM WAV")
    parser.add_argument("--audio-offset-ms", type=offset_seconds, required=True,
                        help="audio start minus video start in milliseconds (positive when audio starts later)")
    parser.add_argument("--output", type=Path, required=True, help="new output MP4 file")
    parser.add_argument("--ffmpeg", default="ffmpeg", help="FFmpeg command or path")
    parser.add_argument("--ffprobe", default="ffprobe", help="ffprobe command or path")
    args = parser.parse_args()
    try:
        print(json.dumps(mux(args), ensure_ascii=True, indent=2))
    except (OSError, ValueError) as error:
        print(f"mux_av: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
