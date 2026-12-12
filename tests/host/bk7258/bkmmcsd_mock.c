/* SPDX-License-Identifier: Apache-2.0 */

#include "bkmmcsd_mock.h"
#include <errno.h>
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <nuttx/mmcsd.h>
#include <arch/chip/bk7258_mmcsd_info.h>
#include <arch/chip/bk7258_rptun.h>
#include <arch/chip/bk7258_usbmode_rpmsg.h>

#define GET 1u
#define SET 2u
#define USB_REPLY 3u
#define MMCSD_GET 4u
#define MMCSD_REPLY 5u

static struct rpmsg_device g_device_ap = {"ap"};
static struct rpmsg_device g_device_cp = {"cp"};
static struct bk7258_rptun_control_s g_control =
{
  .magic = BK7258_RPTUN_CONTROL_MAGIC,
  .version = BK7258_RPTUN_CONTROL_VERSION,
  .size = sizeof(g_control),
  .generation = 1u,
  .state = BK7258_RPTUN_STATE_CONNECTED,
};

static struct rpmsg_endpoint *g_cp;
static struct rpmsg_endpoint *g_ap;
static match_cb_t g_match;
static bind_cb_t g_bind;
static device_cb_t g_ap_destroy;
static device_cb_t g_cp_create;
static device_cb_t g_cp_destroy;
static void *g_cp_priv;
static void *g_ap_priv;

static jmp_buf g_waiting;
static int (*g_worker)(int, char **);
static bool g_worker_pending;
static bool g_draining;
static clock_t g_clock;
static enum bk7258_usbmode_e g_mode = BK7258_USBMODE_CDC;
static unsigned int g_lookup_count;
static unsigned int g_cache_lock_count;
static unsigned int g_release_count;
static unsigned int g_mode_set_count;
static bool g_block_exists = true;
static bool g_proc_mounted = true;
static bool g_nodes_exist = true;
static bool g_drop_replies;
static bool g_corrupt_request;
static bool g_rebind_in_worker;
static bool g_inject_bad_replies;
static bool g_fault_before_worker;
static bool g_fault_during_set;
static unsigned int g_posts;
static bool g_seen_cp_to_ap;
static bool g_seen_ap_to_cp;
static uint8_t g_previous_reply[80];
static size_t g_previous_size;

const struct block_operations g_bops = {1};
static const struct block_operations g_foreign_ops = {2};
static struct mmcsd_state_s g_media =
{
  .cache_valid = true,
  .type = 4,
  .cid = {0x12345678, 0x009abcde, 0xfedcba98, 0x76543210},
  .csd = {0x400e0032, 0x5b590000, 0x00000001, 0x02030405},
};

static struct mmcsd_part_s g_part = {&g_media, 247808};
static struct inode g_inode = {{&g_bops}, &g_part};

int bk7258_usbmode_ap_initialize(void);
int bkmmcsd_main(int argc, char **argv);

volatile struct bk7258_rptun_control_s *bk7258_rptun_control(void)
{
  return &g_control;
}

static struct rpmsg_endpoint *peer(struct rpmsg_endpoint *ept)
{
  return ept == g_cp ? g_ap : g_cp;
}

int rpmsg_register_callback(void *priv, device_cb_t created,
                            device_cb_t destroyed, match_cb_t match,
                            bind_cb_t bind)
{
  if (created != NULL)
    {
      g_cp_create = created;
      g_cp_destroy = destroyed;
      g_cp_priv = priv;
      created(&g_device_ap, priv);
    }
  else
    {
      g_ap_priv = priv;
      g_match = match;
      g_bind = bind;
      g_ap_destroy = destroyed;
    }

  return 0;
}

void rpmsg_unregister_callback(void *priv, device_cb_t created,
                               device_cb_t destroyed, match_cb_t match,
                               bind_cb_t bind)
{
  (void)priv;
  (void)created;
  (void)destroyed;
  (void)match;
  (void)bind;
  assert(false);
}

int rpmsg_create_ept(struct rpmsg_endpoint *ept, struct rpmsg_device *dev,
                    const char *name, uint32_t src, uint32_t dst,
                    ept_cb_t recv, void (*unbind)(struct rpmsg_endpoint *))
{
  (void)src;
  (void)dst;
  (void)unbind;
  ept->rdev = dev;
  ept->cb = recv;
  if (dev == &g_device_ap)
    {
      g_cp = ept;
      assert(g_match(&g_device_cp, g_ap_priv, name, 1));
      g_bind(&g_device_cp, g_ap_priv, name, 1);
    }
  else
    {
      g_ap = ept;
    }

  return 0;
}

void rpmsg_destroy_ept(struct rpmsg_endpoint *ept)
{
  ept->rdev = NULL;
}

