/****************************************************************************
 * chips/bk7258/ap/bk7258_mmcsd_info.c
 *
 * SPDX-License-Identifier: Apache-2.0
 ****************************************************************************/

#include <nuttx/config.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <errno.h>
#include <stdbool.h>
#include <string.h>

#include <nuttx/mmcsd.h>

#include <arch/chip/bk7258_mmcsd_info.h>
#include <arch/chip/bk7258_usbmode.h>

static int bk7258_mmcsd_node(const char *path)
{
  struct stat st;

  if (stat(path, &st) < 0)
    {
      return -errno;
    }

  return S_ISREG(st.st_mode) ? 0 : -EINVAL;
}

static void bk7258_mmcsd_procfs(struct bk7258_mmcsd_info_s *info)
{
  static const char * const paths[] =
  {
    "/proc/mmcsd/cid0",
    "/proc/mmcsd/csd0",
    "/proc/mmcsd/type0",
  };

  struct statfs fs;
  unsigned int i;

  if (statfs("/proc", &fs) < 0)
    {
      info->procfs_status = -errno;
    }
  else if (fs.f_type != PROCFS_MAGIC)
    {
      info->procfs_status = -ENODEV;
    }

  info->nodes_status = info->procfs_status;
  for (i = 0; info->nodes_status == 0 &&
              i < sizeof(paths) / sizeof(paths[0]); i++)
    {
      info->nodes_status = bk7258_mmcsd_node(paths[i]);
    }
}

void bk7258_mmcsd_snapshot(struct bk7258_mmcsd_info_s *info, uint32_t mode)
{
  struct mmcsd_cached_info_s cache;

  memset(info, 0, sizeof(*info));
  info->usb_mode = mode;
  bk7258_mmcsd_procfs(info);
  info->cache_status = mmcsd_get_cached_info("/dev/mmcsd0",
                                              mode == BK7258_USBMODE_CDC,
                                              &cache);
  info->blockdev_status = cache.registered ? 0 : info->cache_status;
  if (info->cache_status == 0)
    {
      info->type = cache.type == MMCSD_CACHED_SD ?
                   BK7258_MMCSD_SD : BK7258_MMCSD_MMC;
      memcpy(info->cid, cache.cid, sizeof(info->cid));
      memcpy(info->csd, cache.csd, sizeof(info->csd));
    }
}
