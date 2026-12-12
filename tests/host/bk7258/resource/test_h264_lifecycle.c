/* SPDX-License-Identifier: Apache-2.0 */

#include "bk7258_vision_core.h"
#include "bk7258_vision_h264_ram.h"
#include "bk7258_vision_protocol.h"
#include "bk7258_resource.h"

#include <assert.h>
#include <errno.h>
#include <nuttx/net/net.h>
#include <nuttx/semaphore.h>
#include <stdint.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum mode_e
{
  SUCCESS,
  NO_CONTIGUOUS_BLOCK,
  CAPTURE_FAIL,
  NO_LISTENER,
  CONNECT_TIMEOUT,
  MIDSTREAM_CLOSE,
  BAD_ACK,
  ACK_TIMEOUT
};

static enum mode_e g_mode;
static void *g_allocation;
static unsigned g_alloc_calls;
static unsigned g_frees;
static unsigned g_captures;
static unsigned g_closed;
static unsigned g_poll_count;
static size_t g_sent;
static uint8_t g_ack[16];
static clock_t g_ticks;
static char g_lan_receipt[160];

void __wrap_syslog(int priority, const char *format, ...)
{
  va_list args;
  int size;

  (void)priority;
  if (strncmp(format, "BKH264 LAN step=", sizeof("BKH264 LAN step=") - 1) == 0)
    {
      va_start(args, format);
      size = vsnprintf(g_lan_receipt, sizeof(g_lan_receipt), format, args);
      va_end(args);
      assert(size >= 0 && (size_t)size < sizeof(g_lan_receipt));
    }
}

_Static_assert(BKVISION_H264_CAPACITY == 131072, "wrong H.264 RAM budget");

void *__real_malloc(size_t size);
void __real_free(void *ptr);

void *__wrap_malloc(size_t size)
{
  assert(size == BKVISION_H264_CAPACITY && !g_allocation);
  ++g_alloc_calls;
  if (g_mode != NO_CONTIGUOUS_BLOCK)
    {
      g_allocation = __real_malloc(size);
      assert(g_allocation);
    }

  return g_allocation;
}

void __wrap_free(void *ptr)
{
  assert(ptr && ptr == g_allocation);
  ++g_frees;
  __real_free(ptr);
  g_allocation = NULL;
}

int bkvision_h264_capture_ram(uint8_t *data, size_t capacity, size_t *used,
                             uint32_t frames)
{
  assert(data == g_allocation && capacity == 131072);
  assert(frames == BKVISION_H264_FRAMES);
  ++g_captures;
  if (g_mode == CAPTURE_FAIL)
    {
      return -EIO;
    }

  /* Only the V4L2 boundary is simulated. Touch both ends of the allocation
   * so the subsequent real sender and checksum exercise a full buffer.
   */

  memset(data, 0x39, capacity);
  *used = capacity;
  return 0;
}

clock_t clock_systime_ticks(void)
{
  return g_ticks;
}

int psock_socket(int domain, int type, int protocol, struct socket *socket)
{
  (void)domain;
  (void)type;
  (void)protocol;
  assert(g_allocation);
  socket->fd = 3;
  g_sent = 0;
  return 0;
}

int psock_ioctl(struct socket *socket, int request, unsigned long arg)
{
  (void)request;
  assert(socket->fd == 3 && *(int *)(uintptr_t)arg == 1);
  return 0;
}

int psock_connect(struct socket *socket, const struct sockaddr *peer,
                  socklen_t size)
{
  (void)peer;
  (void)size;
  assert(socket->fd == 3);
  return g_mode == NO_LISTENER || g_mode == CONNECT_TIMEOUT ? -EINPROGRESS : 0;
}

int psock_getsockopt(struct socket *socket, int level, int option, void *out,
                     socklen_t *size)
{
  assert(socket->fd == 3 && level == SOL_SOCKET && option == SO_ERROR);
  assert(*size == sizeof(int) && g_mode == NO_LISTENER);
  *(int *)out = ECONNREFUSED;
  return 0;
}

