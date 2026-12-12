/* SPDX-License-Identifier: Apache-2.0 */

#include <nuttx/config.h>

#include "bk7258_vision_protocol.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>

#include <nuttx/clock.h>

#define H264_EXPORT_LIMIT_MS 120000

static int request_h264(uint16_t command, uint32_t offset, uint32_t identity,
                        struct bkvision_rpc_response_s *reply)
{
  struct bkvision_rpc_request_s request =
  {
    .command = command,
    .duration_ms = offset,
    .reserved = identity,
  };
  unsigned int timeout = command == BKVISION_RPC_H264_BEGIN ? 8000 : 1000;
  int ret = bkvision_rpc_exchange(&request, reply, timeout);

  if (ret < 0)
    {
      return ret;
    }

  return reply->rpc_status < 0 ? reply->rpc_status : reply->operation_status;
}

int bkvision_h264_console(void)
{
  struct bkvision_rpc_response_s response;
  uint32_t actual = 2166136261u;
  uint32_t expected;
  uint32_t identity;
  uint32_t total;
  uint32_t offset;
  int release;
  const char *stage = "begin";
  int ret;
  clock_t start;

  ret = request_h264(BKVISION_RPC_H264_BEGIN, 0, 0, &response);
  if (ret < 0)
    {
      goto failed;
    }

  identity = response.capture_sequence;
  total = response.bytes_used;
  expected = response.reserved[1];
  printf("BKH264 BEGIN id=%08lx bytes=%lu frames=%lu fnv1a=%08lx\n",
         (unsigned long)identity, (unsigned long)total,
         (unsigned long)response.reserved[0], (unsigned long)expected);

  stage = "read";
  start = clock_systime_ticks();
  for (offset = 0; offset < total; offset += BKVISION_H264_CHUNK)
    {
      static const char g_hex[] = "0123456789abcdef";
      char hex[2 * BKVISION_H264_CHUNK + 1];
      const uint8_t *data = (const uint8_t *)&response + BKVISION_H264_PAYLOAD;
      size_t count = total - offset;
      size_t i;

      if (clock_systime_ticks() - start >= MSEC2TICK(H264_EXPORT_LIMIT_MS))
        {
          ret = -ETIMEDOUT;
          break;
        }

      ret = request_h264(BKVISION_RPC_H264_READ, offset, identity, &response);
      if (ret < 0)
        {
          break;
        }

      if (count > BKVISION_H264_CHUNK)
        {
          count = BKVISION_H264_CHUNK;
        }

      actual = bkvision_h264_fnv(actual, data, count);
      for (i = 0; i < count; i++)
        {
          hex[2 * i] = g_hex[data[i] >> 4];
          hex[2 * i + 1] = g_hex[data[i] & 15];
        }

      hex[2 * count] = '\0';
      if (printf("BKH264 DATA id=%08lx offset=%lu hex=%s\n",
                 (unsigned long)identity, (unsigned long)offset, hex) < 0)
        {
          ret = -EIO;
          break;
        }
    }

  if (ret == 0 && actual != expected)
    {
      stage = "integrity";
      ret = -EBADMSG;
    }

  release = request_h264(BKVISION_RPC_H264_RELEASE, 0, identity, &response);
  if (release < 0)
    {
      printf("BKH264 RELEASE FAIL ret=%d\n", release);
      if (ret == 0)
        {
          ret = release;
          stage = "release";
        }
    }

  if (ret == 0)
    {
      printf("BKH264 END id=%08lx bytes=%lu fnv1a=%08lx\n",
             (unsigned long)identity, (unsigned long)total,
             (unsigned long)actual);
      return EXIT_SUCCESS;
    }

failed:
  printf("BKH264 FAIL stage=%s ret=%d\n", stage, ret);
  return EXIT_FAILURE;
}
