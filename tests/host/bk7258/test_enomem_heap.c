/* SPDX-License-Identifier: Apache-2.0 */

#include <assert.h>
#include <errno.h>
#include <malloc.h>
#include <nuttx/wqueue.h>
#include <stdbool.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

void bk7258_enomem_note(const char *site, int raw, size_t bytes);
void bk7258_enomem_storage_observe(bool mounted, bool leased, bool attempt);

static void (*g_worker)(void *);
static void *g_arg;
static int g_queue_return;
static unsigned int g_probes;
static unsigned int g_queued;
static clock_t g_tick = 40;
static char g_log[512];

clock_t clock_systime_ticks(void)
{
  return g_tick;
}

struct mallinfo mallinfo(void)
{
  ++g_probes;
  return (struct mallinfo){1000, 638};
}

int work_queue(int qid, struct work_s *work, void (*worker)(void *),
               void *arg, clock_t delay)
{
  assert(qid == HPWORK && work && delay == 0);
  ++g_queued;
  errno = EAGAIN;
  if (g_queue_return == 0)
    {
      g_worker = worker;
      g_arg = arg;
    }

  return g_queue_return;
}

void syslog(int priority, const char *format, ...)
{
  va_list args;
  (void)priority;
  va_start(args, format);
  vsnprintf(g_log, sizeof(g_log), format, args);
  va_end(args);
}

int main(int argc, char **argv)
{
  bool queue_fails = argc == 2 && strcmp(argv[1], "unavailable") == 0;
  g_queue_return = queue_fails ? -EAGAIN : 0;
  bk7258_enomem_storage_observe(false, true, true);
  bk7258_enomem_storage_observe(false, true, true);
  errno = ENOMEM;
  bk7258_enomem_note("fatfs_alloc", -ENOMEM, 4096);
  assert(errno == ENOMEM);
  assert(g_queued == 1);
  assert(g_probes == 0);
  bk7258_enomem_storage_observe(true, false, true);
  bk7258_enomem_note("unqlite_alloc", -ENOMEM, 2048);
  assert(g_queued == 1);
  assert(g_probes == 0);
  if (queue_fails)
    {
      assert(!g_worker);
      assert(strstr(g_log, "site=fatfs_alloc raw=-12 bytes=4096 sampler_ret=-11"));
    }
  else
    {
      assert(g_worker);
      assert(g_log[0] == '\0');
      g_tick = 43;
      g_worker(g_arg);
      assert(g_probes == 1);
      assert(strstr(g_log, "site=fatfs_alloc raw=-12 bytes=4096"));
      assert(strstr(g_log, "event_tick=40 sample_tick=43 free=1000 largest=638"));
      assert(strstr(g_log, "storage=6 attempts=2"));
    }

  puts(g_log);
  return 0;
}
