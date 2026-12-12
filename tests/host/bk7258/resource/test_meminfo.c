/* SPDX-License-Identifier: Apache-2.0 */

#include <assert.h>
#include <stdlib.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <nuttx/mm/mm.h>
#include <nuttx/sched.h>
#include "mm_heap/mm.h"

#include "bk7258_resource.h"
#include "bk7258_vision_core.h"
#include "bk7258_vision_meminfo.h"

static struct mm_heap_s g_heap;
struct mm_heap_s *mock_heap = &g_heap;
static clock_t g_clock;
static struct mm_allocnode_s g_nodes[] =
{
  {512, false, false}, {1024, true, false}, {256, false, false},
  {8192, false, true}, {4096, true, true}, {2048, false, true}
};
static struct tcb_s g_tasks[] =
{
  {"bkvision-rpc", 6144, 11}, {"bk7258-usbmode", 3072, 12},
  {"bk7258-rptun-rx", 2048, 13}, {"rptun", 4096, 14}
};

clock_t clock_systime_ticks(void)
{
  return g_clock;
}

bool bk7258_psram_system_heap_contains(const void *node)
{
  return ((const struct mm_allocnode_s *)node)->psram;
}

void mm_foreach(struct mm_heap_s *heap,
                void (*observe)(struct mm_allocnode_s *, void *), void *arg)
{
  assert(heap == mock_heap);
  for (size_t i = 0; i < sizeof(g_nodes) / sizeof(g_nodes[0]); i++)
    {
      observe(&g_nodes[i], arg);
    }
}

void nxsched_foreach(void (*observe)(struct tcb_s *, void *), void *arg)
{
  for (size_t i = 0; i < sizeof(g_tasks) / sizeof(g_tasks[0]); i++)
    {
      observe(&g_tasks[i], arg);
    }
}

size_t up_check_tcbstack(struct tcb_s *tcb, size_t size)
{
  assert(tcb->adj_stack_size == size);
  return size / 3;
}

static struct bkvision_rpc_response_s fetch(uint32_t client, uint32_t page,
                                             uint32_t snapshot, int expected)
{
  static uint32_t seq;
  struct bkvision_rpc_request_s request =
  {
    .magic = BKVISION_RPC_MAGIC, .version = BKVISION_RPC_VERSION,
    .command = BKVISION_RPC_MEMINFO, .session_id = client,
    .sequence = ++seq, .duration_ms = page, .reserved = snapshot
  };
  struct bkvision_rpc_response_s response;

  assert(bkvision_rpc_request_valid(&request) == (page < BKVISION_MEMINFO_PAGES));
  bkvision_rpc_make_response(&response, &request, 0);
  bkvision_meminfo_reply(&request, &response);
  assert(response.operation_status == expected);
  assert(bkvision_rpc_response_valid(&response));
  return response;
}

int bkvision_rpc_exchange(struct bkvision_rpc_request_s *request,
                          struct bkvision_rpc_response_s *response,
                          unsigned int timeout_ms)
{
  static uint32_t sequence = 100;
  assert(timeout_ms > 0);
  request->magic = BKVISION_RPC_MAGIC;
  request->version = BKVISION_RPC_VERSION;
  request->session_id = 7;
  request->sequence = ++sequence;
  bkvision_rpc_normalize_request(request);
  if (!bkvision_rpc_request_valid(request))
    {
      return -EINVAL;
    }

  bkvision_rpc_make_response(response, request, 0);
  bkvision_meminfo_reply(request, response);
  assert(bkvision_rpc_response_valid(response));
  return 0;
}

int main(void)
{
  struct bkvision_rpc_response_s a = fetch(5, 0, 0, 0);
  assert(a.width == 1792 && a.height == 768 && a.pixel_format == 512);
  assert(a.bytes_used == 768);
  uint32_t token = a.capture_sequence;

  g_nodes[3].allocated = true;
  struct bkvision_rpc_response_s b = fetch(5, 1, token, 0);
  assert(b.width == 14336 && b.height == 10240 && b.pixel_format == 8192);
  assert(b.bytes_used == 10240);

  bk7258_resource_alloc(BK7258_RESOURCE_DVP, 1024, true);
  bk7258_resource_alloc(BK7258_RESOURCE_DVP, 8192, false);
  b = fetch(5, 2, token, 0);
  assert(b.width == 0 && b.bytes_used == 0);

  a = fetch(5, 0, 0, 0);
  token = a.capture_sequence;
  b = fetch(5, 1, token, 0);
  assert(b.height == 2048 && b.pixel_format == 2048 && b.bytes_used == 2048);
  b = fetch(5, 2, token, 0);
  assert(b.width == 1024 && b.height == 1024 && b.pixel_format == 1);
  assert(b.bytes_used == 1);
  b = fetch(5, 5, token, 0);
  assert(b.width == 6144 && b.height == 2048 && b.pixel_format == 11);
  b = fetch(5, 7, token, 0);
  assert(b.width == 2048 && b.pixel_format == 13);

  fetch(6, 1, token, -ESTALE);
  fetch(5, BKVISION_MEMINFO_PAGES, token, -EINVAL);
  g_clock = 8000;
  fetch(5, 1, token, -ESTALE);
  bk7258_resource_free(BK7258_RESOURCE_DVP, 1024);
  g_nodes[3].allocated = false;
  a = fetch(5, 0, 0, 0);
  b = fetch(5, 1, a.capture_sequence, 0);
  assert(b.height == 10240 && b.bytes_used == 2048);
  b = fetch(5, 2, a.capture_sequence, 0);
  assert(b.width == 0 && b.height == 1024 && b.bytes_used == 1);

  assert(bkvision_meminfo_main() == EXIT_SUCCESS);
  puts("PASS CP command completed all nine AP snapshot pages through request normalization");
  puts("PASS heap region split, frozen pages, minima, stack and stale-token rejection");
  return 0;
}
