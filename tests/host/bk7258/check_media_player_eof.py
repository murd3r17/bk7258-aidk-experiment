"""Compile openvela media_player_proc_dat against deterministic queue states."""
from pathlib import Path
import subprocess
import sys
import tempfile

source = Path(sys.argv[1]).read_text()
proc = source[source.index("static int media_player_proc_dat("):
              source.index("static int media_player_seek(", source.index("static int media_player_proc_dat("))]
stub = r"""
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
typedef struct {
    int audio_output_state, mutex, offload, state, pending_stop;
} MediaPlayerContext;
static int empty, calls, errors, op_result, completions;
#define AVERROR(x) (-(x))
#define AVERROR_EOF -100
#define AVERROR_EXIT -101
#define MEDIA_AUDIO_OUTPUT_STARTING 1
#define MEDIA_AUDIO_OUTPUT_STARTED 2
#define MEDIA_AUDIO_OUTPUT_XRUN 4
#define MEDIA_PLAYER_STATE_COMPLETED 5
#define media_player_dec_frames(ctx) AVERROR_EOF
#define media_player_read_frame(ctx) AVERROR_EOF
#define media_player_loop(ctx) AVERROR_EOF
#define media_player_is_queue_empty(ctx) empty
#define media_player_event_cb(...) (++completions)
#define media_player_stop(ctx) 0
#define pthread_mutex_lock(p) assert(++*(p) == 1)
#define pthread_mutex_unlock(p) assert(--*(p) == 0)
#define media_player_start_audio(ctx) (calls++, op_result)
#define media_player_resume_audio(ctx, force) (calls++, op_result)
#define MEDIA_ERR(...) (++errors)
"""
cases = r"""
int main(void) {
    MediaPlayerContext c = {0};
    for (int state = 0; state <= 2; state += 2) {
        c.audio_output_state = state;
        assert(media_player_proc_dat(&c) == AVERROR_EOF);
        assert(!c.mutex && !calls && !errors && !completions);
        assert(c.audio_output_state == state);
    }
    for (int state = 1; state <= 4; state *= 4) {
        c.audio_output_state = state;
        calls = errors = op_result = 0;
        assert(media_player_proc_dat(&c) == 0);
        assert(!c.mutex && calls == 1 && !errors && c.audio_output_state == 2);
        c.audio_output_state = state;
        op_result = -EIO;
        assert(media_player_proc_dat(&c) == -EIO);
        assert(!c.mutex && calls == 2 && errors == 1);
    }
    empty = 1;
    assert(media_player_proc_dat(&c) == 0);
    assert(completions == 1 && c.state == 5);
}
"""
with tempfile.TemporaryDirectory() as tmp:
    test = Path(tmp) / "check.c"
    test.write_text(stub + proc + cases)
    exe = test.with_suffix("")
    subprocess.run(["cc", "-std=c11", "-Wall", "-Werror", str(test), "-o", str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
print("PASS: draining, video-only, start, resume, real failures and completion")
