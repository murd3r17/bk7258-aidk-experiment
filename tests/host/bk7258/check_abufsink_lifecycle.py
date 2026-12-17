"""Exercise the actual openvela FFmpeg sink activation with a queued tail."""
from pathlib import Path
import subprocess
import sys
import tempfile

source = Path(sys.argv[1]).read_text()
activate = source[source.index("static int abufsink_activate("):
                  source.index("static int abufsink_set_parameter(")]
stub = r"""
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
typedef struct { int pending, eof; } AVFilterLink;
typedef struct {
    int nb_inputs, on_event_cb, sample_rate, sample_fmt, frame_size;
    struct {int nb_channels;} ch_layout;
    void *mix;
} ABufSinkPriv;
typedef struct {ABufSinkPriv *priv; AVFilterLink **inputs;} AVFilterContext;
static int writes, errors, requests, outputs, frees, fail_alloc, write_error;
#define AVERROR(x) (-(x))
#define AVERROR_EOF -100
#define av_log(...) (++errors)
#define ff_inlink_check_available_frame(l) ((l)->pending)
#define ff_amix_alloc(...) (fail_alloc ? NULL : (void*)1)
#define ff_amix_set_frame_size(...) ((void)0)
#define ff_amix_input_empty(...) true
#define ff_filter_set_ready(...) ((void)0)
#define request_frame(ctx) (++requests)
#define output_frame(ctx) (++outputs)
#define ff_amix_free(m) (frees += !!(m))
static int ff_amix_input_write(void *m, AVFilterLink *l) {
    writes++;
    if (!m || !l) return -EINVAL;
    l->pending = 0;
    return write_error;
}
static void ff_inlink_set_status(AVFilterLink *l, int status) {
    assert(status == AVERROR_EOF);
    l->pending = 0;
    l->eof = 1;
}
"""
cases = r"""
int main(void) {
    AVFilterLink a = {1}, b = {1}, *links[] = {&a, &b};
    ABufSinkPriv s = {.nb_inputs=2};
    AVFilterContext ctx = {&s, links};
    assert(abufsink_activate(&ctx) == 0);
    if (errors || writes || outputs || requests || !a.eof || !b.eof) return 1;
    a.eof = b.eof = 0;
    s.on_event_cb = 1;
    a.pending = 1;
    fail_alloc = 1;
    assert(abufsink_activate(&ctx) == -ENOMEM);
    fail_alloc = 0;
    assert(abufsink_activate(&ctx) == 0 && writes == 1 && s.mix);
    assert(requests == 1 && outputs == 1 && !errors);
    write_error = -EINVAL;
    b.pending = 1;
    assert(abufsink_activate(&ctx) == 0 && errors == 1);
    s.on_event_cb = 0;
    assert(abufsink_activate(&ctx) == 0 && !s.mix && frees == 1);
    a.pending = 1;
    assert(abufsink_activate(&ctx) == 0 && !a.pending && errors == 1);
    puts("ABUFSINK_LIFECYCLE_PASS");
}
"""
with tempfile.TemporaryDirectory() as temp:
    exe = Path(temp) / "sink"
    subprocess.run(["cc", "-std=c11", "-x", "c", "-", "-o", exe],
                   input=stub + activate + cases, text=True, check=True)
    subprocess.run([exe], check=True)
