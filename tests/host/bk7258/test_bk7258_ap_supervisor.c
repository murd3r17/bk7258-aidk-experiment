/* SPDX-License-Identifier: Apache-2.0 */

#include <assert.h>
#include <stdio.h>
#include <sys/mman.h>

#include <nuttx/rpmsg/rpmsg.h>
#include <nuttx/sched.h>

#define TICK2MSEC(ticks) (ticks)
#include "bk7258_ap_supervisor.c"

int rpmsg_trysend(struct rpmsg_endpoint *ept, const void *data, int len);

#include "bk7258_usbmode_rpmsg.c"

static clock_t g_now = 100;
static unsigned int g_restarts;
static int g_restart_error;
static bool g_transport_progress = true;

static void new_generation(uint32_t generation)
{
  volatile struct bk7258_ap_boot_state_s *boot = bk7258_ap_boot_state();
  volatile struct bk7258_cpu2_probe_state_s *cpu2 = bk7258_cpu2_probe_state();
  volatile struct bk7258_rptun_control_s *rptun = bk7258_rptun_control();

  *boot = (struct bk7258_ap_boot_state_s)
    {
      .magic = BK7258_AP_BOOT_STATE_MAGIC,
      .version = BK7258_AP_BOOT_STATE_VERSION,
      .size = sizeof(*boot),
      .generation = generation,
      .state = BK7258_AP_STATE_READY,
    };
  *cpu2 = (struct bk7258_cpu2_probe_state_s)
    {
      .magic = BK7258_CPU2_PROBE_STATE_MAGIC,
      .version = BK7258_CPU2_PROBE_STATE_VERSION,
      .size = sizeof(*cpu2),
      .generation = generation,
      .state = BK7258_CPU2_PROBE_STATE_SCHEDULER_ONLINE,
    };
  *rptun = (struct bk7258_rptun_control_s)
    {
      .magic = BK7258_RPTUN_CONTROL_MAGIC,
      .version = BK7258_RPTUN_CONTROL_VERSION,
      .size = sizeof(*rptun),
      .generation = generation,
      .state = BK7258_RPTUN_STATE_CONNECTED,
      .flags = BK7258_RPTUN_FLAG_AP_RPTUN_READY | BK7258_RPTUN_FLAG_AP_READY,
    };
}

int bk7258_ap_restart(uint32_t timeout_ms)
{
  assert(timeout_ms > 0);
  assert(bk7258_rptun_control()->state == BK7258_RPTUN_STATE_FAULTED);
  g_restarts++;
  if (g_restart_error == 0)
    {
      new_generation(bk7258_ap_boot_state()->generation + 1);
    }

  return g_restart_error;
}

clock_t clock_systime_ticks(void)
{
  return g_now;
}

int nxmutex_lock(mutex_t *lock)
{
  return -pthread_mutex_lock(lock);
}

int nxmutex_unlock(mutex_t *lock)
{
  return -pthread_mutex_unlock(lock);
}

bool bk7258_rpmsg_health_ready(void)
{
  return true;
}

static uint32_t g_product_flags;

int bk7258_rpmsg_health_probe(uint32_t generation, uint32_t timeout_ms,
                             struct bk7258_rpmsg_health_result_s *result)
{
  assert(timeout_ms > 0);
  result->generation = generation;
  result->sequence = 1;
  result->product_flags = g_product_flags;
  return g_transport_progress ? 0 : -ETIMEDOUT;
}

static struct bk7258_ap_supervisor_status_s sample(clock_t advance,
                                                    bool secondary_runs)
{
  struct bk7258_ap_supervisor_status_s status;

  g_now += advance;
  bk7258_ap_boot_state()->heartbeat++;
  if (g_transport_progress &&
      bk7258_rptun_control()->state == BK7258_RPTUN_STATE_CONNECTED)
    {
      bk7258_rptun_control()->cp_rx_sequence++;
      bk7258_rptun_control()->ap_rx_sequence++;
    }

  if (secondary_runs)
    {
      bk7258_cpu2_probe_state()->heartbeat++;
    }

  assert(bk7258_ap_supervisor_monitor());
  assert(bk7258_ap_supervisor_get_status(&status) == 0);
  return status;
}


static struct rpmsg_device g_ap = { .cpuname = "ap" };
static rpmsg_ept_cb_t g_usbmode_cb;
static struct bk7258_usbmode_rpmsg_message_s g_late_reply;
static unsigned int g_wire_calls;
static unsigned int g_reply_posts;
static bool g_inject_cpu2_timeout;
static bool g_replay_stale_reply;

const char *rpmsg_get_cpuname(struct rpmsg_device *rdev)
{
  return rdev->cpuname;
}

int rpmsg_create_ept(struct rpmsg_endpoint *ept, struct rpmsg_device *rdev,
                     const char *name, uint32_t src, uint32_t dest,
                     rpmsg_ept_cb_t cb, rpmsg_ns_unbind_cb_t unbind)
{
  assert(strcmp(name, "bk7258-usbmode-v1") == 0);
  assert(src == RPMSG_ADDR_ANY && dest == RPMSG_ADDR_ANY && unbind == NULL);
  ept->rdev = rdev;
  ept->dest_addr = 7;
  g_usbmode_cb = cb;
  return 0;
}

