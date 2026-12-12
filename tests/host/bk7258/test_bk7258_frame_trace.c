/* SPDX-License-Identifier: Apache-2.0 */

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>

#include <nuttx/fs/fs.h>
#include <nuttx/kmalloc.h>
#include <nuttx/mutex.h>

#include "bk7258_vision_frame_trace.h"
#include "bk7258_vision_core.h"

static const struct file_operations *g_trace_ops;
static unsigned int g_live_allocations;
static unsigned int g_register_calls;
static bool g_fail_alloc;
static bool g_fail_lock;
static bool g_wrong_page;
static bool g_long_page;
static unsigned int g_rpc_calls;

int bkvision_main(int argc, char **argv);

clock_t clock_systime_ticks(void)
{
  return g_rpc_calls;
}

int bkvision_rpc_exchange(struct bkvision_rpc_request_s *request,
                          struct bkvision_rpc_response_s *response,
                          unsigned int timeout_ms)
{
  struct bkvision_rpc_trace_page_s *page = &response->trace;
  int copied;

  assert(timeout_ms == 1000u);
  assert(request->command == BKVISION_RPC_TRACE_READ);
  request->magic = BKVISION_RPC_MAGIC;
  request->version = BKVISION_RPC_VERSION;
  request->session_id = 1u;
  request->sequence = ++g_rpc_calls;
  assert(bkvision_rpc_request_valid(request));
  bkvision_rpc_make_response(response, request, 0);
  copied = bkvision_frame_trace_copy(request->duration_ms, request->reserved,
                                    request->trace_offset, page->data,
                                    sizeof(page->data), &page->total);
  if (copied < 0)
    {
      response->operation_status = copied;
      return 0;
    }

  response->operation_status = 0;
  response->flags = BKVISION_FLAG_TRACE;
  page->session = request->duration_ms;
  page->sequence = request->reserved;
  page->offset = request->trace_offset;
  page->length = copied;
  assert(bkvision_rpc_response_valid(response));
  if (g_wrong_page)
    {
      page->sequence++;
    }

  if (g_long_page)
    {
      page->length++;
    }

  return 0;
}

void *kmm_malloc(size_t size)
{
  void *result;

  if (g_fail_alloc)
    {
      return NULL;
    }

  result = malloc(size);
  assert(result != NULL);
  g_live_allocations++;
  return result;
}

void *kmm_zalloc(size_t size)
{
  void *result = kmm_malloc(size);
  if (result != NULL)
    {
      memset(result, 0, size);
    }

  return result;
}

void kmm_free(void *ptr)
{
  if (ptr != NULL)
    {
      assert(g_live_allocations > 0);
      g_live_allocations--;
      free(ptr);
    }
}

int nxmutex_lock(mutex_t *lock)
{
  return g_fail_lock ? -EAGAIN : -pthread_mutex_lock(lock);
}

int nxmutex_unlock(mutex_t *lock)
{
  return -pthread_mutex_unlock(lock);
}

int register_driver(const char *path, const struct file_operations *fops,
                    mode_t mode, void *priv)
{
  assert(strcmp(path, "/dev/bkvision-frame-trace") == 0);
  assert(mode == 0400 && priv == NULL);
  if (++g_register_calls == 1)
    {
      return -EAGAIN;
    }

  g_trace_ops = fops;
  return 0;
}

static void finish_read(struct file *file, FILE *out, size_t chunk)
{
  char data[128];
  ssize_t count;

  assert(chunk <= sizeof(data));
  do
    {
      count = g_trace_ops->read(file, data, chunk);
      assert(count >= 0 && (size_t)count <= chunk);
      assert(fwrite(data, 1, (size_t)count, out) == (size_t)count);
    }
  while (count > 0);

  assert(fclose(out) == 0);
  assert(g_trace_ops->close(file) == 0);
  assert(file->f_priv == NULL);
}

