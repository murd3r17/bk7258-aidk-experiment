/* SPDX-License-Identifier: Apache-2.0 */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <errno.h>
#include <inttypes.h>
#include <syslog.h>

#include "bk7258_pm_coord.h"

#define inline_function inline
#define per_cpu_var_smp(array, cpu) (array[cpu])
#define BK7258_AP_IPI_COMMAND_SMP 4
#define BK7258_AP_IPI_PRIMARY_CPU 0
#define BK7258_AP_IPI_SECONDARY_CPU 1
#define BK7258_AP_IPI_PRIMARY_ENDPOINT 1
#define BK7258_AP_IPI_SECONDARY_ENDPOINT 2
#define BK7258_AP_LOGICAL_CPU1 1
#define BK7258_AP_SMP_ERROR_BAD_CPU 1
#define BK7258_IRQ_MAILBOX 10
#define BK7258_AON_CP_SLEEP_VOTE_BIT 1u
#define BK7258_AON_AP1_WFI_BIT 2u
#define BK7258_MAILBOX_WAKE_BIT 4u
#define NVIC_SYSCON_SLEEPDEEP 1u
#define NVIC_SYSCON_SLEEPONEXIT 2u
enum
{
  BK7258_AON_PMU_R3_ADDR,
  BK7258_SYSTICK_CTRL,
  BK7258_SYS_CPU2_EN_LOW,
  BK7258_SYS_CPU2_EN_HIGH,
  BK7258_SYS_CPU2_STATUS_LOW,
  BK7258_SYS_CPU2_STATUS_HIGH,
  NVIC_SYSCON
};

enum
{
  BK7258_PM_AP_TRACE_IPI_ISR,
  BK7258_PM_AP_TRACE_IPI_VOTE,
  BK7258_PM_AP_TRACE_WAKE,
  BK7258_PM_AP_TRACE_DEEP,
  BK7258_PM_AP_TRACE_PENDING_REJ,
  BK7258_PM_AP_TRACE_PENDING_OK,
  BK7258_PM_AP_TRACE_VOTE_REJ,
  BK7258_PM_AP_TRACE_VOTE_OK,
  BK7258_PM_AP_TRACE_AON_SET
};

enum task_deliver_e
{
  SWITCH_NONE,
  SWITCH_HIGHER,
  SWITCH_EQUAL
};

typedef int mailbox_endpoint_t;

struct bk7258_pm_ap_core_trace_s
{
  unsigned int wakeups;
  unsigned int deep_entries;
  unsigned int pending_rejects;
  unsigned int vote_rejects;
  unsigned int aon_sets;
};

struct bk7258_ap_smp_state_s
{
  unsigned int state;
  unsigned int tx_count[2];
  unsigned int send_failures[2];
  unsigned int coalesced_count[2];
  unsigned int rx_count[2];
  unsigned int last_command[2];
  unsigned int call_handler_count[2];
  unsigned int delivered_handler_count[2];
};

struct bk7258_ap_ipi_state_s
{
  unsigned int spurious_count;
};

static volatile struct bk7258_pm_ap_core_trace_s g_bk7258_pm_ap_core_trace[2];
static struct
{
  unsigned int wakeups[2];
  unsigned int deep_entries[2];
  unsigned int pending_rejects[2];
  unsigned int vote_rejects[2];
  unsigned int aon_sets[2];
} g_bk7258_pm_ap_diag;

static struct
{
  bool armed;
  uint32_t int_low;
  uint32_t int_high;
  uint32_t systick;
} g_bk7258_pm_ap_irq_sleep;

static struct bk7258_ap_smp_state_s g_smp;
static struct bk7258_ap_ipi_state_s g_ipi;
static enum task_deliver_e g_delivertasks[2];
static int g_bk7258_ap_smp_pending[2];
static uint32_t g_reg[NVIC_SYSCON + 1];
static unsigned int g_edges;
static bool g_pending_irq;
static bool g_cancel_vote;
static unsigned int g_queued_calls;
static unsigned int g_completed_calls;
static bool g_call_queues_task;
static bool g_pm_is_linked = true;

static uint32_t getreg32(unsigned int reg)
{
  return g_reg[reg];
}

static void putreg32(uint32_t value, unsigned int reg)
{
  g_reg[reg] = value;
}

static void modifyreg32(unsigned int reg, uint32_t clear, uint32_t set)
{
  g_reg[reg] = (g_reg[reg] & ~clear) | set;
}

