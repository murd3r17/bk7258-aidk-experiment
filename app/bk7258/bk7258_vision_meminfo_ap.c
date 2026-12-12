/* SPDX-License-Identifier: Apache-2.0 */

#include <nuttx/config.h>
#include <nuttx/arch.h>
#include <nuttx/clock.h>
#include <nuttx/mm/mm.h>
#include <nuttx/sched.h>

#include <errno.h>
#include <stdint.h>
#include <string.h>

#include "mm_heap/mm.h"
#include <arch/chip/bk7258_psram.h>
#include <arch/chip/bk7258_resource.h>
#include "bk7258_vision_meminfo.h"

#define MEMINFO_TTL_MS   8000u
#define MEMINFO_TASKS    4
#define HEAP_AREAS       2

struct heap_sample_s
{
  uint32_t total;
  uint32_t free;
  uint32_t largest;
};

struct stack_sample_s
{
  uint32_t size;
  uint32_t used;
  uint32_t pid;
  bool ambiguous;
};

struct resource_sample_s
{
  struct heap_sample_s heap[HEAP_AREAS];
  struct bk7258_resource_pool_s pools[BK7258_RESOURCE_POOLS];
  struct stack_sample_s stack[MEMINFO_TASKS];
};

/* Only the AP Vision worker creates and serves snapshots. */
static struct resource_sample_s g_snapshot;
static uint32_t g_minimum[HEAP_AREAS] = {UINT32_MAX, UINT32_MAX};
static uint32_t g_session;
static uint32_t g_token;
static clock_t g_sampled;

static void sample_node(struct mm_allocnode_s *node, void *arg)
{
  struct resource_sample_s *sample = arg;
  unsigned int index = bk7258_psram_system_heap_contains(node) ? 1u : 0u;
  struct heap_sample_s *heap = &sample->heap[index];
  uint32_t size = MM_SIZEOF_NODE(node);

  heap->total += size;
  if (!MM_NODE_IS_ALLOC(node))
    {
      heap->free += size;
      if (size > heap->largest)
        {
          heap->largest = size;
        }
    }
}

#if defined(CONFIG_STACK_COLORATION) && CONFIG_TASK_NAME_SIZE > 0
static void sample_stack(struct tcb_s *tcb, void *arg)
{
  static const char *const names[MEMINFO_TASKS] =
  {
    "bkvision-rpc", "bk7258-usbmode", "bk7258-rptun-rx", "rptun"
  };
  struct resource_sample_s *sample = arg;

  for (unsigned int i = 0; i < MEMINFO_TASKS; i++)
    {
      if (strcmp(tcb->name, names[i]) != 0)
        {
          continue;
        }

      struct stack_sample_s *stack = &sample->stack[i];
      if (stack->size != 0)
        {
          stack->ambiguous = true;
        }
      else if (tcb->adj_stack_size > 0)
        {
          stack->pid = (uint32_t)tcb->pid;
          stack->size = tcb->adj_stack_size;
          stack->used = up_check_tcbstack(tcb, tcb->adj_stack_size);
        }

      return;
    }
}
#endif

static void sample_snapshot(void)
{
  memset(&g_snapshot, 0, sizeof(g_snapshot));
  /* Unlike mallinfo(), the existing walker does not drain delayed frees.
   * Count its actual allocator nodes using the SDK's PSRAM region mapping.
   * The walker locks each region separately, so this is not a simultaneous
   * cross-region allocation barrier.
   */

  if (USR_HEAP != NULL)
    {
      mm_foreach(USR_HEAP, sample_node, &g_snapshot);
    }

  for (unsigned int i = 0; i < HEAP_AREAS; i++)
    {
      struct heap_sample_s *h = &g_snapshot.heap[i];
      if (h->total != 0 && h->free < g_minimum[i])
        {
          g_minimum[i] = h->free;
        }
    }

  bk7258_resource_read(g_snapshot.pools);
#if defined(CONFIG_STACK_COLORATION) && CONFIG_TASK_NAME_SIZE > 0
  nxsched_foreach(sample_stack, &g_snapshot);
#endif
  g_sampled = clock_systime_ticks();
}

void bkvision_meminfo_reply(const struct bkvision_rpc_request_s *request,
                            struct bkvision_rpc_response_s *response)
{
  unsigned int page = request->duration_ms;

  if (page >= BKVISION_MEMINFO_PAGES)
    {
      response->operation_status = -EINVAL;
      return;
    }

  if (page == 0)
    {
      sample_snapshot();
      g_session = request->session_id;
      g_token = request->sequence;
    }
  else if (request->session_id != g_session || request->reserved != g_token ||
           clock_systime_ticks() - g_sampled >= MSEC2TICK(MEMINFO_TTL_MS))
    {
      response->operation_status = -ESTALE;
      return;
    }

  response->command = BKVISION_RPC_MEMINFO_DATA;
  response->operation_status = 0;
  response->capture_sequence = g_token;
  response->flags = page;

  if (page < HEAP_AREAS)
    {
      const struct heap_sample_s *h = &g_snapshot.heap[page];
      response->width = h->total;
      response->height = h->free;
      response->pixel_format = h->largest;
      response->bytes_used = g_minimum[page];
    }
  else if (page < HEAP_AREAS + BK7258_RESOURCE_POOLS)
    {
      const struct bk7258_resource_pool_s *p =
        &g_snapshot.pools[page - HEAP_AREAS];
      response->width = p->bytes;
      response->height = p->peak;
      response->pixel_format = p->buffers;
      response->bytes_used = p->failures;
      response->reserved[0] = p->frames;
    }
  else
    {
      const struct stack_sample_s *s =
        &g_snapshot.stack[page - HEAP_AREAS - BK7258_RESOURCE_POOLS];
      if (!s->ambiguous)
        {
          response->width = s->size;
          response->height = s->used;
          response->pixel_format = s->pid;
        }
    }
}
