/****************************************************************************
 * app/bk7258/bk7258_vision_main.c
 *
 * SPDX-License-Identifier: Apache-2.0
 ****************************************************************************/

#include <nuttx/config.h>

#include "bk7258_vision_protocol.h"

#include <stdio.h>
#include <errno.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#ifdef CONFIG_BK7258_VISION_FRAME_TRACE_EXPORT
#  include <nuttx/clock.h>
#  include "bk7258_vision_core.h"
#endif

static int bkvision_parse_identity(char **args, uint32_t *identity)
{
  for (unsigned int i = 0; i < 2; i++)
    {
      char *end;
      unsigned long value;

      errno = 0;
      value = strtoul(args[i], &end, 16);
      if (errno != 0 || strlen(args[i]) != 8 || end != args[i] + 8 ||
          value == 0 || value > UINT32_MAX ||
          strspn(args[i], "0123456789abcdefABCDEF") != 8)
        {
          fprintf(stderr, "record identity must be two nonzero 8-digit hex values\n");
          return -EINVAL;
        }

      identity[i] = value;
    }

  return 0;
}

#ifdef CONFIG_BK7258_VISION_FRAME_TRACE_EXPORT
static int bkvision_trace_export(const uint32_t *identity)
{
  struct bkvision_rpc_request_s request = {0};
  uint32_t total = 0;
  uint32_t hash = 2166136261u;
  clock_t start = clock_systime_ticks();
  uint32_t offset = 0;

  request.command = BKVISION_RPC_TRACE_READ;
  request.duration_ms = identity[0];
  request.reserved = identity[1];
  do
    {
      struct bkvision_rpc_response_s response = {0};
      const struct bkvision_rpc_trace_page_s *page = &response.trace;
      char hex[BKVISION_TRACE_PAGE_BYTES * 2 + 1];
      const char digits[] = "0123456789abcdef";
      int ret = -ETIMEDOUT;

      if ((clock_t)(clock_systime_ticks() - start) < MSEC2TICK(15000u))
        {
          request.trace_offset = offset;
          ret = bkvision_rpc_exchange(&request, &response, 1000u);
        }

      if (ret < 0 || response.rpc_status < 0 || response.operation_status < 0)
        {
          fprintf(stderr, "BKVF FAIL offset=%lu ret=%d rpc=%ld operation=%ld\n",
                  (unsigned long)offset, ret, (long)response.rpc_status,
                  (long)response.operation_status);
          return EXIT_FAILURE;
        }

      if (!bkvision_rpc_response_valid(&response) ||
          response.flags != BKVISION_FLAG_TRACE || page->session != identity[0] ||
          page->sequence != identity[1] || page->offset != offset ||
          (offset != 0 && page->total != total))
        {
          fprintf(stderr, "BKVF FAIL offset=%lu mismatched page\n",
                  (unsigned long)offset);
          return EXIT_FAILURE;
        }

      if (offset == 0)
        {
          total = page->total;
          printf("BKVF BEGIN session=%08lx sequence=%08lx bytes=%lu\n",
                 (unsigned long)identity[0], (unsigned long)identity[1],
                 (unsigned long)total);
        }

      for (uint32_t i = 0; i < page->length; i++)
        {
          unsigned int value = page->data[i];

          hash = (hash ^ value) * 16777619u;
          hex[2 * i] = digits[value >> 4];
          hex[2 * i + 1] = digits[value & 0xf];
        }

      hex[2 * page->length] = '\0';
      printf("BKVF CHUNK offset=%lu data=%s\n", (unsigned long)offset, hex);
      offset += page->length;
    }
  while (offset < total);

  printf("BKVF END bytes=%lu fnv1a=%08lx\n", (unsigned long)total,
         (unsigned long)hash);
  return EXIT_SUCCESS;
}
#endif

