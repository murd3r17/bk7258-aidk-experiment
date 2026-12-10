from pathlib import Path
import subprocess
import tempfile
import sys

source = Path(sys.argv[1]).read_text()
begin = source.index("#define BKCAPTURE_RATE ")
end = source.index("static int product_voice_capture_validation", begin)
prefix = r'''
#include <assert.h>
#include <errno.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdlib.h>
#define CONFIG_BK7258_AUDIO_CAPTURE_WAV 1
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#define LOG_NOTICE 5
#define LOG_WARNING 4
typedef struct { unsigned int sample, reads; } audio_capture_t;
static audio_capture_t capture;
static unsigned int opens, aborts, closes, cleanups, reads[2], mode;
static uint64_t now;
static unsigned int stored;
static int injected_store_error;
static int bk7258_capture_wav_sd_store(const int16_t *samples, size_t count,
                                       unsigned int session)
{
  assert(aborts == closes && closes == cleanups);
  assert(session == stored && count == 3200);
  assert(samples[0] == 150 && samples[1] == -32768);
  assert(samples[100] != 0 && samples[3199] != 0);
  stored++;
  return injected_store_error ? -ENOSPC : 0;
}
static void syslog(int level, const char *format, ...)
{
  (void)level;
  (void)format;
}
static uint64_t bkvoice_config_now_ms(void *opaque)
{
  (void)opaque;
  return now;
}
static audio_capture_t *audio_capture_open_local(void *unused, unsigned int rate,
                                                 int channels, int bits)
{
  assert(unused == NULL && rate == 16000 && channels == 1 && bits == 16);
  opens++;
  memset(&capture, 0, sizeof(capture));
  return &capture;
}
static int audio_capture_start(audio_capture_t *cap)
{ assert(cap == &capture); return 0; }
static int audio_capture_read_local(audio_capture_t *cap, int16_t *payload,
                                    size_t capacity, uint64_t *first)
{
  assert(cap == &capture && capacity > 0 && capacity <= 640 &&
         capacity % 2 == 0 && capacity / 2 <= 3200 - cap->sample);
  cap->reads++;
  now += 7;
  if (mode == 1 && cap->reads == 2) { return 3; }
  if (mode == 4) { return (int)capacity + 2; }
  if (mode == 5) { now += 2000; return -EAGAIN; }
  *first = cap->sample + ((mode == 2 && cap->reads == 1) ? 1 : 0);
  size_t count = mode == 0 || mode == 3 ? 93 + cap->reads % 7 : 320;
  if (count > capacity / 2) { count = capacity / 2; }
  for (size_t i = 0; i < count; i++) { payload[i] = i % 2 ? -32768 : 150; }
  cap->sample += count;
  return (int)(count * 2);
}
static int audio_capture_abort(audio_capture_t *cap)
{ assert(cap == &capture); aborts++; return 0; }
static int audio_capture_close(audio_capture_t *cap)
{
  assert(cap == &capture);
  if (mode == 0 || mode == 3) { assert(cap->sample == 3200); }
  reads[closes++] = cap->reads;
  return mode == 3 ? -EIO : 0;
}
static int audio_capture_cleanup(int timeout)
{ assert(timeout == 2000); cleanups++; return 0; }
'''
suffix = r'''
int main(void)
{
  for (mode = 0; mode <= 5; mode++)
    {
      opens = aborts = closes = cleanups = stored = 0;
      injected_store_error = mode == 0;
      now = 1;
      int result = product_capture_validation();
      const int expected[] = {0, -EPROTO, -EPROTO, -EIO, -EPROTO, -ETIMEDOUT};
      assert(result == expected[mode]);
      assert(opens == aborts && aborts == closes && closes == cleanups);
      assert(opens == (mode == 0 ? 2u : 1u));
      assert(stored == (mode == 0 ? 2u : 0u));
      if (mode == 0) { assert(reads[0] > 10 && reads[0] == reads[1]); }
    }
  puts("BKWAV capture integration: PASS (exact PCM export after cleanup and storage failure isolation)");
  return 0;
}
'''
with tempfile.TemporaryDirectory() as directory:
    temporary = Path(directory)
    harness = temporary / "test.c"
    program = temporary / "test"
    harness.write_text(prefix + source[begin:end] + suffix)
    subprocess.run(["cc", "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-fsanitize=undefined", str(harness), "-o", str(program)], check=True)
    subprocess.run([str(program)], check=True)