void rpmsg_destroy_ept(struct rpmsg_endpoint *ept)
{
  assert(ept->rdev == &g_ap);
  g_usbmode_cb = NULL;
}

int nxsem_post(sem_t *sem)
{
  assert(sem == &g_bk7258_usbmode_rpmsg.reply_sem);
  g_reply_posts++;
  return 0;
}

int nxsem_trywait(sem_t *sem)
{
  (void)sem;
  return -EAGAIN;
}

int nxsem_tickwait_uninterruptible(sem_t *sem, int ticks)
{
  (void)sem;
  (void)ticks;
  assert(0 && "the simulated transport delivers replies synchronously");
  return -ETIMEDOUT;
}

int nxsig_usleep(uint32_t usec)
{
  (void)usec;
  assert(0 && "the test must not poll for an endpoint");
  return -EIO;
}

int rpmsg_trysend(struct rpmsg_endpoint *ept, const void *data, int len)
{
  struct bk7258_usbmode_rpmsg_message_s reply;
  unsigned int posts = g_reply_posts;

  assert(ept == &g_bk7258_usbmode_rpmsg.endpoint);
  assert(len == (int)sizeof(reply) && g_usbmode_cb != NULL);
  memcpy(&reply, data, sizeof(reply));
  assert(reply.command == BK7258_USBMODE_RPMSG_GET);
  reply.command = BK7258_USBMODE_RPMSG_REPLY;
  reply.mode = BK7258_USBMODE_CDC;
  g_wire_calls++;

  if (g_inject_cpu2_timeout)
    {
      struct bk7258_ap_supervisor_status_s status = sample(2500, false);

      assert(status.state == BK7258_AP_SUPERVISOR_FAULTED);
      assert(status.reason == BK7258_AP_SUPERVISOR_REASON_SECONDARY_TIMEOUT);
      assert(status.primary_age_ms == 0 && status.transport_age_ms == 0);
      assert(bk7258_rptun_control()->error == ETIMEDOUT);
      g_late_reply = reply;
      g_late_reply.mode = BK7258_USBMODE_MSC;
      reply = g_late_reply;
    }

  if (g_replay_stale_reply)
    {
      assert(reply.session == g_late_reply.session);
      assert(reply.sequence != g_late_reply.sequence);
      assert(g_usbmode_cb(ept, &g_late_reply, sizeof(g_late_reply), 7,
                          ept->priv) == 0);
      assert(g_reply_posts == posts);
    }

  assert(g_usbmode_cb(ept, &reply, sizeof(reply), 7, ept->priv) == 0);
  assert(g_reply_posts == posts + 1);
  return len;
}

static void test_cpu2_fault_during_usbmode(void)
{
  struct bk7258_usbmode_rpmsg_dev_s *usb = &g_bk7258_usbmode_rpmsg;
  enum bk7258_usbmode_e mode;
  unsigned int faulted_sends;
  unsigned int restarts = g_restarts;

  g_transport_progress = true;
  usb->session = 17;
  assert(bk7258_ap_supervisor_recover(5000) == 0);
  bk7258_usbmode_rpmsg_device_created(&g_ap, usb);
  for (unsigned int i = 0; i < 20; i++)
    {
      struct bk7258_mmcsd_info_s info;
      uint32_t generation = bk7258_rptun_control()->generation;

      assert(sample(250, true).state == BK7258_AP_SUPERVISOR_ARMING);
      assert(sample(250, true).state == BK7258_AP_SUPERVISOR_HEALTHY);
      assert(usb->endpoint_generation == generation);

      mode = BK7258_USBMODE_NONE;
      g_inject_cpu2_timeout = true;
      assert(bk7258_usbmode_rpmsg_get(&mode, 20) == -ENOTCONN);
      g_inject_cpu2_timeout = false;
      assert(mode == BK7258_USBMODE_NONE && usb->waiting_sequence == 0);
      assert(!usb->reply_valid);

      faulted_sends = g_wire_calls;
      assert(bk7258_usbmode_rpmsg_set(BK7258_USBMODE_CDC, &mode, 20) == -ENOTCONN);
      assert(bk7258_mmcsd_info(&info, 20) == -ENOTCONN);
      assert(g_wire_calls == faulted_sends);

      bk7258_usbmode_rpmsg_device_destroy(&g_ap, usb);
      assert(bk7258_ap_supervisor_recover(5000) == 0);
      bk7258_usbmode_rpmsg_device_created(&g_ap, usb);
      assert(usb->endpoint_generation == generation + 1);

      g_replay_stale_reply = true;
      assert(bk7258_usbmode_rpmsg_get(&mode, 20) == 0);
      g_replay_stale_reply = false;
      assert(mode == BK7258_USBMODE_CDC && g_wire_calls == faulted_sends + 1);
    }

  assert(g_restarts == restarts + 21);
  assert(g_wire_calls == 40);
  puts("20 CPU2 timeout/RPTUN/USBMODE cycles: no send on fault, stale reply discarded");
}

