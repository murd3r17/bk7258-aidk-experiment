/****************************************************************************
 * chips/bk7258/ap/bk7258_usbmode.c
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * BK7258 USB0 dynamic CDC/MSC mode manager.
 ****************************************************************************/

#include <nuttx/config.h>

#ifdef CONFIG_BK7258_USBMODE

#include <errno.h>
#include <limits.h>
#include <stdbool.h>
#include <syslog.h>

#include <nuttx/mutex.h>
#include <nuttx/signal.h>

#if defined(CONFIG_BK7258_AP_CORE) && defined(CONFIG_BK7258_MCUBOOT_IMAGE)
#  include <arch/chip/bk7258_ota_rpmsg.h>
#endif
#include <arch/chip/bk7258_usbcdc.h>
#include <arch/chip/bk7258_usbmsc.h>
#include <arch/chip/bk7258_usbmode.h>

static mutex_t g_bk7258_usbmode_lock = NXMUTEX_INITIALIZER;
static enum bk7258_usbmode_e g_bk7258_usbmode = BK7258_USBMODE_NONE;
static unsigned int g_bk7258_blockdev_leases;
static uint32_t g_bk7258_media_generation;
static bool g_bk7258_media_exported;
/* Failed class startup may retain endpoints/storage until teardown succeeds. */
static enum bk7258_usbmode_e g_bk7258_usbmode_cleanup;

const char *bk7258_usbmode_name(enum bk7258_usbmode_e mode)
{
  switch (mode)
    {
      case BK7258_USBMODE_CDC:
        return "cdc";
      case BK7258_USBMODE_MSC:
        return "msc";
      default:
        return "none";
    }
}

static int bk7258_usbmode_start(enum bk7258_usbmode_e mode)
{
  int ret;

  switch (mode)
    {
      case BK7258_USBMODE_CDC:
        return bk7258_usbcdc_initialize();
      case BK7258_USBMODE_MSC:
        ret = bk7258_usbmsc_initialize(CONFIG_BK7258_USBMODE_BLOCKDEV);
        if (ret >= 0)
          {
            g_bk7258_media_exported = true;
          }

        return ret;
      default:
        return -EINVAL;
    }
}

static int bk7258_usbmode_stop(enum bk7258_usbmode_e mode)
{
  switch (mode)
    {
      case BK7258_USBMODE_CDC:
        return bk7258_usbcdc_uninitialize();
      case BK7258_USBMODE_MSC:
        return bk7258_usbmsc_uninitialize();
      case BK7258_USBMODE_NONE:
        return OK;
      default:
        return -EINVAL;
    }
}

static void bk7258_usbmode_publish_media_locked(void)
{
  /* A failed class startup or rollback can defer the media handoff until
   * a later request. Invalidate cached content before allowing AP leases.
   */

  if (g_bk7258_media_exported && g_bk7258_usbmode != BK7258_USBMODE_MSC &&
      g_bk7258_usbmode_cleanup == BK7258_USBMODE_NONE)
    {
      g_bk7258_media_exported = false;
      (void)__atomic_add_fetch(&g_bk7258_media_generation, 1u,
                               __ATOMIC_RELEASE);
    }
}

int bk7258_usbmode_initialize(void)
{
  int ret;

  ret = nxmutex_lock(&g_bk7258_usbmode_lock);
  if (ret < 0)
    {
      return ret;
    }

  if (g_bk7258_usbmode_cleanup == BK7258_USBMODE_CDC)
    {
      ret = bk7258_usbmode_stop(BK7258_USBMODE_CDC);
      if (ret < 0 && ret != -ENODEV)
        {
          nxmutex_unlock(&g_bk7258_usbmode_lock);
          return ret;
        }
      g_bk7258_usbmode_cleanup = BK7258_USBMODE_NONE;
    }
  else if (g_bk7258_usbmode_cleanup != BK7258_USBMODE_NONE)
    {
      nxmutex_unlock(&g_bk7258_usbmode_lock);
      return -EBUSY;
    }

  if (g_bk7258_usbmode != BK7258_USBMODE_NONE)
    {
      nxmutex_unlock(&g_bk7258_usbmode_lock);
      return -EALREADY;
    }

  ret = bk7258_usbmode_start(BK7258_USBMODE_CDC);
  if (ret >= 0)
    {
      g_bk7258_usbmode = BK7258_USBMODE_CDC;
    }
  else
    {
      g_bk7258_usbmode_cleanup = BK7258_USBMODE_CDC;
    }

  bk7258_usbmode_publish_media_locked();
  nxmutex_unlock(&g_bk7258_usbmode_lock);
  return ret;
}

