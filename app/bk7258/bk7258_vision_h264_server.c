/* SPDX-License-Identifier: Apache-2.0 */

#include <nuttx/config.h>

#include "bk7258_vision_h264_ram.h"
#ifdef CONFIG_BK7258_VISION_H264_LAN
#include "bk7258_vision_core.h"
#endif
#include "bk7258_vision_protocol.h"
#ifdef CONFIG_BK7258_VISION_MEMINFO
#  include <arch/chip/bk7258_resource.h>
#endif
#ifdef CONFIG_BK7258_VISION_H264_LAN
#include "bk7258_vision_h264_lan.h"
#endif

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include <nuttx/clock.h>

#define H264_IDLE_LIMIT_MS 15000

/* Only the existing Vision worker accesses this transfer.  The RPMsg
 * callback queues requests without accessing the camera or transfer RAM.
 */

static uint8_t *g_h264_data;
static size_t g_h264_size;
static uint32_t g_h264_session;
static uint32_t g_h264_identity;
static clock_t g_h264_touched;

static void bkvision_h264_clear(void)
{
#ifdef CONFIG_BK7258_VISION_MEMINFO
  if (g_h264_data != NULL)
    {
      bk7258_resource_free(BK7258_RESOURCE_H264, BKVISION_H264_CAPACITY);
    }
#endif
  free(g_h264_data);
  g_h264_data = NULL;
  g_h264_size = 0;
  g_h264_session = 0;
  g_h264_identity = 0;
}

bool bkvision_h264_buffered(void)
{
  return g_h264_data != NULL;
}

void bkvision_h264_expire(void)
{
  if (g_h264_data != NULL &&
      clock_systime_ticks() - g_h264_touched >= MSEC2TICK(H264_IDLE_LIMIT_MS))
    {
      bkvision_h264_clear();
    }
}

void bkvision_h264_request(const struct bkvision_rpc_request_s *request,
                            struct bkvision_rpc_response_s *response)
{
  size_t offset = request->duration_ms;
  uint32_t checksum;
  int ret;

  bkvision_h264_expire();
  if (request->command == BKVISION_RPC_H264_BEGIN
#ifdef CONFIG_BK7258_VISION_H264_LAN
      || request->command == BKVISION_RPC_H264_LAN_PUSH
#endif
      )
    {
      if (g_h264_data != NULL)
        {
          response->operation_status = -EBUSY;
          return;
        }

      g_h264_data = malloc(BKVISION_H264_CAPACITY);
#ifdef CONFIG_BK7258_VISION_MEMINFO
      bk7258_resource_alloc(BK7258_RESOURCE_H264, BKVISION_H264_CAPACITY,
                            g_h264_data != NULL);
#endif
      if (g_h264_data == NULL)
        {
          response->operation_status = -ENOMEM;
          return;
        }

      ret = bkvision_h264_capture_ram(g_h264_data, BKVISION_H264_CAPACITY,
                                      &g_h264_size, BKVISION_H264_FRAMES);
      if (ret < 0)
        {
          bkvision_h264_clear();
          response->operation_status = ret;
          return;
        }

#ifdef CONFIG_BK7258_VISION_MEMINFO
      for (unsigned int i = 0; i < BKVISION_H264_FRAMES; i++)
        {
          bk7258_resource_frame(BK7258_RESOURCE_H264);
        }
#endif
      checksum = bkvision_h264_fnv(2166136261u, g_h264_data, g_h264_size);
      g_h264_touched = clock_systime_ticks();
      g_h264_session = request->session_id;
      g_h264_identity = request->sequence;
      response->command = BKVISION_RPC_H264_META;
      response->operation_status = 0;
      response->width = 640;
      response->height = 480;
      response->pixel_format = BKVISION_PIXEL_FORMAT_H264;
      response->bytes_used = g_h264_size;
      response->capture_sequence = g_h264_identity;
      response->reserved[0] = BKVISION_H264_FRAMES;
      response->reserved[1] = checksum;
#ifdef CONFIG_BK7258_VISION_H264_LAN
      if (request->command == BKVISION_RPC_H264_LAN_PUSH)
        {
          ret = bkvision_h264_lan_push(request->duration_ms, request->reserved,
                                      g_h264_session, g_h264_identity,
                                      g_h264_data, g_h264_size, checksum);
          bkvision_h264_clear();
          if (ret < 0)
            {
              bkvision_rpc_make_response(response, request, 0);
              response->operation_status = ret;
            }
          else
            {
              response->command = BKVISION_RPC_H264_LAN_SENT;
            }
        }
#endif
      return;
    }

  if (g_h264_data == NULL || request->session_id != g_h264_session ||
      request->reserved != g_h264_identity)
    {
      response->operation_status = -ESTALE;
      return;
    }

  if (request->command == BKVISION_RPC_H264_RELEASE)
    {
      bkvision_h264_clear();
      response->command = BKVISION_RPC_H264_DONE;
      response->operation_status = 0;
    }
  else if (offset >= g_h264_size)
    {
      response->operation_status = -ERANGE;
    }
  else
    {
      size_t count = g_h264_size - offset;

      if (count > BKVISION_H264_CHUNK)
        {
          count = BKVISION_H264_CHUNK;
        }

      response->command = BKVISION_RPC_H264_DATA;
      response->operation_status = 0;
      memcpy((uint8_t *)response + BKVISION_H264_PAYLOAD, g_h264_data + offset,
             count);
      g_h264_touched = clock_systime_ticks();
    }
}
