/* SPDX-License-Identifier: Apache-2.0 */

#include <nuttx/config.h>

#include "bk7258_vision_protocol.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>

static int parse_decimal(const char **cursor, unsigned int limit, uint32_t *out)
{
  const char *p = *cursor;
  uint32_t value = 0;

  if (*p < '0' || *p > '9')
    {
      return -EINVAL;
    }

  do
    {
      value = value * 10 + (unsigned int)(*p++ - '0');
      if (value > limit)
        {
          return -ERANGE;
        }
    }
  while (*p >= '0' && *p <= '9');

  *cursor = p;
  *out = value;
  return 0;
}

int bkvision_h264_lan_console(const char *host, const char *service)
{
  struct bkvision_rpc_request_s request = {0};
  struct bkvision_rpc_response_s response = {0};
  uint32_t address = 0;
  uint32_t port;
  uint32_t part;
  unsigned int i;
  int ret;

  for (i = 0; i < 4; i++)
    {
      if (parse_decimal(&host, 255, &part) < 0 ||
          *host != (i < 3 ? '.' : '\0'))
        {
          goto invalid;
        }

      address = (address << 8) | part;
      host++;
    }

  if (!bkvision_h264_lan_private(address) ||
      parse_decimal(&service, 65535, &port) < 0 ||
      port == 0 || *service != '\0')
    {
      goto invalid;
    }

  request.command = BKVISION_RPC_H264_LAN_PUSH;
  request.duration_ms = address;
  request.reserved = port;
  ret = bkvision_rpc_exchange(&request, &response, 25000);
  if (ret < 0 || response.rpc_status < 0 || response.operation_status < 0)
    {
      printf("BKH264 LAN FAIL ret=%d rpc=%ld operation=%ld\n",
             ret, (long)response.rpc_status, (long)response.operation_status);
      return EXIT_FAILURE;
    }

  printf("BKH264 LAN ACK session=%08lx sequence=%08lx bytes=%lu "
         "picture_buffers=%lu fnv1a=%08lx\n",
         (unsigned long)response.session_id, (unsigned long)response.sequence,
         (unsigned long)response.bytes_used, (unsigned long)response.reserved[0],
         (unsigned long)response.reserved[1]);
  return EXIT_SUCCESS;

invalid:
  fprintf(stderr, "usage: bkvision h264-lan <private-IPv4> <port:1..65535>\n");
  return EXIT_FAILURE;
}