int bk7258_usbmode_set(enum bk7258_usbmode_e mode)
{
  enum bk7258_usbmode_e previous;
  int rollback;
  int ret;

  if (mode != BK7258_USBMODE_CDC && mode != BK7258_USBMODE_MSC)
    {
      return -EINVAL;
    }

#if defined(CONFIG_BK7258_AP_CORE) && defined(CONFIG_BK7258_MCUBOOT_IMAGE)
  /* GET can run in the RPMsg receiver. Do not wait for a CP reply under
   * the USB mutex or stop CDC before write access is granted.
   */

  if (mode == BK7258_USBMODE_MSC)
    {
      ret = bk7258_ota_rpmsg_require_confirmed();
      if (ret < 0)
        {
          return ret;
        }
    }
#endif

  ret = nxmutex_lock(&g_bk7258_usbmode_lock);
  if (ret < 0)
    {
      return ret;
    }

  if (g_bk7258_usbmode_cleanup != BK7258_USBMODE_NONE)
    {
      ret = bk7258_usbmode_stop(g_bk7258_usbmode_cleanup);
      if (ret < 0 && ret != -ENODEV)
        {
          goto out;
        }
      g_bk7258_usbmode_cleanup = BK7258_USBMODE_NONE;
    }

  previous = g_bk7258_usbmode;
  if (mode == BK7258_USBMODE_MSC && g_bk7258_blockdev_leases != 0)
    {
      ret = -EBUSY;
      goto out;
    }

  if (previous == mode)
    {
      ret = OK;
      goto out;
    }

  ret = bk7258_usbmode_stop(previous);
  if (ret < 0)
    {
      syslog(LOG_ERR,
             "BK7258 USBMODE TRANSITION stage=stop-fail from=%s to=%s "
             "ret=%d\n",
             bk7258_usbmode_name(previous), bk7258_usbmode_name(mode), ret);
      goto out;
    }

  g_bk7258_usbmode = BK7258_USBMODE_NONE;
  (void)nxsig_usleep(CONFIG_BK7258_USBMODE_REENUM_DELAY_MS * 1000u);
  ret = bk7258_usbmode_start(mode);
  if (ret >= 0)
    {
      g_bk7258_usbmode = mode;
      syslog(LOG_INFO, "BK7258 USBMODE: %s -> %s\n",
             bk7258_usbmode_name(previous), bk7258_usbmode_name(mode));
      ret = OK;
      goto out;
    }

  syslog(LOG_ERR,
         "BK7258 USBMODE TRANSITION stage=start-fail from=%s to=%s ret=%d\n",
         bk7258_usbmode_name(previous), bk7258_usbmode_name(mode), ret);
  rollback = bk7258_usbmode_stop(mode);
  if (rollback < 0 && rollback != -ENODEV)
    {
      g_bk7258_usbmode_cleanup = mode;
      goto out;
    }

  if (previous != BK7258_USBMODE_NONE)
    {
      (void)nxsig_usleep(CONFIG_BK7258_USBMODE_REENUM_DELAY_MS * 1000u);
      rollback = bk7258_usbmode_start(previous);
      if (rollback >= 0)
        {
          g_bk7258_usbmode = previous;
        }
      else
        {
          g_bk7258_usbmode_cleanup = previous;
          syslog(LOG_ERR, "BK7258 USBMODE: rollback %s failed: %d\n",
                 bk7258_usbmode_name(previous), rollback);
        }
    }

out:
  bk7258_usbmode_publish_media_locked();
  nxmutex_unlock(&g_bk7258_usbmode_lock);
  return ret;
}

enum bk7258_usbmode_e bk7258_usbmode_get(void)
{
  enum bk7258_usbmode_e mode;

  if (nxmutex_lock(&g_bk7258_usbmode_lock) < 0)
    {
      return BK7258_USBMODE_NONE;
    }

  mode = g_bk7258_usbmode;
  nxmutex_unlock(&g_bk7258_usbmode_lock);
  return mode;
}

int bk7258_usbmode_blockdev_acquire(void)
{
  int ret;

  ret = nxmutex_lock(&g_bk7258_usbmode_lock);
  if (ret < 0)
    {
      return ret;
    }

  if (g_bk7258_usbmode == BK7258_USBMODE_MSC ||
      g_bk7258_usbmode_cleanup != BK7258_USBMODE_NONE)
    {
      nxmutex_unlock(&g_bk7258_usbmode_lock);
      return -EBUSY;
    }

  if (g_bk7258_blockdev_leases == UINT_MAX)
    {
      nxmutex_unlock(&g_bk7258_usbmode_lock);
      return -EOVERFLOW;
    }

  g_bk7258_blockdev_leases++;
  nxmutex_unlock(&g_bk7258_usbmode_lock);
  return OK;
}

int bk7258_usbmode_blockdev_release(void)
{
  int ret;

  ret = nxmutex_lock(&g_bk7258_usbmode_lock);
  if (ret < 0)
    {
      return ret;
    }

  if (g_bk7258_blockdev_leases == 0)
    {
      nxmutex_unlock(&g_bk7258_usbmode_lock);
      return -EINVAL;
    }

  g_bk7258_blockdev_leases--;
  nxmutex_unlock(&g_bk7258_usbmode_lock);
  return OK;
}

uint32_t bk7258_usbmode_media_generation(void)
{
  /* Do not acquire the USB mutex from a preferences-locked path.  Successful
   * MSC return publishes with release ordering above.
   */
  return __atomic_load_n(&g_bk7258_media_generation, __ATOMIC_ACQUIRE);
}

#endif /* CONFIG_BK7258_USBMODE */