int main(int argc, char *argv[])
{
  struct timeval stamp = { .tv_sec = 1, .tv_usec = 200 };
  struct file first = { .f_oflags = O_RDONLY };
  struct file second = { .f_oflags = O_RDONLY };
  struct file write_only = { .f_oflags = O_WRONLY };
  struct bkvision_frame_trace_s *trace;
  FILE *out;
  char data[13];
  uint32_t total = 0;
  char *good[] = {"bkvision", "frame-trace", "00000033", "00000044", NULL};
  char *old[] = {"bkvision", "frame-trace", "00000011", "00000022", NULL};
  struct bkvision_rpc_request_s request =
  {
    .magic = BKVISION_RPC_MAGIC, .version = BKVISION_RPC_VERSION,
    .command = BKVISION_RPC_TRACE_READ, .session_id = 1, .sequence = 1,
    .duration_ms = 0x33, .reserved = 0x44,
  };

  assert(argc == 3);
  assert(bkvision_frame_trace_register() == -EAGAIN);
  assert(bkvision_frame_trace_register() == 0);
  assert(bkvision_frame_trace_register() == 0);
  assert(g_register_calls == 2 && g_trace_ops != NULL);
  assert(g_trace_ops->open(&write_only) == -EACCES);
  assert(g_trace_ops->open(&first) == -ENODATA);
  assert(bkvision_frame_trace_copy(0x11, 0x22, 0, data, sizeof(data),
                                   &total) == -ENODATA);
  assert(g_live_allocations == 0 && total == 0);

  trace = bkvision_frame_trace_begin(0x11, 0x22);
  assert(trace != NULL);
  bkvision_frame_trace_add(trace, 7, &stamp);
  stamp.tv_usec = 1000000;
  bkvision_frame_trace_add(trace, 9, &stamp);
  assert(bkvision_frame_trace_finish(trace, true, 3, 501) == 0);
  assert(g_live_allocations == 1);

  g_fail_alloc = true;
  assert(g_trace_ops->open(&first) == -ENOMEM);
  g_fail_alloc = false;
  g_fail_lock = true;
  assert(g_trace_ops->open(&first) == -EAGAIN);
  g_fail_lock = false;
  assert(g_live_allocations == 1);
  assert(g_trace_ops->open(&first) == 0);
  assert(g_live_allocations == 2);

  out = fopen(argv[1], "wb");
  assert(out != NULL);
  first.f_pos = -1;
  assert(g_trace_ops->read(&first, data, sizeof(data)) == -EINVAL);
  first.f_pos = 0;
  assert(g_trace_ops->read(&first, data, 0) == 0 && first.f_pos == 0);
  assert(g_trace_ops->read(&first, data, sizeof(data)) == sizeof(data));
  assert(fwrite(data, 1, sizeof(data), out) == sizeof(data));

  /* Replace the published snapshot between two reads of the first file. */

  trace = bkvision_frame_trace_begin(0x33, 0x44);
  assert(trace != NULL);
  for (unsigned int i = 0; i <= BKVISION_FRAME_TRACE_DEPTH; i++)
    {
      stamp.tv_usec = 1000 * i;
      bkvision_frame_trace_add(trace, i, &stamp);
    }

  assert(bkvision_frame_trace_finish(trace, true,
                                      BKVISION_FRAME_TRACE_DEPTH + 1,
                                      2000) == 0);
  assert(g_live_allocations == 2);

  finish_read(&first, out, 19);
  assert(g_live_allocations == 1);

  trace = bkvision_frame_trace_begin(0x55, 0x66);
  assert(trace != NULL);
  assert(bkvision_frame_trace_finish(trace, false, 0, 0) == 0);
  assert(g_live_allocations == 1);

  g_fail_lock = true;
  trace = bkvision_frame_trace_begin(0x77, 0x88);
  assert(trace != NULL);
  assert(bkvision_frame_trace_finish(trace, true, 1, 1) == -EAGAIN);
  g_fail_lock = false;
  assert(g_live_allocations == 1);

  assert(g_trace_ops->open(&second) == 0);
  out = fopen(argv[2], "wb");
  assert(out != NULL);
  finish_read(&second, out, 113);
  assert(g_live_allocations == 1);
  assert(bkvision_rpc_request_valid(&request));
  request.trace_offset = 1;
  assert(!bkvision_rpc_request_valid(&request));
  request.trace_offset = BKVISION_TRACE_MAX_BYTES;
  assert(!bkvision_rpc_request_valid(&request));
  assert(bkvision_frame_trace_copy(0x33, 0x44, BKVISION_TRACE_MAX_BYTES,
                                   data, sizeof(data), &total) == -ERANGE);
  assert(bkvision_frame_trace_copy(0x11, 0x22, 0, data, sizeof(data),
                                   &total) == -ESTALE);
  assert(bkvision_main(4, old) == EXIT_FAILURE);
  g_wrong_page = true;
  assert(bkvision_main(4, good) == EXIT_FAILURE);
  g_wrong_page = false;
  g_long_page = true;
  assert(bkvision_main(4, good) == EXIT_FAILURE);
  g_long_page = false;
  g_fail_alloc = true;
  assert(bkvision_main(4, good) == EXIT_SUCCESS);
  assert(g_rpc_calls == 3 +
         (BKVISION_TRACE_MAX_BYTES + BKVISION_TRACE_PAGE_BYTES - 1) /
         BKVISION_TRACE_PAGE_BYTES);
  assert(g_live_allocations == 1);
  puts("registration, read-only access, failure cleanup and pinned snapshot: PASS");
  return 0;
}
