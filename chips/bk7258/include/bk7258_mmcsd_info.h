/****************************************************************************
 * chips/bk7258/include/bk7258_mmcsd_info.h
 *
 * SPDX-License-Identifier: Apache-2.0
 ****************************************************************************/

#ifndef __ARCH_ARM_SRC_BK7258_INCLUDE_BK7258_MMCSD_INFO_H
#define __ARCH_ARM_SRC_BK7258_INCLUDE_BK7258_MMCSD_INFO_H

#include <stdint.h>

enum bk7258_mmcsd_type_e
{
  BK7258_MMCSD_UNKNOWN = 0,
  BK7258_MMCSD_SD,
  BK7258_MMCSD_MMC,
};

/* A zero status means the corresponding observation succeeded. Cache failure
 * leaves the card fields zeroed. Readiness describes the probe cache.
 */

struct bk7258_mmcsd_info_s
{
  int32_t blockdev_status;
  int32_t procfs_status;
  int32_t nodes_status;
  int32_t cache_status;
  uint32_t usb_mode;
  uint32_t type;
  uint32_t cid[4];
  uint32_t csd[4];
};

#ifdef CONFIG_BK7258_AP_CORE
void bk7258_mmcsd_snapshot(struct bk7258_mmcsd_info_s *info, uint32_t mode);
#else
int bk7258_mmcsd_info(struct bk7258_mmcsd_info_s *info, uint32_t timeout_ms);
#endif

#endif