bool is_rpmsg_ept_ready(struct rpmsg_endpoint *ept)
{
  const struct rpmsg_endpoint *remote = peer(ept);

  return ept->rdev != NULL && remote != NULL && remote->rdev != NULL;
}

const char *rpmsg_get_cpuname(struct rpmsg_device *dev)
{
  return dev->cpu;
}

static int deliver(struct rpmsg_endpoint *ept, void *data, size_t size)
{
  return ept->cb(ept, data, size, 1, ept->priv);
}

int rpmsg_trysend(struct rpmsg_endpoint *ept, const void *data, size_t size)
{
  struct rpmsg_endpoint *remote = peer(ept);
  uint8_t raw[81];
  uint8_t *frame = raw + 1; /* Deliberately unaligned. */
  uint16_t command;

  assert(size <= 80);
  memcpy(frame, data, size);
  memcpy(&command, frame + 6, sizeof(command));
  if (ept == g_cp)
    {
      assert(size == 24);
      g_seen_cp_to_ap = true;
      if (g_corrupt_request)
        {
          unsigned int posts = g_posts;

          frame[20] = 1; /* Reserved mode on MMCSD_GET. */
          assert(deliver(remote, frame, size) == 0);
          assert(g_posts == posts);
        }
      else
        {
          assert(deliver(remote, frame, size) == 0);
          g_worker_pending = true;
        }
    }
  else
    {
      g_seen_ap_to_cp = true;
      assert((command == MMCSD_REPLY && size == 80) ||
             (command == USB_REPLY && size == 24));
      if (g_drop_replies)
        {
          return (int)size;
        }

      if (g_inject_bad_replies)
        {
          unsigned int posts = g_posts;

          assert(g_previous_size == 80);
          /* Previous request ID, same session and operation. */
          assert(deliver(remote, g_previous_reply, g_previous_size) == 0);
          assert(deliver(remote, frame, size - 1) == 0);
          frame[8] ^= 1;
          assert(deliver(remote, frame, size) == 0);
          frame[8] ^= 1;
          frame[6] = USB_REPLY;
          assert(deliver(remote, frame, 24) == 0);
          frame[6] = MMCSD_REPLY;
          assert(g_posts == posts);
        }

      assert(deliver(remote, frame, size) == 0);
      if (g_inject_bad_replies)
        {
          unsigned int posts = g_posts;

          assert(deliver(remote, frame, size) == 0);
          assert(g_posts == posts);
        }

      memcpy(g_previous_reply, frame, size);
      g_previous_size = size;
    }

  return (int)size;
}

int kthread_create(const char *name, int priority, int stack,
                   int (*worker)(int, char **), char *const argv[])
{
  (void)name;
  (void)priority;
  (void)stack;
  (void)argv;
  g_worker = worker;
  return 1;
}

int nxmutex_trylock(mutex_t *mutex)
{
  if (mutex == &g_media.lock)
    {
      g_cache_lock_count++;
    }

  if (*mutex != 0)
    {
      return -EBUSY;
    }

  *mutex = 1;
  return 0;
}

int nxmutex_lock(mutex_t *mutex)
{
  int ret = nxmutex_trylock(mutex);

  assert(ret == 0);
  return ret;
}

int nxmutex_unlock(mutex_t *mutex)
{
  assert(*mutex == 1);
  *mutex = 0;
  return 0;
}

irqstate_t spin_lock_irqsave(spinlock_t *lock)
{
  assert(*lock == 0);
  *lock = 1;
  return 0;
}

void spin_unlock_irqrestore(spinlock_t *lock, irqstate_t flags)
{
  assert(*lock == 1 && flags == 0);
  *lock = 0;
}

clock_t clock_systime_ticks(void)
{
  return g_clock;
}

int nxsig_usleep(unsigned long delay)
{
  (void)delay;
  g_clock++;
  return 0;
}

int nxsem_init(sem_t *sem, int pshared, unsigned int count)
{
  (void)pshared;
  *sem = (int)count;
  return 0;
}

int nxsem_destroy(sem_t *sem)
{
  *sem = 0;
  return 0;
}

int nxsem_post(sem_t *sem)
{
  (*sem)++;
  g_posts++;
  return 0;
}

int nxsem_trywait(sem_t *sem)
{
  if (*sem == 0)
    {
      return -EAGAIN;
    }

  (*sem)--;
  return 0;
}

int nxsem_wait_uninterruptible(sem_t *sem)
{
  assert(g_draining);
  if (nxsem_trywait(sem) < 0)
    {
      longjmp(g_waiting, 1); /* Yield when the real AP worker parks. */
    }

  return 0;
}

