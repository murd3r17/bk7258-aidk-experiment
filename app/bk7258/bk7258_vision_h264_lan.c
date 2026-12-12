/* SPDX-License-Identifier: Apache-2.0 */

#include <nuttx/config.h>

#include "bk7258_vision_h264_lan.h"
#include "bk7258_vision_protocol.h"

#include <errno.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdbool.h>
#include <string.h>
#include <sys/ioctl.h>
#include <syslog.h>

#include <nuttx/clock.h>
#include <nuttx/net/net.h>
#include <nuttx/semaphore.h>

#define H264_LAN_TIMEOUT_MS 10000
#define H264_LAN_HEADER_BYTES 28
#define H264_LAN_ACK_BYTES 16

static void put32(uint8_t *out, uint32_t value)
{
  out[0] = value >> 24;
  out[1] = value >> 16;
  out[2] = value >> 8;
  out[3] = value;
}

static clock_t remaining(clock_t start)
{
  clock_t elapsed = clock_systime_ticks() - start;
  clock_t limit = MSEC2TICK(H264_LAN_TIMEOUT_MS);

  return elapsed < limit ? limit - elapsed : 0;
}

static int wait_ready(struct socket *socket, short events, clock_t start)
{
  struct pollfd pollfd = {0};
  clock_t wait = remaining(start);
  sem_t signal;
  int ret;

  if (wait == 0)
    {
      return -ETIMEDOUT;
    }

  ret = nxsem_init(&signal, 0, 0);
  if (ret < 0)
    {
      return ret;
    }

  pollfd.fd = -1;
  pollfd.events = events;
  pollfd.arg = &signal;
  pollfd.cb = poll_default_cb;
  ret = psock_poll(socket, &pollfd, true);
  if (ret == 0)
    {
      int cleanup;

      if (pollfd.revents == 0)
        {
          wait = remaining(start);
          ret = wait != 0 ? nxsem_tickwait_uninterruptible(&signal, wait) :
                            -ETIMEDOUT;
        }

      cleanup = psock_poll(socket, &pollfd, false);
      if (ret == 0 && cleanup < 0)
        {
          ret = cleanup;
        }
    }

  (void)nxsem_destroy(&signal);
  if (ret == 0 && remaining(start) == 0)
    {
      ret = -ETIMEDOUT;
    }

  return ret;
}

static int send_all(struct socket *socket, const uint8_t *data, size_t size,
                    clock_t start)
{
  while (size != 0)
    {
      ssize_t count;

      if (remaining(start) == 0)
        {
          return -ETIMEDOUT;
        }

      count = psock_send(socket, data, size, 0);
      if (count > 0)
        {
          size -= count;
          data += count;
        }
      else if (count == -EAGAIN || count == -EWOULDBLOCK)
        {
          int ready = wait_ready(socket, POLLOUT, start);

          if (ready < 0)
            {
              return ready;
            }
        }
      else if (count != -EINTR)
        {
          return count == 0 ? -EPIPE : count;
        }
    }

  return 0;
}

static int read_ack(struct socket *socket, uint8_t *data, clock_t start)
{
  size_t size = H264_LAN_ACK_BYTES;

  while (size != 0)
    {
      ssize_t count;

      if (remaining(start) == 0)
        {
          return -ETIMEDOUT;
        }

      count = psock_recv(socket, data, size, 0);
      if (count > 0)
        {
          size -= count;
          data += count;
        }
      else if (count == -EAGAIN || count == -EWOULDBLOCK)
        {
          int ready = wait_ready(socket, POLLIN, start);

          if (ready < 0)
            {
              return ready;
            }
        }
      else if (count != -EINTR)
        {
          return count == 0 ? -ECONNRESET : count;
        }
    }

  return remaining(start) != 0 ? 0 : -ETIMEDOUT;
}

int bkvision_h264_lan_push(uint32_t host, uint16_t port, uint32_t session,
                           uint32_t sequence, const uint8_t *data,
                           size_t size, uint32_t checksum)
{
  struct socket socket = {0};
  struct sockaddr_in peer = {0};
  uint8_t header[H264_LAN_HEADER_BYTES] =
  {
    'B', 'K', 'L', '1', 1, 1, 2, 128, 1, 224, 0, BKVISION_H264_FRAMES
  };
  uint8_t expected[H264_LAN_ACK_BYTES] = {'B', 'K', 'A', '1'};
  uint8_t ack[H264_LAN_ACK_BYTES];
  const char *step = "socket";
  int nonblock = 1;
  clock_t start;
  int ret;
  int cleanup;

  if (!bkvision_h264_lan_private(host) || port == 0 || session == 0 ||
      sequence == 0 || data == NULL || size == 0 ||
      size > BKVISION_H264_CAPACITY)
    {
      return -EINVAL;
    }

  put32(header + 12, size);
  put32(header + 16, checksum);
  put32(header + 20, session);
  put32(header + 24, sequence);
  put32(expected + 4, session);
  put32(expected + 8, sequence);
  put32(expected + 12, checksum);

  start = clock_systime_ticks();
  peer.sin_family = AF_INET;
  peer.sin_addr.s_addr = htonl(host);
  peer.sin_port = htons(port);
  ret = psock_socket(AF_INET, SOCK_STREAM, IPPROTO_TCP, &socket);
  if (ret < 0)
    {
      return ret;
    }

  step = "nonblock";
  ret = psock_ioctl(&socket, FIONBIO, (unsigned long)(uintptr_t)&nonblock);
  if (ret < 0)
    {
      goto out;
    }

  step = "connect";
  ret = psock_connect(&socket, (const struct sockaddr *)&peer, sizeof(peer));
  if (ret == -EINPROGRESS)
    {
      int error = 0;
      socklen_t size = sizeof(error);

      ret = wait_ready(&socket, POLLOUT, start);
      if (ret == 0)
        {
          ret = psock_getsockopt(&socket, SOL_SOCKET, SO_ERROR, &error, &size);
          if (ret == 0 && error != 0)
            {
              ret = -error;
            }
        }
    }

  if (ret < 0)
    {
      goto out;
    }

  step = "header";
  ret = send_all(&socket, header, sizeof(header), start);
  if (ret < 0)
    {
      goto out;
    }

  step = "payload";
  ret = send_all(&socket, data, size, start);
  if (ret < 0)
    {
      goto out;
    }

  step = "ack";
  ret = read_ack(&socket, ack, start);
  if (ret == 0 && memcmp(ack, expected, sizeof(ack)) != 0)
    {
      ret = -EBADMSG;
    }

out:
  cleanup = psock_close(&socket);
  syslog(ret < 0 || cleanup < 0 ? LOG_ERR : LOG_INFO,
         "BKH264 LAN step=%s ret=%d close=%d bytes=%lu "
         "session=%08lx sequence=%08lx\n",
         step, ret, cleanup, (unsigned long)size, (unsigned long)session,
         (unsigned long)sequence);
  return ret < 0 ? ret : cleanup;
}