ssize_t psock_send(struct socket *socket, const void *data, size_t size,
                   int flags)
{
  const uint8_t *bytes = data;

  (void)flags;
  assert(socket->fd == 3 && g_allocation);
  if (g_sent == 0)
    {
      assert(size == 28 && memcmp(bytes, "BKL1", 4) == 0);
      memcpy(g_ack, "BKA1", 4);
      memcpy(g_ack + 4, bytes + 20, 8);
      memcpy(g_ack + 12, bytes + 16, 4);
    }
  else
    {
      if (g_mode == MIDSTREAM_CLOSE)
        {
          if (g_sent == 28)
            {
              assert(data == g_allocation && size == BKVISION_H264_CAPACITY);
              g_sent += size / 2;
              return size / 2;
            }

          assert(data == (uint8_t *)g_allocation + BKVISION_H264_CAPACITY / 2);
          assert(size == BKVISION_H264_CAPACITY / 2);
          return -ECONNRESET;
        }

      assert(data == g_allocation && size == BKVISION_H264_CAPACITY);
    }

  g_sent += size;
  return size;
}

ssize_t psock_recv(struct socket *socket, void *data, size_t size, int flags)
{
  (void)flags;
  assert(socket->fd == 3 && g_sent == 28 + BKVISION_H264_CAPACITY);
  if (g_mode == ACK_TIMEOUT)
    {
      return -EAGAIN;
    }

  assert(size == sizeof(g_ack));
  if (g_mode == BAD_ACK)
    {
      g_ack[15] ^= 1;
    }

  memcpy(data, g_ack, size);
  return size;
}

int psock_close(struct socket *socket)
{
  assert(socket->fd == 3 && g_allocation);
  assert(g_poll_count == 0);
  socket->fd = -1;
  ++g_closed;
  return 0;
}

int psock_poll(struct socket *socket, struct pollfd *fd, bool setup)
{
  assert(socket->fd == 3);
  if (setup)
    {
      ++g_poll_count;
      if (g_mode == NO_LISTENER)
        {
          fd->revents = POLLOUT;
        }
    }
  else
    {
      assert(g_poll_count == 1);
      --g_poll_count;
    }

  return 0;
}

void poll_default_cb(struct pollfd *fd)
{
  (void)fd;
}

int nxsem_init(sem_t *sem, int shared, unsigned value)
{
  assert(!shared && !value);
  *sem = 0;
  return 0;
}

int nxsem_destroy(sem_t *sem)
{
  assert(!*sem);
  return 0;
}

int nxsem_tickwait_uninterruptible(sem_t *sem, clock_t budget)
{
  assert(!*sem && (g_mode == ACK_TIMEOUT || g_mode == CONNECT_TIMEOUT));
  assert(budget == 10000);
  g_ticks += budget;
  return -ETIMEDOUT;
}

static void attempt(enum mode_e mode, int expected, unsigned captured,
                    unsigned closed, unsigned freed)
{
  static uint32_t sequence;
  struct bkvision_rpc_request_s request =
  {
    .command = BKVISION_RPC_H264_LAN_PUSH,
    .session_id = 1,
    .sequence = ++sequence,
    .duration_ms = 0xc0a80102,
    .reserved = 9988
  };
  struct bkvision_rpc_response_s response;
  unsigned allocs = g_alloc_calls;
  unsigned captures = g_captures;
  unsigned closes = g_closed;
  unsigned frees = g_frees;
  clock_t start = g_ticks;

  g_mode = mode;
  bkvision_rpc_make_response(&response, &request, 0);
  bkvision_h264_request(&request, &response);
  assert(!bkvision_h264_buffered() && !g_allocation);
  assert(g_alloc_calls - allocs == 1 && g_captures - captures == captured);
  assert(g_closed - closes == closed && g_frees - frees == freed);
  assert(response.operation_status == expected);
  if (expected == 0)
    {
      assert(response.command == BKVISION_RPC_H264_LAN_SENT);
      assert(response.bytes_used == BKVISION_H264_CAPACITY);
    }

  printf("mode=%d status=%d request=131072 capture=%u close=%u free=%u elapsed=%ld\n",
         mode, expected, captured, closed, freed, (long)(g_ticks - start));
}