static bool g_cancel_at_publish;

static void bk7258_pm_aon_update(uint32_t set, uint32_t clear)
{
  if (g_cancel_at_publish && set == BK7258_AON_AP1_WFI_BIT)
    {
      /* CP withdrew its vote and AP0 already observed AP1 as awake. */
      g_reg[BK7258_AON_PMU_R3_ADDR] &= ~BK7258_AON_CP_SLEEP_VOTE_BIT;
    }

  modifyreg32(BK7258_AON_PMU_R3_ADDR, clear, set);
}

static void bk7258_pm_ap_trace_mark(int cpu, int marker)
{
  (void)cpu;
  (void)marker;
}

static void bk7258_pm_ap_diag_publish(void)
{
}

static void bk7258_pm_ap_count_wake(int cpu)
{
  (void)cpu;
}

static bool bk7258_pm_ap_pending(int cpu, unsigned int lo, unsigned int hi)
{
  (void)cpu;
  (void)lo;
  (void)hi;
  if (g_cancel_vote)
    {
      g_reg[BK7258_AON_PMU_R3_ADDR] = 0;
    }

  return g_pending_irq;
}

static int up_send_smp_sched(int cpu)
{
  assert(cpu == 1);
  g_edges++;
  g_bk7258_ap_smp_pending[cpu] = 1;
  return 0;
}

static bool nxsched_switch_running(int cpu, bool equal)
{
  (void)cpu;
  (void)equal;
  assert(false); /* This harness only initiates remote delivery. */
  return false;
}

static struct bk7258_ap_smp_state_s *bk7258_ap_smp_state(void)
{
  return &g_smp;
}

static bool bk7258_ap_smp_state_valid(volatile struct bk7258_ap_smp_state_s *s)
{
  return s == &g_smp;
}

static bool bk7258_sdk_mailbox_rx_is(void *data, mailbox_endpoint_t source,
                                    uint32_t cpu)
{
  (void)data;
  return cpu == 1 && source == BK7258_AP_IPI_PRIMARY_ENDPOINT;
}

static void bk7258_ap_smp_fail(int error)
{
  (void)error;
  assert(false);
}

#define atomic_set_release(dst, value) (*(dst) = (value))
#define atomic_xchg(dst, value) __atomic_exchange_n(dst, value, __ATOMIC_SEQ_CST)
#define atomic_read(dst) (*(dst))
#define CONFIG_SMP_NCPUS 2u
#define BK7258_AP_SMP_STATE_ONLINE 0u
#define BK7258_AP_SMP_STATE_TESTING 1u
#define BK7258_AP_SMP_STATE_PASSED 2u
#define BK7258_AP_SMP_ERROR_SEND 2
#define BK7258_AP_HEALTH_CPU 1u
#define BK7258_AP_HEALTH_STALL_FIRST_MS 1000u
#define BK7258_AON_AP_WFI_BITS (BK7258_AON_AP1_WFI_BIT | 4u)
#define up_cpu_index() 0
#define OK 0
#define bk7258_ap_ipi_encode(type, seq) (type)
static struct { uint32_t heartbeat; } g_cpu2;
#define bk7258_cpu2_probe_state() (&g_cpu2)
static int g_send_result;
static int bk7258_ap_ipi_send(int type, int seq, int cpu, bool fatal)
{
  assert(type == BK7258_AP_IPI_COMMAND_SMP && seq == 0 && cpu == 1 && !fatal);
  g_edges++;
  return g_send_result;
}

@SEND@
@HEALTH@

static int nxsched_smp_call_handler(int irq, void *ctx, void *p)
{
  (void)irq;
  (void)ctx;
  (void)p;
  assert(!g_bk7258_pm_ap_irq_sleep.armed);
  assert((g_reg[NVIC_SYSCON] & NVIC_SYSCON_SLEEPONEXIT) == 0);
  g_completed_calls += g_queued_calls;
  if (g_queued_calls != 0 && g_call_queues_task)
    {
      g_delivertasks[1] = SWITCH_HIGHER;
    }

  g_queued_calls = 0;
  return 0;
}

static void nxsched_process_delivered(int cpu)
{
  assert(cpu == 1);
  assert(!g_bk7258_pm_ap_irq_sleep.armed);
  assert((g_reg[NVIC_SYSCON] & NVIC_SYSCON_SLEEPONEXIT) == 0);
  g_delivertasks[cpu] = SWITCH_NONE;
}