int main(void)
{
  uintptr_t base = BK7258_RPTUN_SHMEM_BASE;
  size_t length = BK7258_SHARED_RAM_BASE - base + 4096;
  void *shared = mmap((void *)base, length, PROT_READ | PROT_WRITE,
                      MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE,
                      -1, 0);
  struct bk7258_ap_supervisor_s *priv = &g_bk7258_ap_supervisor;
  struct bk7258_ap_supervisor_status_s status;

  assert(shared == (void *)base);
  bk7258_ap_supervisor_status_initialize(priv);
  priv->initialized = true;
  new_generation(1);

  assert(sample(0, true).state == BK7258_AP_SUPERVISOR_ARMING);
  assert(sample(250, true).state == BK7258_AP_SUPERVISOR_HEALTHY);
  assert(sample(750, false).state == BK7258_AP_SUPERVISOR_HEALTHY);
  status = sample(250, false);
  assert(status.state == BK7258_AP_SUPERVISOR_SUSPECT);
  assert(status.reason == BK7258_AP_SUPERVISOR_REASON_SECONDARY_TIMEOUT);
  assert(bk7258_rptun_control()->state == BK7258_RPTUN_STATE_CONNECTED);
  assert(sample(250, true).state == BK7258_AP_SUPERVISOR_HEALTHY);
  puts("delayed CPU2 heartbeat recovers before fault: PASS");

  /* Both vrings advance on every sample. Only a dedicated health reply
   * may assert or retire Wi-Fi readiness during an OTA trial.
   */
  g_product_flags = BK7258_AP_SUPERVISOR_FLAG_WIFI_READY;
  for (int i = 0; i < 8; i++)
    {
      status = sample(250, true);
    }
  assert((status.flags & BK7258_AP_SUPERVISOR_FLAG_WIFI_READY) != 0);
  g_product_flags = 0;
  for (int i = 0; i < 8; i++)
    {
      status = sample(250, true);
    }
  assert((status.flags & BK7258_AP_SUPERVISOR_FLAG_WIFI_READY) == 0);
  puts("product readiness tracks changes during bidirectional traffic: PASS");

  /* A scheduler request alone cannot substitute for a new CPU2 heartbeat. */

  bk7258_cpu2_probe_state()->smp_call_requests++;
  status = sample(2499, false);
  assert(status.state == BK7258_AP_SUPERVISOR_SUSPECT);
  status = sample(1, false);
  assert(status.state == BK7258_AP_SUPERVISOR_FAULTED);
  assert(status.secondary_age_ms == 2500u);
  assert(status.primary_age_ms == 0u && status.transport_age_ms == 0u);
  assert(status.reason == BK7258_AP_SUPERVISOR_REASON_SECONDARY_TIMEOUT);
  assert(status.last_error == -ETIMEDOUT);
  assert(bk7258_rptun_control()->state == BK7258_RPTUN_STATE_FAULTED);
  assert(bk7258_rptun_control()->error == ETIMEDOUT);
  assert(sample(250, true).state == BK7258_AP_SUPERVISOR_FAULTED);
  assert(g_restarts == 0);
  puts("live AP primary, stopped CPU2 heartbeat and fault latch: PASS");

  g_restart_error = -EBUSY;
  assert(bk7258_ap_supervisor_recover(5000) == -EBUSY);
  assert(sample(250, true).state == BK7258_AP_SUPERVISOR_FAULTED);
  assert(bk7258_rptun_control()->generation == 1);

  g_restart_error = 0;
  assert(bk7258_ap_supervisor_recover(5000) == 0);
  assert(g_restarts == 2);
  status = sample(250, true);
  assert(status.generation == 2);
  assert(status.state == BK7258_AP_SUPERVISOR_ARMING);
  assert(sample(250, true).state == BK7258_AP_SUPERVISOR_HEALTHY);
  assert(bk7258_rptun_control()->state == BK7258_RPTUN_STATE_CONNECTED);
  assert(bk7258_rptun_control()->error == 0);
  assert(bk7258_ap_supervisor_recover(5000) == -EALREADY);
  puts("failed recovery preserves generation and successful restart rearms: PASS");

  g_transport_progress = false;
  status = sample(2500, true);
  assert(status.state == BK7258_AP_SUPERVISOR_FAULTED);
  assert(status.reason == BK7258_AP_SUPERVISOR_REASON_RPMSG_TIMEOUT);
  assert(status.primary_age_ms == 0u && status.secondary_age_ms == 0u);
  assert(status.transport_age_ms == 2500u);
  assert(bk7258_rptun_control()->state == BK7258_RPTUN_STATE_FAULTED);
  puts("stalled RPMsg distinguished from CPU2 heartbeat loss: PASS");

  test_cpu2_fault_during_usbmode();

  assert(munmap(shared, length) == 0);
  return 0;
}
