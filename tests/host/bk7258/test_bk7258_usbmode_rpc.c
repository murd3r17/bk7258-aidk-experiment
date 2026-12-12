/* SPDX-License-Identifier: Apache-2.0 */

#include <assert.h>
#include <stdio.h>
#include <string.h>

#include <nuttx/rpmsg/rpmsg.h>

#define TEST_BK7258_RPTUN_CORE 1
#include <arch/chip/bk7258_rptun.h>

int rpmsg_trysend(struct rpmsg_endpoint *endpoint, const void *data, int len);

#include "bk7258_usbmode_rpmsg.c"

static unsigned int g_posts;
static struct bk7258_rptun_control_s g_control =
{
  .magic = BK7258_RPTUN_CONTROL_MAGIC,
  .version = BK7258_RPTUN_CONTROL_VERSION,
  .size = sizeof(g_control),
  .generation = 1u,
  .state = BK7258_RPTUN_STATE_CONNECTED,
};

volatile struct bk7258_rptun_control_s *bk7258_rptun_control(void)
{
  return &g_control;
}

int nxsem_post(sem_t *sem)
{
  (void)sem;
  g_posts++;
  return 0;
}

#ifdef CONFIG_BK7258_AP_CORE

static unsigned int g_sent;
static unsigned int g_size;
static int g_send_error;
static struct bk7258_mmcsd_rpmsg_reply_s g_wire;

int rpmsg_trysend(struct rpmsg_endpoint *endpoint, const void *data, int len)
{
  assert(endpoint == &g_bk7258_usbmode_rpmsg.endpoint);
  assert(len == (int)sizeof(g_wire.header) || len == (int)sizeof(g_wire));
  g_sent++;
  g_size = len;
  memset(&g_wire, 0xa5, sizeof(g_wire));
  memcpy(&g_wire, data, len);
  return g_send_error ? g_send_error : len;
}

static int receive(struct bk7258_usbmode_rpmsg_message_s *request)
{
  return bk7258_usbmode_rpmsg_server_cb(&g_bk7258_usbmode_rpmsg.endpoint,
                                     request, sizeof(*request), 0u,
                                     &g_bk7258_usbmode_rpmsg);
}

int main(void)
{
  struct bk7258_usbmode_rpmsg_dev_s *priv = &g_bk7258_usbmode_rpmsg;
  struct bk7258_usbmode_rpmsg_message_s queued =
  {
    .magic = BK7258_USBMODE_RPMSG_MAGIC,
    .version = BK7258_USBMODE_RPMSG_VERSION,
    .command = BK7258_USBMODE_RPMSG_SET,
    .session = 19u,
    .sequence = 1u,
    .mode = BK7258_USBMODE_CDC,
  };
  struct bk7258_usbmode_rpmsg_message_s incoming = queued;
  struct bk7258_mmcsd_info_s empty = {0};

  priv->endpoint_generation = g_control.generation;
  priv->endpoint_created = true;
  assert(receive(&queued) == 0);
  assert(priv->request_active && g_posts == 1 && g_sent == 0);

  incoming.command = BK7258_USBMODE_RPMSG_GET;
  incoming.mode = BK7258_USBMODE_NONE;
  incoming.sequence++;
  assert(receive(&incoming) == 0);
  assert(g_sent == 1 && g_size == sizeof(g_wire.header));
  assert(g_wire.header.command == BK7258_USBMODE_RPMSG_REPLY);
  assert(g_wire.header.status == -EBUSY &&
         g_wire.header.sequence == incoming.sequence);
  assert(g_wire.header.session == queued.session);
  assert(priv->request_active && g_posts == 1);
  assert(memcmp(&priv->request, &queued, sizeof(queued)) == 0);

  incoming.command = BK7258_USBMODE_RPMSG_MMCSD_GET;
  incoming.sequence++;
  assert(receive(&incoming) == 0);
  assert(g_sent == 2 && g_size == sizeof(g_wire));
  assert(g_wire.header.command == BK7258_USBMODE_RPMSG_MMCSD_REPLY);
  assert(g_wire.header.status == -EBUSY &&
         g_wire.header.sequence == incoming.sequence);
  assert(memcmp(&g_wire.info, &empty, sizeof(empty)) == 0);

  g_send_error = -EAGAIN;
  incoming.command = BK7258_USBMODE_RPMSG_GET;
  assert(receive(&incoming) == 0);
  assert(g_sent == 3 && priv->request_active && g_posts == 1);
  assert(memcmp(&priv->request, &queued, sizeof(queued)) == 0);

  incoming.magic = 0u;
  assert(receive(&incoming) == 0);
  assert(g_sent == 3 && g_posts == 1);
  puts("USBMODE RPMsg AP busy, MMCSD busy, backpressure and invalid frame: PASS");
  return 0;
}

#else

static struct bk7258_usbmode_rpmsg_message_s g_request;
static struct rpmsg_device g_ap;

int nxmutex_lock(mutex_t *lock)
{
  return -pthread_mutex_lock(lock);
}

int nxmutex_unlock(mutex_t *lock)
{
  return -pthread_mutex_unlock(lock);
}
static unsigned int g_requests;
static enum
{
  SEND_NO_REPLY,
  SEND_BUSY,
  SEND_SUCCESS,
  SEND_FAULT_WITH_REPLY,
  SEND_FAULT_WITH_TIMEOUT,
  SEND_OTHER_GENERATION,
} g_scenario;