/* The runner substitutes the fixed kernel and Team source functions. */
@DELIVER@
@PM@

static volatile bool g_bk7258_pm_peer_release_pending;
static unsigned int g_release_calls;

static bool release_peer(void)
{
  if (++g_release_calls == 1)
    {
      /* Another PWC interrupt arrives before the old completion returns. */
      __atomic_store_n(&g_bk7258_pm_peer_release_pending, true,
                       __ATOMIC_RELEASE);
    }

  return g_release_calls != 2;
}

static bool (*bk7258_pm_ap_release_peer)(void) = release_peer;
@RETRY@

static void receive(void)
{
  int type = BK7258_AP_IPI_COMMAND_SMP;
  int local_cpu = 1;
  unsigned int command = 4;
  void *data = NULL;
  struct bk7258_ap_ipi_state_s *state = &g_ipi;

@RX@
}

static void observe_delivery(unsigned int tasks, unsigned int calls)
{
  assert(g_smp.delivered_handler_count[1] == tasks);
  assert(g_completed_calls == calls);
  assert(g_delivertasks[1] == SWITCH_NONE);
  assert(g_bk7258_ap_smp_pending[1] == 0);
  assert(!g_bk7258_pm_ap_irq_sleep.armed);
  assert(g_reg[BK7258_SYSTICK_CTRL] == 3u);
  assert(g_reg[BK7258_SYS_CPU2_EN_LOW] == 0x12u);
  assert(g_reg[BK7258_SYS_CPU2_EN_HIGH] == 0x34u);
}

static void request_work(void)
{
  g_queued_calls++;
  nxsched_deliver_task(0, 1, SWITCH_HIGHER);
}

