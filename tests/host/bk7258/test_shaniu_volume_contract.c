/* SPDX-License-Identifier: Apache-2.0 */
/* Link both real owners. Only OS mount and USB hardware are replaced.
 * A mounted filesystem must never coexist with writable host export.
 */
#include "bk7258_media_volume.h"
#include <arch/chip/bk7258_ota_rpmsg.h>
#include <arch/chip/bk7258_usbmode.h>
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <unistd.h>

static bool mounted;
static bool host_writable;
static int unmount_error;
static unsigned int exports;
static unsigned int cdc_stops;
#ifdef CONFIG_BK7258_OTA_RPMSG
static unsigned int pair_queries;
static uint32_t pair_state = BK7258_OTA_PAIR_CONFIRMED;
static int pair_error;

int bk7258_ota_rpmsg_pair_status(struct bk7258_ota_pair_snapshot_s *snapshot,
                                uint32_t timeout_ms)
{
  assert(timeout_ms > 0 && timeout_ms <= 5000);
  /* The query can need the RPMsg receiver. Detect waits under the USB
   * mutex, which would also prevent a receiver-side USB status read.
   */

  assert(bk7258_usbmode_get() != BK7258_USBMODE_NONE);
  pair_queries++;
  snapshot->state = pair_state;
  return pair_error;
}
#endif

int mkdir(const char *path, mode_t mode)
{ (void)path; (void)mode; return 0; }
int mount(const char *source, const char *target, const char *type,
          unsigned long flags, const void *data)
{
  (void)source; (void)target; (void)type; (void)flags; (void)data;
  assert(!host_writable);
  mounted = true;
  return 0;
}
int umount(const char *target)
{
  (void)target;
  if (unmount_error) { errno = unmount_error; return -1; }
  mounted = false;
  return 0;
}
int bk7258_usbcdc_initialize(void) { return 0; }
int bk7258_usbcdc_uninitialize(void) { cdc_stops++; return 0; }
int bk7258_usbmsc_initialize(const char *path)
{
  (void)path;
  assert(!mounted); /* Independent observer, not a private owner flag. */
  host_writable = true;
  exports++;
  return 0;
}
int bk7258_usbmsc_uninitialize(void) { host_writable = false; return 0; }
int nxsig_usleep(uint32_t us) { (void)us; return 0; }

#ifdef CONFIG_BK7258_OTA_RPMSG
static void test_trial_export(int transport)
{
  uint32_t generation = bk7258_usbmode_media_generation();
  pair_error = transport;
  pair_state = BK7258_OTA_PAIR_PENDING;
  int ret = bk7258_usbmode_set(BK7258_USBMODE_MSC);
  printf("trial-export transport=%d ret=%d exports=%u cdc_stops=%u queries=%u\n",
         transport, ret, exports, cdc_stops, pair_queries);
  fflush(stdout);
  assert(ret == (transport ? transport : -EROFS));
  assert(!host_writable && exports == 0 && cdc_stops == 0 && pair_queries == 1);
  assert(bk7258_usbmode_get() == BK7258_USBMODE_CDC);
  assert(bk7258_usbmode_media_generation() == generation);

  pair_error = 0;
  pair_state = BK7258_OTA_PAIR_CONFIRMED;
  assert(bk7258_usbmode_set(BK7258_USBMODE_MSC) == 0 && host_writable);
  pair_error = -ENOTCONN;
  unsigned int queries = pair_queries;
  assert(bk7258_usbmode_set(BK7258_USBMODE_CDC) == 0);
  assert(!host_writable && pair_queries == queries);
  assert(bk7258_usbmode_media_generation() == generation + 1u);
}