static void ram_release(void)
{
  struct bkvision_rpc_request_s request =
  {
    .command = BKVISION_RPC_H264_BEGIN, .session_id = 8, .sequence = 11
  };
  struct bkvision_rpc_response_s response;

  g_mode = SUCCESS;
  bkvision_rpc_make_response(&response, &request, 0);
  bkvision_h264_request(&request, &response);
  assert(bkvision_h264_buffered() && response.capture_sequence == 11);
  request.command = BKVISION_RPC_H264_RELEASE;
  request.reserved = 9;
  bkvision_h264_request(&request, &response);
  assert(bkvision_h264_buffered() && response.operation_status == -ESTALE);
  request.reserved = 11;
  bkvision_h264_request(&request, &response);
  assert(!bkvision_h264_buffered() && response.command == BKVISION_RPC_H264_DONE);
  puts("RAM release rejects wrong identity and frees matching session");

  request.command = BKVISION_RPC_H264_BEGIN;
  request.reserved = 0;
  bkvision_h264_request(&request, &response);
  assert(bkvision_h264_buffered());
  g_ticks += 14999;
  bkvision_h264_expire();
  assert(bkvision_h264_buffered());
  ++g_ticks;
  bkvision_h264_expire();
  assert(!bkvision_h264_buffered());
  puts("abandoned RAM transfer expires at the existing 15000 ms limit");
}

static void test_lan_failure_receipt(void)
{
  static const char suffix[] = " session=00000001 sequence=00000001\n";
  size_t length;

  g_lan_receipt[0] = '\0';
  attempt(MIDSTREAM_CLOSE, -ECONNRESET, 1, 1, 1);
  assert(strncmp(g_lan_receipt, "BKH264 LAN step=payload ",
                 sizeof("BKH264 LAN step=payload ") - 1) == 0);
  assert(memcmp(g_ack + 4, "\0\0\0\1\0\0\0\1", 8) == 0);
  length = strlen(g_lan_receipt);
  assert(length >= sizeof(suffix) - 1);
  assert(strcmp(g_lan_receipt + length - (sizeof(suffix) - 1), suffix) == 0);
  printf("%s", g_lan_receipt);
}

int main(int argc, char *argv[])
{
  if (argc == 2 && strcmp(argv[1], "--lan-receipt") == 0)
    {
      test_lan_failure_receipt();
      return 0;
    }

  assert(argc == 1);
  for (unsigned int i = 0; i < 20; i++)
    {
      struct bk7258_resource_pool_s pools[BK7258_RESOURCE_POOLS];

      attempt(NO_CONTIGUOUS_BLOCK, -ENOMEM, 0, 0, 0);
      attempt(SUCCESS, 0, 1, 1, 1);
      attempt(CAPTURE_FAIL, -EIO, 1, 0, 1);
      attempt(NO_LISTENER, -ECONNREFUSED, 1, 1, 1);
      attempt(CONNECT_TIMEOUT, -ETIMEDOUT, 1, 1, 1);
      attempt(MIDSTREAM_CLOSE, -ECONNRESET, 1, 1, 1);
      attempt(BAD_ACK, -EBADMSG, 1, 1, 1);
      attempt(ACK_TIMEOUT, -ETIMEDOUT, 1, 1, 1);
      attempt(SUCCESS, 0, 1, 1, 1);
      ram_release();
      attempt(SUCCESS, 0, 1, 1, 1);
      bk7258_resource_read(pools);
      assert(pools[BK7258_RESOURCE_H264].bytes == 0);
      assert(pools[BK7258_RESOURCE_H264].buffers == 0);
      assert(pools[BK7258_RESOURCE_H264].peak == BKVISION_H264_CAPACITY);
      assert(pools[BK7258_RESOURCE_H264].failures == i + 1);
      assert(pools[BK7258_RESOURCE_H264].frames ==
             (i + 1) * 10 * BKVISION_H264_FRAMES);
      printf("ROUND %u/20 outstanding=0 peak=%u failures=%u frames=%u\n",
             i + 1, pools[BK7258_RESOURCE_H264].peak,
             pools[BK7258_RESOURCE_H264].failures,
             pools[BK7258_RESOURCE_H264].frames);
    }

  assert(g_alloc_calls == g_frees + 20u);
  return 0;
}
