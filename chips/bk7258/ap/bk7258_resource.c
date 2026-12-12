/* SPDX-License-Identifier: Apache-2.0 */

#include <nuttx/config.h>
#include <nuttx/spinlock.h>

#include <assert.h>
#include <string.h>

#include <arch/chip/bk7258_resource.h>

static spinlock_t g_resource_lock = SP_UNLOCKED;
static struct bk7258_resource_pool_s g_resource[BK7258_RESOURCE_POOLS];

void bk7258_resource_alloc(enum bk7258_resource_pool_e pool, uint32_t bytes,
                           bool success)
{
  irqstate_t flags = spin_lock_irqsave(&g_resource_lock);
  struct bk7258_resource_pool_s *p = &g_resource[pool];

  if (success)
    {
      DEBUGASSERT(p->bytes <= UINT32_MAX - bytes);
      p->bytes += bytes;
      p->buffers++;
      if (p->bytes > p->peak)
        {
          p->peak = p->bytes;
        }
    }
  else if (p->failures != UINT32_MAX)
    {
      p->failures++;
    }

  spin_unlock_irqrestore(&g_resource_lock, flags);
}

void bk7258_resource_free(enum bk7258_resource_pool_e pool, uint32_t bytes)
{
  irqstate_t flags = spin_lock_irqsave(&g_resource_lock);
  struct bk7258_resource_pool_s *p = &g_resource[pool];

  DEBUGASSERT(p->bytes >= bytes && p->buffers > 0);
  p->bytes -= bytes;
  p->buffers--;
  spin_unlock_irqrestore(&g_resource_lock, flags);
}

void bk7258_resource_frame(enum bk7258_resource_pool_e pool)
{
  irqstate_t flags = spin_lock_irqsave(&g_resource_lock);
  struct bk7258_resource_pool_s *p = &g_resource[pool];

  if (p->frames != UINT32_MAX)
    {
      p->frames++;
    }

  spin_unlock_irqrestore(&g_resource_lock, flags);
}

void bk7258_resource_read(struct bk7258_resource_pool_s pools[BK7258_RESOURCE_POOLS])
{
  irqstate_t flags = spin_lock_irqsave(&g_resource_lock);

  memcpy(pools, g_resource, sizeof(g_resource));
  spin_unlock_irqrestore(&g_resource_lock, flags);
}