clock_t clock_systime_ticks(void)
{
  return 0;
}

int nxsig_usleep(uint32_t us)
{
  (void)us;
  assert(0 && "an established endpoint must not poll for readiness");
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
  assert(ticks == 20);
  if (g_scenario == SEND_FAULT_WITH_TIMEOUT)
    {
      g_control.state = BK7258_RPTUN_STATE_FAULTED;
    }

  return -ETIMEDOUT;
}

static int deliver(void *reply, size_t len)
{
  return bk7258_usbmode_rpmsg_client_cb(&g_bk7258_usbmode_rpmsg.endpoint,
                                     reply, len, 0u,
                                     &g_bk7258_usbmode_rpmsg);
}

int rpmsg_trysend(struct rpmsg_endpoint *endpoint, const void *data, int len)
{
  struct bk7258_usbmode_rpmsg_message_s reply;

  assert(endpoint == &g_bk7258_usbmode_rpmsg.endpoint);
  assert(len == (int)sizeof(g_request));
  memcpy(&g_request, data, len);
  g_requests++;
  if (g_scenario == SEND_NO_REPLY || g_scenario == SEND_FAULT_WITH_TIMEOUT)
    {
      return len;
    }

  reply = g_request;
  reply.command = BK7258_USBMODE_RPMSG_REPLY;
  if (g_scenario == SEND_BUSY)
    {
      unsigned int posts = g_posts;

      reply.sequence--;
      assert(deliver(&reply, sizeof(reply)) == 0);
      assert(g_posts == posts);
      reply.sequence = g_request.sequence;
      reply.status = -EBUSY;
    }

  if (g_scenario == SEND_FAULT_WITH_REPLY)
    {
      g_control.state = BK7258_RPTUN_STATE_FAULTED;
    }
  else if (g_scenario == SEND_OTHER_GENERATION)
    {
      g_control.generation++;
    }

  reply.mode = BK7258_USBMODE_CDC;
  assert(deliver(&reply, sizeof(reply)) == 0);
  return len;
}

int main(void)
{
  struct bk7258_usbmode_rpmsg_dev_s *priv = &g_bk7258_usbmode_rpmsg;
  enum bk7258_usbmode_e mode;
  struct bk7258_mmcsd_rpmsg_reply_s busy = {0};

  priv->endpoint.rdev = &g_ap;
  priv->endpoint.dest_addr = 7u;
  priv->endpoint_generation = g_control.generation;
  priv->endpoint_created = true;
  priv->session = 19u;
  assert(bk7258_usbmode_rpmsg_set(BK7258_USBMODE_CDC, &mode, 20) ==
         -ETIMEDOUT);
  assert(g_requests == 1 && priv->waiting_sequence == 0);
  g_scenario = SEND_BUSY;
  assert(bk7258_usbmode_rpmsg_get(&mode, 20) == -EBUSY);
  assert(g_requests == 2 && g_posts == 1 && priv->waiting_sequence == 0);

  busy.header = g_request;
  busy.header.command = BK7258_USBMODE_RPMSG_MMCSD_REPLY;
  busy.header.status = -EBUSY;
  busy.header.sequence++;
  priv->waiting_sequence = busy.header.sequence;
  priv->waiting_command = BK7258_USBMODE_RPMSG_MMCSD_REPLY;
  assert(deliver(&busy, sizeof(busy)) == 0);
  assert(priv->reply_valid && priv->reply.status == -EBUSY && g_posts == 2);
  puts("USBMODE RPMsg CP timeout, late reply, busy reply and MMCSD busy: PASS");

  mode = BK7258_USBMODE_NONE;
  g_scenario = SEND_FAULT_WITH_REPLY;
  assert(bk7258_usbmode_rpmsg_get(&mode, 20) == -ENOTCONN);
  assert(g_requests == 3 && priv->waiting_sequence == 0);
  assert(mode == BK7258_USBMODE_NONE);
  assert(bk7258_usbmode_rpmsg_set(BK7258_USBMODE_CDC, &mode, 20) ==
         -ENOTCONN);
  assert(g_requests == 3);

  g_control.generation++;
  g_control.state = BK7258_RPTUN_STATE_CONNECTED;
  priv->endpoint_generation = g_control.generation;
  g_scenario = SEND_SUCCESS;
  assert(bk7258_usbmode_rpmsg_get(&mode, 20) == 0);
  assert(g_requests == 4 && mode == BK7258_USBMODE_CDC);

  mode = BK7258_USBMODE_NONE;
  g_scenario = SEND_FAULT_WITH_TIMEOUT;
  assert(bk7258_usbmode_rpmsg_get(&mode, 20) == -ENOTCONN);
  assert(g_requests == 5 && mode == BK7258_USBMODE_NONE);

  g_control.generation++;
  g_control.state = BK7258_RPTUN_STATE_CONNECTED;
  priv->endpoint_generation = g_control.generation;
  g_scenario = SEND_OTHER_GENERATION;
  assert(bk7258_usbmode_rpmsg_get(&mode, 20) == -ENOTCONN);
  assert(g_requests == 6 && mode == BK7258_USBMODE_NONE);
  puts("USBMODE RPMsg CP fault with reply, fault with timeout, generation change, recovery: PASS");
  return 0;
}

#endif