static void test_trial_write(void)
{
  static const enum bk7258_media_volume_owner_e owners[] =
  {
    BK7258_MEDIA_VOLUME_VISION, BK7258_MEDIA_VOLUME_DISPLAY,
    BK7258_MEDIA_VOLUME_INSTALL, BK7258_MEDIA_VOLUME_PREFERENCES
  };

  pair_state = BK7258_OTA_PAIR_PENDING;
  for (unsigned int i = 0; i < sizeof(owners) / sizeof(owners[0]); i++)
    {
      int ret = bk7258_media_volume_acquire_write(owners[i]);
      printf("trial-write owner=%d ret=%d queries=%u\n",
             owners[i], ret, pair_queries);
      fflush(stdout);
      assert(ret == -EROFS && pair_queries == i + 1u);
      assert(bk7258_media_volume_release(owners[i]) == -EPERM);
      assert(!mounted && !host_writable);
    }

  unsigned int queries = pair_queries;
  assert(bk7258_media_volume_ota_prepare("/mnt/sdnand/test-package") == 0);
  assert(mounted && !host_writable && pair_queries == queries);
  assert(bk7258_media_volume_ota_release() == 0);
  assert(bk7258_media_volume_acquire(BK7258_MEDIA_VOLUME_POWER) == 0);
  assert(bk7258_media_volume_release(BK7258_MEDIA_VOLUME_POWER) == 0);
  assert(pair_queries == queries);

  pair_state = BK7258_OTA_PAIR_CONFIRMED;
  assert(bk7258_media_volume_acquire_write(BK7258_MEDIA_VOLUME_VISION) == 0);
  assert(bk7258_usbmode_set(BK7258_USBMODE_MSC) == -EBUSY);
  assert(bk7258_media_volume_release(BK7258_MEDIA_VOLUME_VISION) == 0);
  assert(bk7258_usbmode_set(BK7258_USBMODE_MSC) == 0 && host_writable);
  assert(bk7258_usbmode_set(BK7258_USBMODE_CDC) == 0 && !host_writable);
}
#endif

int main(int argc, char **argv)
{
  assert(argc == 2);
  assert(bk7258_usbmode_initialize() == 0);
#ifdef CONFIG_BK7258_OTA_RPMSG
  if (!strncmp(argv[1], "trial-", 6))
    {
      alarm(5); /* A lock-order regression must fail instead of hanging. */
      if (!strcmp(argv[1], "trial-msc"))
        {
          test_trial_export(0);
        }
      else if (!strcmp(argv[1], "trial-timeout"))
        {
          test_trial_export(-ETIMEDOUT);
        }
      else
        {
          assert(!strcmp(argv[1], "trial-write"));
          test_trial_write();
        }

      alarm(0);
      puts("CONTRACT_PASS");
      return 0;
    }
#endif
  assert(bk7258_media_volume_ota_prepare("/mnt/sdnand/test-package") == 0);
  assert(mounted && !host_writable);
  if (!strcmp(argv[1], "unmount-failure"))
    {
      unmount_error = EIO;
      assert(bk7258_media_volume_ota_release() == -EIO);
      assert(bk7258_usbmode_set(BK7258_USBMODE_MSC) == -EBUSY);
      assert(exports == 0 && mounted && !host_writable);
      unmount_error = 0;
    }
  else if (!strcmp(argv[1], "local-busy"))
    {
      assert(bk7258_usbmode_set(BK7258_USBMODE_MSC) == -EBUSY);
      assert(exports == 0 && mounted);
    }
  else if (!strcmp(argv[1], "wrong-owner"))
    {
      assert(bk7258_media_volume_release(BK7258_MEDIA_VOLUME_DISPLAY) == -EPERM);
      assert(bk7258_usbmode_set(BK7258_USBMODE_MSC) == -EBUSY);
      assert(exports == 0 && mounted);
    }
  else assert(!strcmp(argv[1], "handoff"));
  assert(bk7258_media_volume_ota_release() == 0);
  assert(!mounted);
  assert(bk7258_usbmode_set(BK7258_USBMODE_MSC) == 0);
  assert(host_writable && exports == 1);
  assert(bk7258_media_volume_acquire(BK7258_MEDIA_VOLUME_DISPLAY) == -EBUSY);
  assert(bk7258_usbmode_set(BK7258_USBMODE_CDC) == 0);
  assert(!host_writable);
  assert(bk7258_media_volume_acquire(BK7258_MEDIA_VOLUME_DISPLAY) == 0);
  assert(bk7258_media_volume_release(BK7258_MEDIA_VOLUME_DISPLAY) == 0);
  puts("CONTRACT_PASS");
  return 0;
}