int nxsem_tickwait_uninterruptible(sem_t *sem, clock_t ticks)
{
  if (g_worker_pending)
    {
      g_worker_pending = false;
      if (g_fault_before_worker)
        {
          g_control.state = BK7258_RPTUN_STATE_FAULTED;
        }

      g_draining = true;
      if (setjmp(g_waiting) == 0)
        {
          g_worker(0, NULL);
          assert(false);
        }

      g_draining = false;
    }

  if (nxsem_trywait(sem) == 0)
    {
      return 0;
    }

  g_clock += ticks;
  return -ETIMEDOUT;
}

enum bk7258_usbmode_e bk7258_usbmode_get(void)
{
  return g_mode;
}

int bk7258_usbmode_set(enum bk7258_usbmode_e mode)
{
  g_mode_set_count++;
  g_mode = mode;
  if (g_fault_during_set)
    {
      g_control.state = BK7258_RPTUN_STATE_FAULTED;
    }
  return 0;
}

int mock_stat(const char *path, struct stat *st)
{
  assert(g_draining);
  memset(st, 0, sizeof(*st));
  assert(strcmp(path, "/proc/mmcsd/cid0") == 0 ||
         strcmp(path, "/proc/mmcsd/csd0") == 0 ||
         strcmp(path, "/proc/mmcsd/type0") == 0);
  if (g_nodes_exist)
    {
      st->st_mode = S_IFREG;
      return 0;
    }

  errno = ENOENT;
  return -1;
}

int mock_statfs(const char *path, struct statfs *st)
{
  assert(g_draining && strcmp(path, "/proc") == 0);
  if (g_rebind_in_worker)
    {
      g_rebind_in_worker = false;
      g_ap_destroy(&g_device_cp, g_ap_priv);
      g_bind(&g_device_cp, g_ap_priv, "bk7258-usbmode-v1", 1);
    }

  st->f_type = g_proc_mounted ? PROCFS_MAGIC : 0;
  return 0;
}

int find_blockdriver(const char *path, int flags, struct inode **inode)
{
  assert(g_draining && strcmp(path, "/dev/mmcsd0") == 0);
  assert(flags == MS_RDONLY);
  if (!g_block_exists)
    {
      return -ENOENT;
    }

  g_lookup_count++;
  *inode = &g_inode;
  return 0;
}

void inode_release(struct inode *inode)
{
  assert(inode == &g_inode);
  g_release_count++;
}

static struct bk7258_mmcsd_info_s query(void)
{
  struct bk7258_mmcsd_info_s info;

  assert(bk7258_mmcsd_info(&info, 100) == 0);
  assert(g_lookup_count == g_release_count);
  assert(g_mode_set_count == 0);
  return info;
}

static void reconnect(void)
{
  g_cp_destroy(&g_device_ap, g_cp_priv);
  g_ap_destroy(&g_device_cp, g_ap_priv);
  g_control.state = BK7258_RPTUN_STATE_CONNECTING;
  g_control.generation++;
  g_cp_create(&g_device_ap, g_cp_priv);
  g_control.state = BK7258_RPTUN_STATE_CONNECTED;
}

static void check_cache(void)
{
  struct bk7258_mmcsd_info_s info = query();

  assert(info.type == BK7258_MMCSD_SD && info.cache_status == 0);
  assert(memcmp(info.cid, g_media.cid, sizeof(info.cid)) == 0);
  assert(memcmp(info.csd, g_media.csd, sizeof(info.csd)) == 0);
  assert(info.blockdev_status == 0 && info.procfs_status == 0);
  assert(info.nodes_status == 0 && info.usb_mode == BK7258_USBMODE_CDC);
  assert(g_seen_cp_to_ap && g_seen_ap_to_cp);
}

