/* SPDX-License-Identifier: Apache-2.0 */
#include <nuttx/config.h>
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <unistd.h>

#include "bk7258_enomem_heap.h"
#include "bk7258_preferences_storage.h"
#include "bk7258_media_volume.h"
#ifdef CONFIG_BK7258_USBMODE
#  include <arch/chip/bk7258_usbmode.h>
#endif

#define PREFERENCES_MOUNT "/mnt/sdnand"

static bool g_preferences_mounted;
static bool g_preferences_leased;
#ifdef CONFIG_BK7258_KVDB_ATOMIC_SNAPSHOT
static pid_t g_preferences_legacy_owner;
#endif

static int preferences_errno(void)
{
  return errno > 0 ? -errno : -EIO;
}

static int preferences_close(void)
{
  int ret;

#ifdef CONFIG_BK7258_KVDB_ATOMIC_SNAPSHOT
  __atomic_store_n(&g_preferences_legacy_owner, 0, __ATOMIC_RELEASE);
#endif

  if (g_preferences_mounted)
    {
      if (umount(PREFERENCES_MOUNT) < 0)
        {
          ret = preferences_errno();
          if (ret == -ENOMEM)
            {
              bk7258_enomem_note("preferences.umount", ret, 0);
            }

          return ret;
        }

      g_preferences_mounted = false;
      bk7258_enomem_storage_observe(false, g_preferences_leased, false);
    }

  if (g_preferences_leased)
    {
      ret = bk7258_media_volume_release(BK7258_MEDIA_VOLUME_PREFERENCES);
      if (ret < 0)
        {
          if (ret == -ENOMEM)
            {
              bk7258_enomem_note("preferences.lease-release", ret, 0);
            }

          return ret;
        }

      g_preferences_leased = false;
      bk7258_enomem_storage_observe(g_preferences_mounted, false, false);
    }

  return 0;
}

int bk7258_preferences_storage_end(int status)
{
  int ret = preferences_close();
  return status < 0 ? status : ret;
}

static int preferences_begin(unsigned long flags)
{
  int ret;

  bk7258_enomem_storage_observe(g_preferences_mounted, g_preferences_leased,
                               true);

  /* Retry retained cleanup before acquiring anything new. */

  ret = preferences_close();
  if (ret < 0)
    {
      return ret;
    }

  ret = (flags & MS_RDONLY) != 0 ?
        bk7258_media_volume_acquire(BK7258_MEDIA_VOLUME_PREFERENCES) :
        bk7258_media_volume_acquire_write(BK7258_MEDIA_VOLUME_PREFERENCES);
  if (ret < 0)
    {
      if (ret == -ENOMEM)
        {
          bk7258_enomem_note("preferences.lease-acquire", ret, 0);
        }

      return ret;
    }

  g_preferences_leased = true;
  bk7258_enomem_storage_observe(false, true, false);
  if ((mkdir("/mnt", 0777) < 0 && errno != EEXIST) ||
      (mkdir(PREFERENCES_MOUNT, 0777) < 0 && errno != EEXIST))
    {
      ret = preferences_errno();
      if (ret == -ENOMEM)
        {
          bk7258_enomem_note("preferences.mkdir", ret, 0);
        }

      return bk7258_preferences_storage_end(ret);
    }

  /* Never adopt or unmount an existing foreign mount. */

  if (mount(CONFIG_BK7258_PREFERENCES_BLOCKDEV, PREFERENCES_MOUNT,
            "fatfs", flags, NULL) < 0)
    {
      ret = preferences_errno();
      if (ret == -ENOMEM)
        {
          bk7258_enomem_note("preferences.mount", ret, 0);
        }

      return bk7258_preferences_storage_end(ret);
    }

  g_preferences_mounted = true;
  bk7258_enomem_storage_observe(true, true, false);
  return 0;
}

int bk7258_preferences_storage_begin(void)
{
  return preferences_begin(0);
}

int bk7258_preferences_storage_begin_readonly(void)
{
  return preferences_begin(MS_RDONLY);
}

#ifdef CONFIG_BK7258_KVDB_ATOMIC_SNAPSHOT
int bk7258_preferences_storage_begin_legacy(void)
{
  int ret = bk7258_preferences_storage_begin_readonly();

  if (ret == 0)
    {
      __atomic_store_n(&g_preferences_legacy_owner, gettid(),
                       __ATOMIC_RELEASE);
    }

  return ret;
}

bool bk7258_preferences_storage_legacy_owned(void)
{
  pid_t owner = __atomic_load_n(&g_preferences_legacy_owner, __ATOMIC_ACQUIRE);
  return owner != 0 && owner == gettid();
}
#endif

uint32_t bk7258_preferences_storage_generation(void)
{
#ifdef CONFIG_BK7258_USBMODE
  return bk7258_usbmode_media_generation();
#else
  return 0;
#endif
}