int main(int argc, char **argv)
{
  struct bkvision_rpc_request_s request;
  struct bkvision_rpc_response_s response;
  unsigned long seconds = 0;
#ifdef CONFIG_BK7258_VISION_RECORD_AV
  bool av = argc == 3 && strcmp(argv[1], "record-av") == 0;
#else
  bool av = false;
#endif
  unsigned int timeout = BKVISION_RPC_REPLY_WAIT_MS;
  char *end;
  int ret;

  memset(&request, 0, sizeof(request));
#ifdef CONFIG_BK7258_VISION_FRAME_TRACE_EXPORT
  if (argc == 4 && strcmp(argv[1], "frame-trace") == 0)
    {
      uint32_t target[2];

      return bkvision_parse_identity(argv + 2, target) < 0 ?
             EXIT_FAILURE : bkvision_trace_export(target);
    }
#endif

  if (argc == 4 && strcmp(argv[1], "check-record") == 0)
    {
      uint32_t target[2];

      if (bkvision_parse_identity(argv + 2, target) < 0)
        {
          return EXIT_FAILURE;
        }

      request.command = BKVISION_RPC_CHECK_RECORD;
      timeout = 180000;
      request.duration_ms = target[0];
      request.reserved = target[1];
    }
  else if (argc == 2 && strcmp(argv[1], "snapshot") == 0)
    {
      request.command = BKVISION_RPC_SNAPSHOT;
    }
  else if (argc == 3 && (av || strcmp(argv[1], "record") == 0))
    {
      unsigned int max = av ? BKVISION_AV_MAX_SECONDS :
                               BKVISION_RECORD_MAX_SECONDS;
      errno = 0;
      seconds = strtoul(argv[2], &end, 10);
      if (errno != 0 || end == argv[2] || *end != '\0' ||
          seconds < 1 || seconds > max)
        {
          fprintf(stderr, "record duration must be 1..%u seconds\n", max);
          return EXIT_FAILURE;
        }
      request.command = av ? BKVISION_RPC_RECORD_AV : BKVISION_RPC_RECORD;
      request.duration_ms = seconds * 1000;
      timeout += request.duration_ms + (av ? 10000u : 0);
    }
  else
    {
      fprintf(stderr, "usage: bkvision snapshot | record <seconds:1..60> "
#ifdef CONFIG_BK7258_VISION_RECORD_AV
              "| record-av <seconds:1..10> "
#endif
#ifdef CONFIG_BK7258_VISION_FRAME_TRACE_EXPORT
              "| frame-trace <session:8hex> <sequence:8hex> "
#endif
              "| check-record <session:8hex> <sequence:8hex>\n");
      return EXIT_FAILURE;
    }

  memset(&response, 0, sizeof(response));
  ret = bkvision_rpc_exchange(&request, &response, timeout);
  if (ret < 0 || response.rpc_status < 0 || response.operation_status < 0)
    {
      fprintf(stderr, "BKVISION %s FAIL ret=%d rpc=%ld operation=%ld\n",
              request.command == BKVISION_RPC_CHECK_RECORD ? "CHECK" :
              av ? "RECORD_AV" : seconds ? "RECORD" : "SNAPSHOT", ret,
              (long)response.rpc_status, (long)response.operation_status);
      return EXIT_FAILURE;
    }

  if (request.command == BKVISION_RPC_CHECK_RECORD)
    {
      printf("BKVISION CHECK bytes=%lu header_frames=%lu fnv1a=%08lx "
             "width=%lu height=%lu file=/recordings/"
             BKVISION_RECORD_NAME_FORMAT " mount=read-only\n",
             (unsigned long)response.bytes_used,
             (unsigned long)response.reserved[0],
             (unsigned long)response.reserved[1],
             (unsigned long)response.width, (unsigned long)response.height,
             (unsigned long)request.duration_ms, (unsigned long)request.reserved);
      return EXIT_SUCCESS;
    }

  if (av)
    {
      printf("BKVISION RECORD_AV frames=%lu elapsed_ms=%lu bytes=%lu "
             "width=%lu height=%lu file=/recordings/" BKVISION_RECORD_NAME_FORMAT
             " audio=/recordings/" BKVISION_WAV_NAME_FORMAT
             " samples=%lu sample_rate=16000 channels=1 bits=16\n",
             (unsigned long)response.reserved[0],
             (unsigned long)response.reserved[1],
             (unsigned long)response.bytes_used,
             (unsigned long)response.width, (unsigned long)response.height,
             (unsigned long)response.session_id, (unsigned long)response.sequence,
             (unsigned long)response.session_id, (unsigned long)response.sequence,
             (unsigned long)response.capture_sequence);
      return EXIT_SUCCESS;
    }

  if (seconds)
    {
      printf("BKVISION RECORD frames=%lu elapsed_ms=%lu bytes=%lu "
             "width=%lu height=%lu file=/recordings/"
             BKVISION_RECORD_NAME_FORMAT " audio=none\n",
             (unsigned long)response.reserved[0],
             (unsigned long)response.reserved[1],
             (unsigned long)response.bytes_used,
             (unsigned long)response.width, (unsigned long)response.height,
             (unsigned long)response.session_id,
             (unsigned long)response.sequence);
      return EXIT_SUCCESS;
    }

  printf("BKVISION SNAPSHOT width=%lu height=%lu fourcc=%08lx bytes_used=%lu "
         "capture_sequence=%lu soi=%s eoi=%s v4l2_error=%s "
         "privacy=metadata-only storage=disabled\n",
         (unsigned long)response.width, (unsigned long)response.height,
         (unsigned long)response.pixel_format, (unsigned long)response.bytes_used,
         (unsigned long)response.capture_sequence,
         (response.flags & BKVISION_FLAG_JPEG_SOI) != 0 ? "yes" : "no",
         (response.flags & BKVISION_FLAG_JPEG_EOI) != 0 ? "yes" : "no",
         (response.flags & BKVISION_FLAG_V4L2_ERROR) != 0 ? "yes" : "no");
  return EXIT_SUCCESS;
}
