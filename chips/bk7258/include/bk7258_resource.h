/* SPDX-License-Identifier: Apache-2.0 */

#ifndef __CHIPS_BK7258_RESOURCE_H
#define __CHIPS_BK7258_RESOURCE_H

#include <stdbool.h>
#include <stdint.h>

enum bk7258_resource_pool_e
{
  BK7258_RESOURCE_DVP,
  BK7258_RESOURCE_JPEG,
  BK7258_RESOURCE_H264,
  BK7258_RESOURCE_POOLS
};

/* Bytes are successful requested payload sizes for these owners. The SDK's
 * internal allocator overhead and unrelated allocations are outside scope.
 */
struct bk7258_resource_pool_s
{
  uint32_t bytes;
  uint32_t peak;
  uint32_t buffers;
  uint32_t failures;
  uint32_t frames;
};

void bk7258_resource_alloc(enum bk7258_resource_pool_e pool, uint32_t bytes,
                           bool success);
void bk7258_resource_free(enum bk7258_resource_pool_e pool, uint32_t bytes);
void bk7258_resource_frame(enum bk7258_resource_pool_e pool);
void bk7258_resource_read(struct bk7258_resource_pool_s pools[BK7258_RESOURCE_POOLS]);

#endif
