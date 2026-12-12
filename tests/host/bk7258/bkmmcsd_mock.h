/* SPDX-License-Identifier: Apache-2.0 */

#ifndef BKMMCSD_MOCK_H
#define BKMMCSD_MOCK_H

#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>

#define FAR
#define MS_RDONLY 1
#define PROCFS_MAGIC 0x434f5250u
#define RPMSG_ADDR_ANY UINT32_MAX
#define NXMUTEX_INITIALIZER 0
#define SP_UNLOCKED 0
#define SEM_PRIO_NONE 0
#define OK 0
#ifndef ENOTBLK
#  define ENOTBLK 15
#endif
#define MSEC2TICK(ms) (ms)

#ifndef S_IFBLK
#  define S_IFBLK 0060000
#endif
#ifndef S_ISBLK
#  define S_ISBLK(mode) (((mode) & S_IFMT) == S_IFBLK)
#endif
#ifndef S_ISREG
#  define S_ISREG(mode) (((mode) & S_IFMT) == S_IFREG)
#endif

typedef int mutex_t;
typedef int spinlock_t;
typedef unsigned int irqstate_t;
typedef int bkmmcsd_mock_sem_t;
#define sem_t bkmmcsd_mock_sem_t

struct rpmsg_device
{
  const char *cpu;
};

struct rpmsg_endpoint;
typedef int (*ept_cb_t)(struct rpmsg_endpoint *, void *, size_t,
                        uint32_t, void *);
struct rpmsg_endpoint
{
  struct rpmsg_device *rdev;
  void *priv;
  ept_cb_t cb;
};

typedef void (*device_cb_t)(struct rpmsg_device *, void *);
typedef bool (*match_cb_t)(struct rpmsg_device *, void *, const char *,
                           uint32_t);
typedef void (*bind_cb_t)(struct rpmsg_device *, void *, const char *,
                          uint32_t);

int rpmsg_register_callback(void *priv, device_cb_t created,
                            device_cb_t destroyed, match_cb_t match,
                            bind_cb_t bind);
void rpmsg_unregister_callback(void *priv, device_cb_t created,
                               device_cb_t destroyed, match_cb_t match,
                               bind_cb_t bind);
int rpmsg_create_ept(struct rpmsg_endpoint *ept, struct rpmsg_device *dev,
                    const char *name, uint32_t src, uint32_t dst,
                    ept_cb_t recv, void (*unbind)(struct rpmsg_endpoint *));
void rpmsg_destroy_ept(struct rpmsg_endpoint *ept);
bool is_rpmsg_ept_ready(struct rpmsg_endpoint *ept);
const char *rpmsg_get_cpuname(struct rpmsg_device *dev);
int rpmsg_trysend(struct rpmsg_endpoint *ept, const void *data, size_t size);

int kthread_create(const char *name, int priority, int stack,
                   int (*worker)(int, char **), char *const argv[]);
int nxmutex_lock(mutex_t *mutex);
int nxmutex_trylock(mutex_t *mutex);
int nxmutex_unlock(mutex_t *mutex);
irqstate_t spin_lock_irqsave(spinlock_t *lock);
void spin_unlock_irqrestore(spinlock_t *lock, irqstate_t flags);
clock_t clock_systime_ticks(void);
int nxsig_usleep(unsigned long delay);
int nxsem_init(sem_t *sem, int pshared, unsigned int count);
int nxsem_destroy(sem_t *sem);
int nxsem_post(sem_t *sem);
int nxsem_trywait(sem_t *sem);
int nxsem_wait_uninterruptible(sem_t *sem);
int nxsem_tickwait_uninterruptible(sem_t *sem, clock_t ticks);

struct statfs
{
  uint32_t f_type;
};

int mock_stat(const char *path, struct stat *st);
int mock_statfs(const char *path, struct statfs *st);
#define stat(path, st) mock_stat(path, st)
#define statfs(path, st) mock_statfs(path, st)

struct block_operations
{
  unsigned int mock_tag;
};

struct inode
{
  union
  {
    const struct block_operations *i_bops;
  } u;

  void *i_private;
};

struct mmcsd_state_s
{
  mutex_t lock;
  bool cache_valid;
  uint8_t type;
  uint32_t cid[4];
  uint32_t csd[4];
};

struct mmcsd_part_s
{
  struct mmcsd_state_s *priv;
  unsigned int nblocks;
};

#define IS_SD(type) (((type) & 6u) != 0u)
extern const struct block_operations g_bops;
int find_blockdriver(const char *path, int flags, struct inode **inode);
void inode_release(struct inode *inode);

#endif
