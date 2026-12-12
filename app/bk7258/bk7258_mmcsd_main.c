/****************************************************************************
 * app/bk7258/bk7258_mmcsd_main.c
 *
 * SPDX-License-Identifier: Apache-2.0
 ****************************************************************************/

#include <nuttx/config.h>
#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <arch/chip/bk7258_mmcsd_info.h>
#include <arch/chip/bk7258_usbmode.h>

#define BKMMCSD_REPLY_TIMEOUT_MS 2000u

static const char *bkmmcsd_present(int status)
{
  switch (status)
    {
      case 0:
        return "yes";
      case -ENOENT:
      case -ENODEV:
      case -ENOTBLK:
        return "no";
      default:
        return "unknown";
    }
}

int main(int argc, char **argv)
{
  struct bk7258_mmcsd_info_s info;
  const char *ready;
  int ret;

  if (argc != 2 || strcmp(argv[1], "info") != 0)
    {
      fprintf(stderr, "usage: bkmmcsd info\n");
      return EXIT_FAILURE;
    }

  ret = bk7258_mmcsd_info(&info, BKMMCSD_REPLY_TIMEOUT_MS);
  if (ret < 0)
    {
      fprintf(stderr, "bkmmcsd: AP query failed: %d\n", ret);
      return EXIT_FAILURE;
    }

  ready = info.cache_status == -ENODATA ?
          "no" : bkmmcsd_present(info.cache_status);
  printf("core=ap slot=0 blockdev=/dev/mmcsd0 source=ap-cache\n");
  printf("usb_mode=%s\n", info.usb_mode == BK7258_USBMODE_CDC ? "cdc" :
         info.usb_mode == BK7258_USBMODE_MSC ? "msc" : "unknown");
  printf("registered=%s status=%" PRId32 "\n",
         bkmmcsd_present(info.blockdev_status), info.blockdev_status);
  printf("procfs_mounted=%s status=%" PRId32 "\n",
         bkmmcsd_present(info.procfs_status), info.procfs_status);
  printf("mmcsd_procfs_present=%s status=%" PRId32 "\n",
         bkmmcsd_present(info.nodes_status), info.nodes_status);
  printf("media_ready=%s cache_status=%" PRId32 "\n",
         ready, info.cache_status);

  if (info.cache_status == 0)
    {
      printf("type=%s\n", info.type == BK7258_MMCSD_SD ? "SD" : "MMC");
      printf("cid=%08" PRIx32 "%08" PRIx32 "%08" PRIx32 "%08" PRIx32 "\n",
             info.cid[0], info.cid[1], info.cid[2], info.cid[3]);
      printf("csd=%08" PRIx32 "%08" PRIx32 "%08" PRIx32 "%08" PRIx32 "\n",
             info.csd[0], info.csd[1], info.csd[2], info.csd[3]);
    }

  else
    {
      printf("type=unknown\ncid=unavailable\ncsd=unavailable\n");
    }

  return EXIT_SUCCESS;
}