int main(void)
{
  unsigned int armed_edges;

  g_reg[BK7258_SYSTICK_CTRL] = 3u;
  g_reg[BK7258_SYS_CPU2_EN_LOW] = 0x12u;
  g_reg[BK7258_SYS_CPU2_EN_HIGH] = 0x34u;

  request_work();
  receive();
  observe_delivery(1, 1);
  puts("ordinary scheduler IPI: delivered task and SMP call");

  g_reg[BK7258_AON_PMU_R3_ADDR] = BK7258_AON_CP_SLEEP_VOTE_BIT;
  g_pending_irq = true;
  request_work();
  receive();
  observe_delivery(2, 2);
  puts("pending IRQ rejects standby: task and SMP call retained");

  g_pending_irq = false;
  g_cancel_vote = true;
  request_work();
  receive();
  observe_delivery(3, 3);
  g_cancel_vote = false;
  puts("vote withdrawn during prepare: task and SMP call retained");

  g_reg[BK7258_AON_PMU_R3_ADDR] = BK7258_AON_CP_SLEEP_VOTE_BIT;
  request_work();
  receive();
  assert(g_bk7258_pm_ap_irq_sleep.armed);
  assert(g_smp.delivered_handler_count[1] == 3 && g_completed_calls == 3);
  armed_edges = g_edges;
  nxsched_deliver_task(0, 1, SWITCH_HIGHER);
  assert(g_edges == armed_edges);

  receive();
  assert(g_bk7258_pm_ap_irq_sleep.armed);
  assert(g_delivertasks[1] == SWITCH_HIGHER && g_queued_calls == 1);
  assert(g_smp.delivered_handler_count[1] == 3 && g_completed_calls == 3);

  g_reg[BK7258_AON_PMU_R3_ADDR] &= ~BK7258_AON_CP_SLEEP_VOTE_BIT;
  receive();
  observe_delivery(4, 4);
  puts("armed and duplicate vote defer work; release delivers exactly once");

  g_reg[BK7258_AON_PMU_R3_ADDR] = BK7258_AON_CP_SLEEP_VOTE_BIT;
  g_pending_irq = true;
  receive();
  observe_delivery(4, 4);

  g_pending_irq = false;
  receive();
  assert(g_bk7258_pm_ap_irq_sleep.armed);
  g_reg[BK7258_AON_PMU_R3_ADDR] &= ~BK7258_AON_CP_SLEEP_VOTE_BIT;
  receive();
  observe_delivery(4, 4);
  puts("empty PM reject and release preserve the idle frame path");

  g_reg[BK7258_AON_PMU_R3_ADDR] = BK7258_AON_CP_SLEEP_VOTE_BIT;
  g_queued_calls++;
  receive();
  assert(g_bk7258_pm_ap_irq_sleep.armed);
  assert(g_completed_calls == 4 && g_delivertasks[1] == SWITCH_NONE);
  g_reg[BK7258_AON_PMU_R3_ADDR] &= ~BK7258_AON_CP_SLEEP_VOTE_BIT;
  receive();
  observe_delivery(4, 5);
  puts("release drains the SMP call queue even without a task marker");

  g_reg[BK7258_AON_PMU_R3_ADDR] = BK7258_AON_CP_SLEEP_VOTE_BIT;
  g_queued_calls++;
  g_call_queues_task = true;
  receive();
  g_reg[BK7258_AON_PMU_R3_ADDR] &= ~BK7258_AON_CP_SLEEP_VOTE_BIT;
  receive();
  observe_delivery(5, 6);
  puts("task made ready by SMP call is delivered after processing the call");

  g_reg[BK7258_AON_PMU_R3_ADDR] = BK7258_AON_CP_SLEEP_VOTE_BIT;
  g_cancel_at_publish = true;
  request_work();
  receive();
  observe_delivery(6, 7);
  assert(!(g_reg[BK7258_AON_PMU_R3_ADDR] & BK7258_AON_AP1_WFI_BIT));
  assert(!(g_reg[NVIC_SYSCON] & NVIC_SYSCON_SLEEPONEXIT));
  puts("vote withdrawn at WFI publication: no stranded work");

  g_bk7258_pm_peer_release_pending = true;
  bk7258_rptun_mbox_retry_pm_peer_release();
  assert(g_bk7258_pm_peer_release_pending);
  bk7258_rptun_mbox_retry_pm_peer_release();
  assert(g_bk7258_pm_peer_release_pending);
  bk7258_rptun_mbox_retry_pm_peer_release();
  bk7258_rptun_mbox_retry_pm_peer_release();
  assert(!g_bk7258_pm_peer_release_pending && g_release_calls == 3);
  puts("concurrent release and unfinished release both retained");

  /* Reproduce the board's outstanding 43298/43297 scheduler notification.
   * The first SDK send succeeds but its interrupt is not delivered.
   */
  g_cancel_at_publish = false;
  g_call_queues_task = false;
  g_cpu2.heartbeat = 8122;
  g_smp.tx_count[0] = g_smp.rx_count[1] = 43297;
  g_queued_calls++;
  g_delivertasks[1] = SWITCH_HIGHER;
  assert(bk7258_ap_ipi_send_smp(1) == 0);
  armed_edges = g_edges;
  assert(bk7258_ap_ipi_send_smp(1) == 0 && g_edges == armed_edges);
  assert(g_smp.tx_count[0] == 43298 && g_smp.rx_count[1] == 43297);
  bk7258_ap_health_check_ipi(900, 8122);
  bk7258_ap_health_check_ipi(1000, 8122);
  bk7258_ap_health_check_ipi(2000, 8122);
  assert(g_edges == armed_edges + 1 && g_cpu2.heartbeat == 8122);
  receive();
  observe_delivery(7, 8);
  receive(); /* late original must not execute queued work twice */
  observe_delivery(8, 8);
  puts("stale pending IPI: bounded replay, late edge, no duplicate work");

  assert(bk7258_ap_ipi_send_smp(1) == 0);
  armed_edges = g_edges;
  bk7258_ap_health_check_ipi(900, 8122);
  g_reg[BK7258_AON_PMU_R3_ADDR] = BK7258_AON_CP_SLEEP_VOTE_BIT;
  bk7258_ap_health_check_ipi(1000, 8122);
  g_reg[BK7258_AON_PMU_R3_ADDR] = 0;
  bk7258_ap_health_check_ipi(900, 8122);
  g_cpu2.heartbeat++;
  bk7258_ap_health_check_ipi(1000, 8122);
  assert(g_edges == armed_edges);
  g_send_result = -EIO;
  bk7258_ap_health_check_ipi(900, 8123);
  bk7258_ap_health_check_ipi(1000, 8123);
  assert(g_edges == armed_edges + 1 && bk7258_ap_ipi_smp_pending(1));
  assert(!g_smp.send_failures[0]);
  puts("PM and progress inhibit retry; failed replay retains original claim");
  return 0;
}
