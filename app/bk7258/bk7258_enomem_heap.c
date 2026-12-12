/* SPDX-License-Identifier: Apache-2.0 */

#include <nuttx/config.h>
#include <nuttx/clock.h>
#include <nuttx/wqueue.h>

#include <errno.h>
#include <malloc.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <syslog.h>

struct bk7258_enomem_event_s
{
  FAR const char *site;
  size_t bytes;
  clock_t tick;
  int raw;
  uint32_t storage;
  uint32_t attempts;
};

static struct bk7258_enomem_event_s g_bk7258_enomem_first;
static struct work_s g_bk7258_enomem_work;
static uint32_t g_bk7258_enomem_claimed;
static uint32_t g_bk7258_enomem_storage;
static uint32_t g_bk7258_enomem_attempts;

void bk7258_enomem_storage_observe(bool mounted, bool leased, bool attempt)
{
  uint32_t state = 4u | (mounted ? 1u : 0u) | (leased ? 2u : 0u);

  __atomic_store_n(&g_bk7258_enomem_storage, state, __ATOMIC_RELEASE);
  if (attempt)
    {
      __atomic_add_fetch(&g_bk7258_enomem_attempts, 1, __ATOMIC_RELAXED);
    }
}

static void bk7258_enomem_sample_heap(FAR void *arg)
{
  FAR const struct bk7258_enomem_event_s *event = arg;
  struct mallinfo heap = mallinfo();
  clock_t sampled = clock_systime_ticks();

  syslog(LOG_NOTICE,
         "BKVOICE ENOMEM-FIRST site=%s raw=%d bytes=%zu "
         "event_tick=%llu sample_tick=%llu free=%u largest=%u "
         "storage=%lu attempts=%lu\n",
         event->site, event->raw, event->bytes,
         (unsigned long long)event->tick, (unsigned long long)sampled,
         heap.fordblks, heap.mxordblk, (unsigned long)event->storage,
         (unsigned long)event->attempts);
}

void bk7258_enomem_note(FAR const char *site, int raw, size_t bytes)
{
  uint32_t unclaimed = 0;
  int saved_errno;
  int ret;

  if (!__atomic_compare_exchange_n(&g_bk7258_enomem_claimed, &unclaimed, 1,
                                   false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED))
    {
      return;
    }

  /* The caller provides a string literal. Do not inspect the heap or take
   * a storage lock from an allocator failure path. The existing worker
   * queue will publish the first observation with a separate sample time.
   */

  saved_errno = errno;
  g_bk7258_enomem_first.site = site;
  g_bk7258_enomem_first.raw = raw;
  g_bk7258_enomem_first.bytes = bytes;
  g_bk7258_enomem_first.tick = clock_systime_ticks();
  g_bk7258_enomem_first.storage =
    __atomic_load_n(&g_bk7258_enomem_storage, __ATOMIC_ACQUIRE);
  g_bk7258_enomem_first.attempts =
    __atomic_load_n(&g_bk7258_enomem_attempts, __ATOMIC_RELAXED);

  ret = work_queue(HPWORK, &g_bk7258_enomem_work, bk7258_enomem_sample_heap,
                   &g_bk7258_enomem_first, 0);
  if (ret < 0)
    {
      syslog(LOG_WARNING,
             "BKVOICE ENOMEM-FIRST site=%s raw=%d bytes=%zu sampler_ret=%d\n",
             site, raw, bytes, ret);
    }

  errno = saved_errno;
}
