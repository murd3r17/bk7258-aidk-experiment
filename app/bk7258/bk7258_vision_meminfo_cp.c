/* SPDX-License-Identifier: Apache-2.0 */

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>

#include "bk7258_vision_meminfo.h"

int bkvision_meminfo_main(void)
{
  static const char *const names[BKVISION_MEMINFO_PAGES] =
  {
    "AP_INTERNAL_HEAP", "AP_SYSTEM_PSRAM", "DMA_DVP_MMAP",
    "VISION_JPEG_WRITER", "VISION_H264", "VISION_WORKER",
    "USBMODE_WORKER", "RPTUN_RX_WORKER", "RPTUN_WORKER"
  };
  struct bkvision_rpc_response_s pages[BKVISION_MEMINFO_PAGES];
  uint32_t token = 0;

  for (unsigned int page = 0; page < BKVISION_MEMINFO_PAGES; page++)
    {
      struct bkvision_rpc_response_s *r = &pages[page];
      struct bkvision_rpc_request_s request =
      {
        .command = BKVISION_RPC_MEMINFO,
        .duration_ms = page,
        .reserved = token
      };
      int ret = bkvision_rpc_exchange(&request, r, 3000);
      if (ret >= 0)
        {
          ret = r->rpc_status != 0 ? r->rpc_status : r->operation_status;
        }

      if (ret >= 0 && (r->command != BKVISION_RPC_MEMINFO_DATA ||
          r->flags != page || r->capture_sequence !=
          (page == 0 ? r->sequence : token)))
        {
          ret = -EPROTO;
        }

      if (ret < 0)
        {
          fprintf(stderr, "BKVISION MEMINFO FAIL page=%u ret=%d\n", page, ret);
          return EXIT_FAILURE;
        }

      token = r->capture_sequence;
    }

  printf("BKVISION MEMINFO snapshot=%lu unit=bytes\n", (unsigned long)token);
  for (unsigned int page = 0; page < BKVISION_MEMINFO_PAGES; page++)
    {
      const struct bkvision_rpc_response_s *r = &pages[page];
      if (page < 2 && r->width != 0)
        {
          printf("%s total=%lu free=%lu largest_free=%lu minimum_sampled_free=%lu\n",
                 names[page], (unsigned long)r->width, (unsigned long)r->height,
                 (unsigned long)r->pixel_format, (unsigned long)r->bytes_used);
        }
      else if (page >= 2 && page < 5)
        {
          printf("%s requested_bytes=%lu peak_requested_bytes=%lu buffers=%lu "
                 "failures=%lu accepted_frames=%lu\n",
                 names[page], (unsigned long)r->width, (unsigned long)r->height,
                 (unsigned long)r->pixel_format, (unsigned long)r->bytes_used,
                 (unsigned long)r->reserved[0]);
        }
      else if (page >= 5 && r->width != 0)
        {
          printf("%s pid=%lu stack=%lu high_water=%lu\n", names[page],
                 (unsigned long)r->pixel_format, (unsigned long)r->width,
                 (unsigned long)r->height);
        }
      else
        {
          printf("%s unavailable\n", names[page]);
        }
    }

  puts("AP_HEAP boot_lifetime_min=unavailable private_psram=unavailable");
  puts("DMA other_channels=unavailable TCP worker=shared_with_vision");
  return EXIT_SUCCESS;
}