int main(void)
{
  struct bk7258_mmcsd_info_s info;
  unsigned int lookups;
  unsigned int cache_locks;
  char *cli[] = {"bkmmcsd", "info", NULL};
  char *bad[] = {"bkmmcsd", "mount", NULL};
  enum bk7258_usbmode_e mode = BK7258_USBMODE_NONE;

  assert(bk7258_usbmode_ap_initialize() == 0);
  assert(bk7258_usbmode_rpmsg_initialize() == 0);
  check_cache();
  puts("PASS CP request -> AP worker -> CP response and CID/CSD cache");

  g_inject_bad_replies = true;
  check_cache();
  g_inject_bad_replies = false;
  puts("PASS late request ID, wrong session/type/length, duplicate reply");

  g_drop_replies = true;
  assert(bk7258_mmcsd_info(&info, 100) == -ETIMEDOUT);
  g_drop_replies = false;
  g_corrupt_request = true;
  assert(bk7258_mmcsd_info(&info, 100) == -ETIMEDOUT);
  g_corrupt_request = false;
  check_cache();
  puts("PASS AP timeout and invalid request, next request succeeds");

  g_rebind_in_worker = true;
  g_seen_ap_to_cp = false;
  assert(bk7258_mmcsd_info(&info, 100) == -ETIMEDOUT);
  assert(!g_seen_ap_to_cp);
  check_cache();
  puts("PASS stale AP work cannot reply on a newly bound link");

  lookups = g_lookup_count;
  g_block_exists = false;
  info = query();
  assert(info.blockdev_status == -ENOENT && info.cache_status == -ENOENT);
  assert(info.nodes_status == 0 && g_lookup_count == lookups);
  g_block_exists = true;
  puts("PASS unregistered MMCSD independent of procfs node presence");

  g_proc_mounted = false;
  info = query();
  assert(info.procfs_status == -ENODEV && info.nodes_status == -ENODEV);
  assert(info.cache_status == 0 && info.cid[0] == g_media.cid[0]);
  g_proc_mounted = true;
  g_nodes_exist = false;
  info = query();
  assert(info.procfs_status == 0 && info.nodes_status == -ENOENT);
  assert(info.cache_status == 0);
  g_nodes_exist = true;
  puts("PASS procfs unmounted and nodes absent with live driver cache");

  lookups = g_lookup_count;
  cache_locks = g_cache_lock_count;
  g_mode = BK7258_USBMODE_MSC;
  info = query();
  assert(info.usb_mode == BK7258_USBMODE_MSC && info.blockdev_status == 0);
  assert(info.cache_status == -EBUSY && info.cid[0] == 0);
  assert(g_lookup_count == lookups + 1);
  assert(g_cache_lock_count == cache_locks);
  assert(bkmmcsd_main(2, cli) == EXIT_SUCCESS);
  g_mode = BK7258_USBMODE_CDC;
  puts("PASS MSC occupancy leaves media and cache untouched");

  g_media.lock = 1;
  info = query();
  assert(info.cache_status == -EBUSY && info.csd[0] == 0);
  g_media.lock = 0;
  g_media.cache_valid = false;
  info = query();
  assert(info.cache_status == -ENODATA && info.type == 0);
  g_media.cache_valid = true;
  g_inode.u.i_bops = &g_foreign_ops;
  info = query();
  assert(info.cache_status == -ENOTBLK && info.type == 0);
  g_inode.u.i_bops = &g_bops;
  puts("PASS busy, unprobed and foreign block inode cache cases");

  assert(bk7258_usbmode_rpmsg_get(&mode, 100) == 0);
  assert(mode == BK7258_USBMODE_CDC && g_previous_size == 24);
  assert(bk7258_usbmode_rpmsg_set(BK7258_USBMODE_MSC, &mode, 100) == 0);
  assert(mode == BK7258_USBMODE_MSC && g_previous_size == 24);
  assert(g_mode_set_count == 1);
  g_mode = BK7258_USBMODE_CDC;
  puts("PASS legacy USBMODE GET/SET 24-byte reply");

  assert(bkmmcsd_main(2, bad) == EXIT_FAILURE);
  assert(bkmmcsd_main(2, cli) == EXIT_SUCCESS);
  g_drop_replies = true;
  assert(bkmmcsd_main(2, cli) == EXIT_FAILURE);
  puts("PASS CP CLI success, argument rejection and timeout");
  g_drop_replies = false;

  g_fault_before_worker = true;
  mode = BK7258_USBMODE_NONE;
  assert(bk7258_usbmode_rpmsg_set(BK7258_USBMODE_MSC, &mode, 100) ==
         -ENOTCONN);
  assert(g_mode == BK7258_USBMODE_CDC && g_mode_set_count == 1);
  assert(mode == BK7258_USBMODE_NONE);
  assert(bk7258_usbmode_rpmsg_get(&mode, 100) == -ENOTCONN);
  g_fault_before_worker = false;
  reconnect();
  assert(bk7258_usbmode_rpmsg_get(&mode, 100) == 0);
  assert(mode == BK7258_USBMODE_CDC);
  puts("PASS queued SET skipped on fault, slot reusable on new generation");

  g_fault_during_set = true;
  mode = BK7258_USBMODE_NONE;
  g_seen_ap_to_cp = false;
  assert(bk7258_usbmode_rpmsg_set(BK7258_USBMODE_MSC, &mode, 100) ==
         -ENOTCONN);
  assert(g_mode_set_count == 2 && g_mode == BK7258_USBMODE_MSC);
  assert(mode == BK7258_USBMODE_NONE && !g_seen_ap_to_cp);
  g_fault_during_set = false;
  reconnect();
  assert(bk7258_usbmode_rpmsg_get(&mode, 100) == 0);
  assert(mode == BK7258_USBMODE_MSC);
  puts("PASS started SET may finish locally; old reply suppressed, new link observes mode");
  return 0;
}
