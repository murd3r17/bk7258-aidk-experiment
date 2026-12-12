/* SPDX-License-Identifier: Apache-2.0
 * Host fixture based on the ISR mocks in team e34ee013 and the SDK
 * d6a9d167 SDIO host interface. No firmware is built from this file.
 */

#include <errno.h>
#include <pthread.h>
#include <string.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#define CONFIG_SDIO_GDMA_EN 1
#define SDIO_HOST_LOGV(...) ((void)0)
#ifdef HAS_BLOCK_RESPONSE
#define SDIO_HOST_LOGW(...) ((void)printf(__VA_ARGS__))
#else
#define SDIO_HOST_LOGW(...) ((void)0)
#endif
#define SEND_OP_COND 1
#define SDIO_GET_WR_STS_MAX_COUNT 10
typedef struct {
  union {
    uint32_t v;
    struct { uint32_t : 9; uint32_t tx_fifo_empty_mask : 1; };
  } sd_cmd_rsp_int_mask;
#ifdef HAS_CHECKED_COMMAND
  struct {
    bool sd_cmd_rsp, sd_cmd_long, sd_cmd_crc_check;
    unsigned int cmd_index;
  } sd_cmd_ctrl;
#endif
} hw_t;
typedef struct { hw_t *hw; } sdio_host_hal_t;
static hw_t hw;
static uint32_t pending, s_sdio_cmd_index;
static bool s_sdio_host_data_crc_error;
static int post_error;
#ifdef HAS_TX_IRQ_BARRIER
static int model_tx_token, model_rx_token;
#  define TX_TOKEN model_tx_token
#else
#  define TX_TOKEN (s_sdio_host.tx_sema)
#endif
static struct {
  sdio_host_hal_t hal;
  uint32_t int_status;
#ifdef HAS_TX_IRQ_BARRIER
  int *tx_sema, *rx_sema;
#else
  int tx_sema, rx_sema;
#endif
  int irq_cmd_msg;
  bool dma_rx_en, dma_tx_en;
  unsigned dma_tx_id, tx_total_len, tx_transfered_len, tx_cur_trans_len;
  unsigned tx_start_addr;
} s_sdio_host = {
  .hal = { .hw = &hw },
#ifdef HAS_CHECKED_COMMAND
  .irq_cmd_msg = 1,
#endif
  .dma_tx_en = true,
#ifdef HAS_TX_IRQ_BARRIER
  .tx_sema = &model_tx_token, .rx_sema = &model_rx_token,
#endif
};
#define sdio_host_hal_get_interrupt_status(h) pending
#define sdio_host_hal_get_cmd_index_interrupt_status(h,s) (((s)>>14)&63)
#define sdio_host_hal_is_cmd_rsp_interrupt_triggered(h,s) ((s)&7)
#define sdio_host_hal_is_cmd_end_interrupt_triggered(h,s) ((s)&3)
#define sdio_host_hal_is_cmd_rsp_crc_ok_interrupt_triggered(h,s) ((s)&(1u<<10))
#define sdio_host_hal_is_cmd_rsp_crc_fail_interrupt_triggered(h,s) ((s)&(1u<<11))
#define sdio_host_hal_is_cmd_rsp_timeout_interrupt_triggered(h,s) ((s)&4)
#define sdio_host_hal_is_data_write_end_int_triggered(h,s) ((void)(h), (s)&(1u<<4))
#define sdio_host_hal_is_fifo_empty_int_triggered(h,s) ((s)&(1u<<9))
#define sdio_host_hal_is_data_recv_end_int_triggered(h,s) ((s)&(1u<<3))
#define sdio_host_hal_is_data_timeout_int_triggered(h,s) ((s)&(1u<<5))
#define sdio_host_hal_is_data_crc_ok_int_triggered(h,s) ((s)&(1u<<12))
#define sdio_host_hal_is_data_crc_fail_int_triggered(h,s) ((s)&(1u<<13))
#define sdio_host_hal_disable_tx_fifo_empty_mask(h) ((h)->hw->sd_cmd_rsp_int_mask.tx_fifo_empty_mask=false)
#define sdio_host_hal_get_wr_status(h) ((pending >> 20) & 7u)
#ifdef HAS_TX_IRQ_BARRIER
static uint32_t unexpected_w1c;
static unsigned int command_events, rx_events, timeout_events;
#ifdef HAS_CHECKED_COMMAND
static unsigned int command_queue_depth, command_queue_peak;
static uint32_t command_queue_value;
static bool command_model_queue, command_post_fail;
#endif
#define sdio_host_hal_clear_cmd_rsp_interrupt_status(h,s) \
  ((void)(h), pending &= ~((s) & 7u))
#else
#define sdio_host_hal_clear_cmd_rsp_interrupt_status(h,s) (pending &= ~7u)
#endif
#ifdef HAS_TX_IRQ_BARRIER
#define sdio_host_hal_clear_write_data_interrupt_status(h,s) \
  ((void)(h), unexpected_w1c |= (s) & ~(1u << 4), pending &= ~((s) & (1u << 4)))
#else
#define sdio_host_hal_clear_write_data_interrupt_status(h,s) (pending &= ~((1u<<4)|(1u<<7)))
#endif
#ifdef HAS_TX_IRQ_BARRIER
#define sdio_host_hal_clear_read_data_interrupt_status(h,s) \
  ((void)(h), pending &= ~((s) & ((1u << 3) | (1u << 5))))
#define sdio_host_hal_clear_read_data_timeout_interrupt_status(h,s) \
  ((void)(h), (void)(s), timeout_events++, pending &= ~(1u << 5))
#else
#define sdio_host_hal_clear_read_data_interrupt_status(h,s) (pending &= ~((1u<<3)|(1u<<5)|(1u<<6)|(1u<<12)|(1u<<13)))
#define sdio_host_hal_clear_read_data_timeout_interrupt_status(h,s) (pending &= ~(1u<<5))
#endif
#define bk_sdio_host_reset_sd_state() ((void)0)
#ifdef HAS_TX_IRQ_BARRIER
static int rtos_push_to_queue(int *queue, const uint32_t *status, unsigned int wait)
{
  (void)queue;
  (void)status;
  (void)wait;
#ifdef HAS_CHECKED_COMMAND
  if (command_model_queue)
    {
      if (command_post_fail)
        {
          command_queue_depth = 16;  /* Contention after preflight. */
          command_queue_peak = 16;
          return -1;
        }

      if (command_queue_depth != 0) return -1;
      command_queue_depth = command_queue_peak = 1;
      command_queue_value = *status;
      return 0;
    }
#endif
  command_events++;
  return 0;
}

static void before_tx_post(void);
static int rtos_set_semaphore(int **handle)
{
  if (handle == &s_sdio_host.tx_sema)
    {
      before_tx_post();
      if (post_error || **handle != 0) return -1;
    }

  if (handle == &s_sdio_host.rx_sema)
    {
      rx_events++;
    }

  ++**handle;
  return 0;
}
#else
#define rtos_push_to_queue(q,s,t) 0
static int rtos_set_semaphore(int *s)
{
  if (s == &s_sdio_host.tx_sema && post_error) return post_error;
  ++*s;
  return 0;
}
#endif

#define BK_OK 0
#define BK_FAIL (-1)
#define SDIO_MAX_TX_WAIT_TIME 512
#define SDIO_BLOCK_SIZE 512u
#define BK_ERR_SDIO_HOST_CMD_RSP_TIMEOUT (-81)
#define BK_ERR_SDIO_HOST_DATA_TIMEOUT (-82)
#define BK_ERR_SDIO_HOST_NOT_INIT (-83)
#ifdef HAS_BLOCK_RESPONSE
#define EXPECTED_WAIT_TIMEOUT BK_ERR_SDIO_HOST_DATA_TIMEOUT
#define EXPECTED_LOWER_TIMEOUT (-ETIMEDOUT)
#else
#define EXPECTED_WAIT_TIMEOUT BK_FAIL
#define EXPECTED_LOWER_TIMEOUT (-EIO)
#endif
typedef int bk_err_t;
typedef int dma_id_t;
static bool nvic_pending;
static unsigned int isr_entries, tx_posts, software_generation;
static unsigned int armed_generation;
static bool own_fifo_empty;
static unsigned int card_write_status = 2;
static enum { WAIT_A, WAIT_B_STALE, WAIT_B_FRESH
#ifdef HAS_BLOCK_RESPONSE
              , WAIT_BLOCK
#endif
} wait_phase;
#ifdef HAS_BLOCK_RESPONSE
static bool suppress_fresh_response;
static unsigned int cpu_fifo_words, block_waits;
static void simulate_block_wait(void);
#define SDIO_HOST_RETURN_ON_NOT_INIT() ((void)0)
#define SDIO_PM_CHECK_RESTORE(id) ((void)(id))
#define sdio_host_hal_is_tx_fifo_write_ready(hal) ((void)(hal), true)
#define sdio_host_hal_write_fifo(hal, word) ((void)(hal), (void)(word), ++cpu_fifo_words)
#endif

#define sdio_host_hal_enable_tx_fifo_empty_mask(h) \
  ((h)->hw->sd_cmd_rsp_int_mask.tx_fifo_empty_mask = true)
#define bk_sdio_tx_fifo_clk_gate_config(value) ((void)(value))
#define sdio_host_hal_start_send_data(h) ((void)(h))

static void sdio_dma_tx_finish(dma_id_t id);
static void sdio_host_isr(void);
#ifdef HAS_TX_IRQ_BARRIER
#define CONFIG_SDIO_V2P0 1
#define SOC_DMA_CHAN_NUM_PER_UNIT 8u
#define SOC_DMA_UNIT_NUM 2u
#define INT_SRC_SDIO 10u
#define INT_SRC_GDMA 11u
#define INT_SRC_DMA0_NSEC 0u
#define INT_SRC_DMA1_SEC 56u
#define INT_SRC_DMA1_NSEC 57u
#if CONFIG_SPE
#  define DMA_IRQ_LOW (1u << INT_SRC_GDMA)
#  define DMA_IRQ_HIGH (1u << (INT_SRC_DMA1_SEC - 32u))
#else
#  define DMA_IRQ_LOW (1u << INT_SRC_DMA0_NSEC)
#  define DMA_IRQ_HIGH (1u << (INT_SRC_DMA1_NSEC - 32u))
#endif
#define BK7258_SDK_IRQ_FIRST 16u
#define BK7258_SMP_LOCK_DATA
#define SOC_SYS_REG_BASE 0x44010000u

static bool s_sdio_host_driver_is_init = true;
static bool sdk_mode, sdk_dma_active, active_irq, wrong_route, wrong_dma_route;
static bool reassert_pending, shared_gdma_pending;
static unsigned int stop_boundary_irqs;
static bool premature_post_check;
static int inflight_result;
static unsigned int sdk_remain, arm_calls, irq_masked, clear_calls;
static unsigned int dma_config_calls;
static const char *scenario;
static uint32_t event_at_pending_observation, event_at_arm;
static bool level_rx;
static unsigned int level_repends, tx_posts_before_fresh;
int bk_sdio_host_tx_barrier(void);
static uint32_t bk_dma_get_enable_status(dma_id_t id);

static void latch_event(uint32_t status)
{
  pending |= status;
  nvic_pending |= (status & hw.sd_cmd_rsp_int_mask.v & 0x3ffu) != 0;
}

static void observe_pending_boundary(void)
{
  if (!event_at_pending_observation)
    {
      return;
    }

  if (level_rx)
    {
      /* Model a level input whose CPU pending is sampled at IRQ restore. */
      pending |= event_at_pending_observation;
    }
  else
    {
      latch_event(event_at_pending_observation);
    }

  event_at_pending_observation = 0;
}

static void dispatch_pending(void)
{
  if (level_rx && (pending & hw.sd_cmd_rsp_int_mask.v & (1u << 3)))
    {
      level_repends += !nvic_pending;
      nvic_pending = true;
    }

  if (nvic_pending && irq_masked == 0 && !active_irq)
    {
      int previous = TX_TOKEN;
      nvic_pending = false;
      active_irq = true;
      ++isr_entries;
      sdio_host_isr();
      active_irq = false;
      tx_posts += TX_TOKEN > previous;
      nvic_pending |= reassert_pending;
    }
}

#ifdef HAS_BLOCK_RESPONSE
static void inject_write_end(unsigned int status, uint32_t extras)
{
  pending &= ~(7u << 20);
  latch_event((1u << 4) | (status << 20) | extras);
  dispatch_pending();
}
#endif

static void inject_late(void)
{
  /* A latched NVIC interrupt can survive the peripheral mask. The IRQ
   * carries raw FIFO level only, with no generation or source owner tag.
   */

  pending |= (1u << 9) | (2u << 20);
  nvic_pending = true;
  dispatch_pending();
}

static uint32_t rtos_disable_int(void)
{
  unsigned int old = irq_masked;
  irq_masked = 1;
  return old;
}

static void rtos_enable_int(uint32_t flags)
{
  irq_masked = flags;
  dispatch_pending();
}

static int rtos_get_semaphore_count(int **sem) { return **sem; }
static int bk_dma_set_transfer_len(dma_id_t id, uint32_t len)
{ (void)id; sdk_remain = len; dma_config_calls++; return BK_OK; }
static uint32_t bk_dma_get_transfer_len_max(dma_id_t id)
{ (void)id; return 65536; }
static int bk_dma_set_src_addr(dma_id_t id, uint32_t start, uint32_t end)
{ (void)id; (void)start; (void)end; dma_config_calls++; return BK_OK; }
static uint32_t bk_dma_get_remain_len(dma_id_t id)
{ (void)id; return sdk_remain; }
static int bk_dma_start(dma_id_t id)
{
  (void)id;
  sdk_dma_active = true;
  armed_generation = software_generation;
  arm_calls++;
  if (event_at_arm)
    {
      latch_event(event_at_arm);
      event_at_arm = 0;
    }

  if (scenario && !strcmp(scenario, "irq-arm-window") && software_generation == 2)
    {
      /* After the final pending read, still inside the ARM critical section. */
      inject_late();
    }

  return BK_OK;
}

static void before_tx_post(void)
{
  if (premature_post_check)
    {
      premature_post_check = false;
      inflight_result = bk_sdio_host_tx_barrier();
    }
}

#else
static unsigned int s_dma_transfer_size_check = 0;

static void sdio_dma_tx_start(dma_id_t id)
{
  if ((unsigned int)id == s_sdio_host.dma_tx_id &&
      s_sdio_host.tx_transfered_len < s_sdio_host.tx_total_len)
    {
      armed_generation = software_generation;
    }
}
#endif

static void inject_fifo_empty(void)
{
  /* No transaction ID enters the hardware ISR. Pending is the level
   * produced by FIFO_EMPTY and the actual controller mask.
   */
  pending |= (1u << 9) | (card_write_status << 20);
#ifdef HAS_TX_IRQ_BARRIER
  nvic_pending |= hw.sd_cmd_rsp_int_mask.tx_fifo_empty_mask;
  dispatch_pending();
#else
  nvic_pending = hw.sd_cmd_rsp_int_mask.tx_fifo_empty_mask;
  if (nvic_pending)
    {
      nvic_pending = false;
      isr_entries++;
      int previous = TX_TOKEN;
      sdio_host_isr();
      tx_posts += TX_TOKEN > previous;
    }
#endif
}

static void complete_dma_and_drain(void)
{
  pending &= ~(1u << 9);
  own_fifo_empty = true;
  s_sdio_host.tx_cur_trans_len = 512;
#ifdef HAS_TX_IRQ_BARRIER
  sdk_dma_active = false;
  sdk_remain = 0;
#endif
  sdio_dma_tx_finish(s_sdio_host.dma_tx_id);
  inject_fifo_empty();
}

static void finish_b_own_fifo(void)
{
  complete_dma_and_drain();
#ifdef HAS_BLOCK_RESPONSE
  if (!suppress_fresh_response)
    {
      inject_write_end(card_write_status, 0);
    }
#endif
}

#ifdef HAS_TX_IRQ_BARRIER
static int rtos_get_semaphore(int **handle, unsigned int ticks)
{
  int *sem = *handle;
#else
static int rtos_get_semaphore(int *sem, unsigned int ticks)
{
#endif
  if (ticks)
    {
      switch (wait_phase)
        {
          case WAIT_A:
            s_sdio_host.tx_cur_trans_len = 512;
#ifdef HAS_TX_IRQ_BARRIER
            sdk_dma_active = false;
            sdk_remain = 0;
            pending &= ~(1u << 9);
#endif
            sdio_dma_tx_finish(s_sdio_host.dma_tx_id);
            /* The FIFO is still busy at timeout. */
#ifdef HAS_TX_IRQ_BARRIER
            if (scenario && (!strcmp(scenario, "irq-before-mask") ||
                             !strcmp(scenario, "irq-inflight")))
              {
#ifdef HAS_BLOCK_RESPONSE
                inject_write_end(2, 0);
#endif
                inject_late();
              }

            /* Model a notification that follows the waiter's timeout. */
            return BK_FAIL;
#else
            break;
#endif
          case WAIT_B_STALE:
            if (armed_generation != software_generation || own_fifo_empty)
              {
                return BK_FAIL;
              }

            printf("A=timeout B_generation=%u B_armed_generation=%u "
                   "before_IRQ(mask=%u raw=%u token=%d pending=%u)\n",
                   software_generation, armed_generation,
                   hw.sd_cmd_rsp_int_mask.tx_fifo_empty_mask,
                   !!(pending & (1u << 9)), *sem, nvic_pending);
#ifdef HAS_TX_IRQ_BARRIER
            inject_late();
            /* A stale DMA callback must not account for the active chunk. */
            sdio_dma_tx_finish(s_sdio_host.dma_tx_id);
#else
            inject_fifo_empty();
#endif
            /* Let an implementation that rejects this notification
             * continue to B's own event while the wait is still live.
             */
            if (*sem == 0)
              {
                finish_b_own_fifo();
              }

            break;
          case WAIT_B_FRESH:
#ifdef HAS_TX_IRQ_BARRIER
            tx_posts_before_fresh = tx_posts;
#endif
            finish_b_own_fifo();
            break;
#ifdef HAS_BLOCK_RESPONSE
          case WAIT_BLOCK:
            simulate_block_wait();
            break;
#endif
        }
    }

  if (*sem == 0)
    {
      return BK_FAIL;
    }

  --*sem;
  return BK_OK;
}

#ifdef HAS_BLOCK_RESPONSE
#include "sdk_response.inc"
#endif
#include "sdk_dma.inc"
#ifdef HAS_BLOCK_RESPONSE
#include "sdk_cpu.inc"
#endif
#define SDIO_HOST_CMD_RSP_SHORT 1
#define SDIO_HOST_CMD_RSP_LONG 2
#define SDIO_HOST_CMD_RSP_NONE 0
#define SDIO_HOST_RSP0 0
typedef struct
{
  uint32_t cmd_index, response, wait_rsp_timeout, argument;
  bool crc_check;
} sdio_host_cmd_cfg_t;

#ifdef HAS_CHECKED_COMMAND
#define BK7258_SDIO_CMD_WAIT_MS 100u
#define SDIO_CMD_WAIT_TIME 4u
#define BK_ERR_SDIO_HOST_CMD_RSP_CRC_FAIL (-84)
#define BK_RETURN_ON_NULL(p) do { if (!(p)) return BK_FAIL; } while (0)
#undef SDIO_HOST_RETURN_ON_NOT_INIT
#define SDIO_HOST_RETURN_ON_NOT_INIT() do { \
  if (!s_sdio_host_driver_is_init) return BK_ERR_SDIO_HOST_NOT_INIT; \
} while (0)
static unsigned int card_stops, card_wait_calls, card_r1_calls;
static int card_result, card_wait_result;
static uint32_t card_r1, model_rsp0, model_cmd_raw;
static unsigned int model_wire_starts, model_cmd_cfg, old_wait_budget, model_wait_elapsed;
static const char *checked_case;

static void sdio_dump_cmd_info(const sdio_host_cmd_cfg_t *c) { (void)c; }
static bool rtos_is_queue_empty(int *queue) { (void)queue; return command_queue_depth == 0; }
static bool is_checked_case(const char *name)
{ return checked_case && !strcmp(checked_case, name); }
static bk_err_t sdio_host_hal_init_commad(sdio_host_hal_t *hal,
                                        const sdio_host_cmd_cfg_t *c)
{
  ++model_cmd_cfg;
  card_stops += c->cmd_index == 12u;
  hal->hw->sd_cmd_ctrl.sd_cmd_rsp = c->response != SDIO_HOST_CMD_RSP_NONE;
  hal->hw->sd_cmd_ctrl.sd_cmd_long = c->response == SDIO_HOST_CMD_RSP_LONG;
  hal->hw->sd_cmd_ctrl.sd_cmd_crc_check = c->crc_check;
  hal->hw->sd_cmd_ctrl.cmd_index = c->cmd_index;
  if (is_checked_case("13-config-window"))
    latch_event((13u << 14) | (1u << 10) | (1u << 1));
  return card_result;
}

static void sdio_host_hal_start_send_command(sdio_host_hal_t *hal)
{ (void)hal; model_wire_starts++; }
static uint32_t sdio_host_hal_get_cmd_rsp_argument(sdio_host_hal_t *hal, unsigned index)
{ (void)hal; (void)index; card_r1_calls++; return model_rsp0; }

static void command_inject(uint32_t raw, uint32_t r1)
{
  pending &= ~((63u << 14) | (3u << 10));
  model_rsp0 = r1;
  model_cmd_raw = raw;
  latch_event(raw);
  dispatch_pending();
}

static bk_err_t rtos_pop_from_queue(int *queue, uint32_t *msg, uint32_t timeout)
{
  (void)queue;
  if (!command_queue_depth)
    {
      card_wait_calls++;
      old_wait_budget = timeout;
      if (card_wait_result != BK_OK)
        {
          model_wait_elapsed = timeout;
          return card_wait_result;
        }

      unsigned int cmd = hw.sd_cmd_ctrl.cmd_index;
      uint32_t raw = (cmd << 14) | (1u << 10) | (1u << 1);
      if (is_checked_case("13-index")) raw ^= 1u << 14;
      if (is_checked_case("13-crc")) raw ^= 3u << 10;
      if (is_checked_case("13-norsp")) raw ^= 3u;
      if (is_checked_case("13-hw-timeout")) raw = 1u << 2;
      if (is_checked_case("13-rx")) raw |= (1u << 3) | (1u << 12);
      if (is_checked_case("13-tx")) raw |= (1u << 4) | (2u << 20) | (1u << 9);
      if (is_checked_case("13-long")) hw.sd_cmd_ctrl.sd_cmd_long = true;
      if (is_checked_case("13-late"))
        {
          if (TX_TOKEN || command_queue_depth || timeout != 100) return BK_FAIL;
          model_wait_elapsed = timeout - 1;
        }

      command_model_queue = true;
      command_inject(raw, card_r1);
      if (is_checked_case("13-duplicate")) command_inject(raw, card_r1 ^ 1u);
      command_model_queue = false;

      /* A task reading RSP0 after wake would observe a different value. */
      model_rsp0 = 0xdeadbeef;
    }
  if (!command_queue_depth) return BK_FAIL;
  *msg = command_queue_value;
  --command_queue_depth;
  return BK_OK;
}

#define bk_sdio_host_command_r1_checked sdk_command_r1_checked
#undef SDIO_HOST_LOGV
#define SDIO_HOST_LOGV(...) ((void)printf(__VA_ARGS__))
#include "sdk_command.inc"
#undef SDIO_HOST_LOGV
#define SDIO_HOST_LOGV(...) ((void)0)
#undef bk_sdio_host_command_r1_checked
static int checked_sdk_result;
static bk_err_t bk_sdio_host_command_r1_checked(const sdio_host_cmd_cfg_t *cmd,
                                               uint32_t timeout, uint32_t *r1)
{
  checked_sdk_result = sdk_command_r1_checked(cmd, timeout, r1);
  return checked_sdk_result;
}
#endif


#include "sdk_isr.inc"

#ifdef HAS_TX_IRQ_BARRIER
static int replay_recovery(const char *name)
{
  static uint8_t input[512];
  scenario = name;
  sdk_mode = true;
  s_sdio_host.dma_tx_id = 3;
  pending = 1u << 9;
  software_generation = 1;
  wait_phase = WAIT_A;
  premature_post_check = !strcmp(name, "irq-inflight");

  if (sdio_dma_write_fifo(input, sizeof(input)) != EXPECTED_WAIT_TIMEOUT ||
      hw.sd_cmd_rsp_int_mask.tx_fifo_empty_mask || arm_calls != 1)
    {
      return 2;
    }

  if (!strcmp(name, "irq-inflight") && inflight_result == BK_OK)
    {
      return 1;
    }

  if ((!strcmp(name, "irq-inflight") || !strcmp(name, "irq-before-mask")) &&
      (TX_TOKEN != 1 || tx_posts != 1))
    {
      return 1;
    }

  if (!strcmp(name, "irq-old-token"))
    {
      TX_TOKEN = 1;
    }

  /* Model the verified DMA stop and existing card/FIFO reset. The
   * production eligibility checks and W1C/token operations are real.
   */

  pending |= (1u << 4) | (1u << 7) | (1u << 9);
  shared_gdma_pending = true;
  bool reject = !strcmp(name, "irq-recovery-fail") ||
                !strcmp(name, "irq-wrong-route") ||
                !strcmp(name, "irq-wrong-dma-route") ||
                !strcmp(name, "irq-rx-pending");
  reassert_pending = !strcmp(name, "irq-recovery-fail");
  nvic_pending |= reassert_pending;
  wrong_route = !strcmp(name, "irq-wrong-route");
  wrong_dma_route = !strcmp(name, "irq-wrong-dma-route");
  if (!strcmp(name, "irq-rx-pending"))
    {
      hw.sd_cmd_rsp_int_mask.v |= 1u << 3;
      pending |= 1u << 3;
    }

  int barrier = bk_sdio_host_tx_barrier();
  if (!shared_gdma_pending || !(pending & (1u << 7)) || unexpected_w1c ||
      (!strcmp(name, "irq-rx-pending") && !(pending & (1u << 3))))
    {
      return 1;
    }
  printf("scenario=%s barrier=%d token=%d mask=%u clear=%u "
         "inflight_recovery=%d\n", name, barrier, TX_TOKEN,
         hw.sd_cmd_rsp_int_mask.tx_fifo_empty_mask, clear_calls,
         inflight_result);
  software_generation++;
  wait_phase = WAIT_B_STALE;
  int b = sdio_dma_write_fifo(input, sizeof(input));
  if (reject)
    {
      printf("B_return=%d arm_calls=%u\n", b, arm_calls);
      return barrier != BK_OK && b != BK_OK && arm_calls == 1 ? 0 : 1;
    }

  printf("B_return=%d B_generation=%u B_armed_generation=%u "
         "B_own_fifo_at_return=%u B_dma_bytes_at_return=%u "
         "arm_calls=%u token=%d\n", b, software_generation, armed_generation,
         own_fifo_empty, s_sdio_host.tx_transfered_len, arm_calls, TX_TOKEN);
  return barrier == BK_OK && b == BK_OK && own_fifo_empty &&
         s_sdio_host.tx_transfered_len == 512 && arm_calls == 2 &&
         TX_TOKEN == 0 && !unexpected_w1c ? 0 : 1;
}
#endif

static int replay_irq(bool stale)
{
#ifdef HAS_TX_IRQ_BARRIER
  return replay_recovery(stale ? "stale-irq" : "fresh-irq");
#else
  static uint8_t input[512];
  software_generation = 1;
  wait_phase = WAIT_A;
  s_sdio_host.dma_tx_id = 3;
  if (sdio_dma_write_fifo(input, sizeof(input)) != BK_FAIL ||
      !hw.sd_cmd_rsp_int_mask.tx_fifo_empty_mask)
    {
      fputs("fixture failed to leave A's FIFO-empty mask armed\n", stderr);
      return 2;
    }

  /* The pinned reset touches FIFO/state, not the mask or TX semaphore.
   * Keep the armed mask if the old completion is still outstanding.
   */
  pending = 0;
  if (!stale)
    {
      hw.sd_cmd_rsp_int_mask.tx_fifo_empty_mask = false;
    }

  software_generation++;
  wait_phase = stale ? WAIT_B_STALE : WAIT_B_FRESH;
  unsigned int posts_before_b = tx_posts;
  int result = sdio_dma_write_fifo(input, sizeof(input));
  bool own_at_return = own_fifo_empty;
  unsigned int moved_at_return = s_sdio_host.tx_transfered_len;
  unsigned int posts_at_return = tx_posts - posts_before_b;
  if (!own_at_return)
    {
      finish_b_own_fifo();
    }

  printf("B_return=%d B_own_fifo_at_return=%u B_dma_bytes_at_return=%u "
         "posts_at_return=%u irq_entries_total=%u B_real_fifo_injected=%u "
         "token_after_real=%d\n", result, own_at_return, moved_at_return,
         posts_at_return, isr_entries, own_fifo_empty, TX_TOKEN);
  return result == BK_OK && own_at_return && moved_at_return == 512 ? 0 : 1;
#endif
}

static int replay_rejected_card_write(void)
{
  static uint8_t input[512];
  card_write_status = 6;
#ifdef HAS_TX_IRQ_BARRIER
  sdk_mode = true;
  pending = 1u << 9;
#endif
  s_sdio_host.dma_tx_id = 3;
  wait_phase = WAIT_B_FRESH;
#ifdef HAS_BLOCK_RESPONSE
  suppress_fresh_response = true; /* Preserve the original FIFO-only input. */
#endif
  int sdk_result = sdio_dma_write_fifo(input, sizeof(input));
  printf("GDMA_FIFO_EMPTY=%u WR_STATUS=%u SDIO_semaphore_posts=%u "
         "SDK_return=%d\n", !!(pending & (1u << 9)),
         (pending >> 20) & 7u, tx_posts, sdk_result);
#ifdef HAS_BLOCK_RESPONSE
  return own_fifo_empty && tx_posts == 0 && sdk_result == EXPECTED_WAIT_TIMEOUT ? 0 : 1;
#else
  return own_fifo_empty && tx_posts == 1 && sdk_result != BK_OK ? 0 : 1;
#endif
}

#define FAR
#define OK 0
#define CONFIG_SDIO_V2P0 1
#define CONFIG_SDIO_BLOCKSETUP 1
#define SDIO_HOST_DATA_DIR_WR 1
typedef int irqstate_t;
struct sdio_dev_s { int unused; };
typedef struct
{
  uint32_t data_timeout, data_len, data_block_size, data_dir;
} sdio_host_data_config_t;

struct bk7258_sdio_priv_s
{
  struct sdio_dev_s dev;
  bool initialized;
  uint8_t *xfer_buf;
  size_t xfer_nbytes, blocklen, nblocks;
  bool xfer_is_read, xfer_pending, single_write, single_read;
  uint32_t data_timeout, cmd_timeout, events, waitset, command_r1;
  int xfer_result;
  dma_id_t dma_tx_channel;
};

static unsigned int config_calls, enable_calls, write_calls, sram_copy_calls;
static unsigned int stop_calls, disable_calls, reset_calls;
#ifndef HAS_CHECKED_COMMAND
static unsigned int card_stops;
#endif
static bool dma_active, finish_mask, finish_pending;
static bool keep_active, keep_mask, dma_reassert_pending, bad_status_read;
static bool initial_pending, unexpected_owner;
static int stop_result, disable_result, fifo_result, enable_result;
#ifndef HAS_CHECKED_COMMAND
static int card_result, card_wait_result;
static uint32_t card_r1;
static unsigned int card_wait_calls, card_r1_calls;
#endif
static bool force_active_at_return;
static const uint8_t *last_dma_source;
static unsigned int mock_channel = 3;

static pthread_mutex_t fifo_barrier = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t fifo_event = PTHREAD_COND_INITIALIZER;
static bool hold_fifo, fifo_entered, release_fifo;

#undef bk_sdio_host_reset_sd_state
#ifdef HAS_TX_IRQ_BARRIER
static void bk_sdio_host_reset_sd_state(void)
{
  ++reset_calls;
  if (sdk_mode)
    {
      pending |= 1u << 9;
      if (scenario && !strcmp(scenario, "irq-lower-faulted"))
        {
          /* The first post-error controller reset precedes the barrier. */
          reassert_pending = true;
          nvic_pending = true;
        }
    }
}
#else
#define bk_sdio_host_reset_sd_state() (++reset_calls)
#endif

#define SDIOWAIT_TRANSFERDONE 1
#define SDIOWAIT_ERROR 2
#define SDIOWAIT_TIMEOUT 4
typedef unsigned int sdio_eventset_t;
#define LOG_ERR 0
#define syslog(level, ...) printf(__VA_ARGS__)


static void bk_sdio_clk_gate_config(unsigned int enable) { (void)enable; }
static void bk7258_sdio_finish_stop_transmission(void) {}
#ifndef HAS_CHECKED_COMMAND
static int bk_sdio_host_send_command(const sdio_host_cmd_cfg_t *command)
{
  if (command->cmd_index == 12)
    {
      card_stops++;
    }

  return card_result;
}

static int bk7258_sdio_wait_command(unsigned int cmd)
{
  (void)cmd;
  card_wait_calls++;
  return card_wait_result;
}

static unsigned int bk_sdio_host_get_cmd_rsp_argument(unsigned int reg)
{
  (void)reg;
  card_r1_calls++;
  return card_r1;
}

#else
#define SDIO_NUTTX_RSP_MASK (15u << 6)
#define SDIO_NUTTX_RSP_SHIFT 6u
#define SDIOWAIT_CMDDONE (1u << 3)
#define SDIOWAIT_RESPONSEDONE (1u << 4)
#define MMCSD_DATAXFR_MASK (3u << 10)
#define MMCSD_WRXFR (1u << 10)
#define MMCSD_CMDIDX_MASK 63u
#define BKSDIO_TRACE(...) ((void)0)
static int bk7258_sdio_wait_command(uint32_t cmd)
{ return bk_sdio_host_wait_cmd_response(cmd); }
static uint32_t bk_sdio_host_get_cmd_rsp_argument(unsigned int reg)
{ (void)reg; return model_rsp0; }
static int bk7258_sdio_complete_read(struct bk7258_sdio_priv_s *priv, unsigned index)
{ (void)priv; (void)index; return -EIO; }
static void bk7258_sdio_select_single_block(void) {}
#endif

static int bk_sdio_host_config_data(const sdio_host_data_config_t *config)
{
  config_calls++;
  return config->data_len > 0 && config->data_len <= 8192 &&
         config->data_len % 512 == 0 ? BK_OK : BK_FAIL;
}

static int bk_dma_enable_finish_interrupt(dma_id_t id)
{
  (void)id;
  enable_calls++;
  if (enable_result == 0)
    {
      finish_mask = true;
    }

  return enable_result;
}

static uint32_t bk_dma_get_enable_status(dma_id_t id)
{
  (void)id;
#ifdef HAS_TX_IRQ_BARRIER
  if (sdk_mode)
    {
      return sdk_dma_active;
    }
#endif
  return bad_status_read && stop_calls != 0 ? UINT32_MAX : dma_active;
}

static int bk_dma_stop(dma_id_t id)
{
  (void)id;
  stop_calls++;
#ifdef HAS_TX_IRQ_BARRIER
  if (sdk_mode && scenario && !strcmp(scenario, "irq-during-stop"))
    {
      sdk_dma_active = true;
      ++stop_boundary_irqs;
      inject_late();
      sdk_dma_active = false;
    }
#endif
  if (stop_result == 0 && !keep_active)
    {
      dma_active = false;
    }

  return stop_result;
}

static int bk_dma_disable_finish_interrupt(dma_id_t id)
{
  (void)id;
  disable_calls++;
#ifdef HAS_TX_IRQ_BARRIER
  if (sdk_mode && !sdk_dma_active && scenario &&
      !strcmp(scenario, "irq-after-inactive"))
    {
      ++stop_boundary_irqs;
      inject_late();
    }
#endif
  if (disable_result == 0 && !keep_mask)
    {
      finish_mask = false;
      finish_pending = dma_reassert_pending;
    }

  return disable_result;
}

static irqstate_t enter_critical_section(void) { return 0; }
static void leave_critical_section(irqstate_t flags) { (void)flags; }

#ifdef HAS_BLOCK_RESPONSE
static bk_err_t sdk_block_result;
static bk_err_t bk_sdio_host_write_fifo_checked(const uint8_t *src, uint32_t len)
#else
static bk_err_t bk_sdio_host_write_fifo(const uint8_t *src, uint32_t len)
#endif
{
  if (len == 0 || len > 8192 || len % 512 != 0)
    {
      return BK_FAIL;
    }

  last_dma_source = src;
  write_calls++;
#ifdef HAS_TX_IRQ_BARRIER
  if (sdk_mode)
    {
#ifdef HAS_BLOCK_RESPONSE
      sdk_block_result = sdio_dma_write_fifo(src, len);
      return sdk_block_result;
#else
      return sdio_dma_write_fifo(src, len);
#endif
    }
#endif
  if (hold_fifo && write_calls == 1)
    {
      pthread_mutex_lock(&fifo_barrier);
      fifo_entered = true;
      pthread_cond_broadcast(&fifo_event);
      while (!release_fifo)
        {
          pthread_cond_wait(&fifo_event, &fifo_barrier);
        }

      pthread_mutex_unlock(&fifo_barrier);
    }

  if (fifo_result != BK_OK || force_active_at_return)
    {
      /* A timeout can leave DMA running, including when SDK FIFO failed. */

      dma_active = keep_active;
    }

  return fifo_result;
}

#ifdef HAS_TX_QUARANTINE
#define DMA_ID_MAX 16u
#define DMA_DEV_SDIO 11u
#define SOC_GENER_DMA_REG_BASE  0x45020000u
#define SOC_GENER_DMA1_REG_BASE 0x45030000u

typedef pthread_mutex_t mutex_t;
#define NXMUTEX_INITIALIZER PTHREAD_MUTEX_INITIALIZER

static int nxmutex_trylock(mutex_t *lock)
{
  return -pthread_mutex_trylock(lock);
}

static void nxmutex_unlock(mutex_t *lock)
{
  pthread_mutex_unlock(lock);
}

static uint32_t bk_dma_user(dma_id_t id)
{
  return (unsigned int)id == mock_channel && !unexpected_owner ?
         DMA_DEV_SDIO : UINT32_MAX;
}

#ifdef HAS_TX_IRQ_BARRIER
static int up_cpu_index(void) { return 0; }
static bool up_interrupt_context(void) { return active_irq; }
void bk7258_clear_pending_irq(int irq)
{
  if (irq == BK7258_SDK_IRQ_FIRST + INT_SRC_SDIO)
    {
      ++clear_calls;
      /* The legacy fixture injection is between its raw check and ICPR. */
      observe_pending_boundary();
      nvic_pending = reassert_pending;
    }
}
#endif

static uint32_t getreg32(uintptr_t address)
{
#ifdef HAS_TX_IRQ_BARRIER
  switch (address)
    {
      case 0x44010080u: return 0;
      case 0x44010088u: return (1u << INT_SRC_SDIO) | DMA_IRQ_LOW;
      case 0x4401008cu: return DMA_IRQ_HIGH;
      case 0x44010090u: return (wrong_route ? 1u << INT_SRC_SDIO : 0) |
                                (wrong_dma_route ? DMA_IRQ_LOW : 0);
      case 0x44010094u: return 0;
      case 0xe000e100u: return (1u << INT_SRC_SDIO) | DMA_IRQ_LOW;
      case 0xe000e104u: return DMA_IRQ_HIGH;
      case 0xe000e200u:
        /* The read-only barrier sees the same event at the old clear point. */
        observe_pending_boundary();
        return (nvic_pending ? 1u << INT_SRC_SDIO : 0) |
               (shared_gdma_pending ? DMA_IRQ_LOW : 0);
      case 0xe000e300u: return active_irq ? 1u << INT_SRC_SDIO : 0;
      case 0xe000e304u: return 0;
    }
#endif
  /* Independent register map mimics the SDK's CTRL, MUX and STATUS.
   * Reads of wrong offsets or the wrong bank give an invalid value.
   */

  uintptr_t first = mock_channel < 8 ? 0x45020000u : 0x45030000u;
  first += 0x40u + (mock_channel % 8u) * 0x40u;
  if (address == first)
    {
#ifdef HAS_TX_IRQ_BARRIER
      if (sdk_mode)
        {
          return (uint32_t)sdk_dma_active | ((uint32_t)finish_mask << 1);
        }
#endif
      return (uint32_t)dma_active | ((uint32_t)finish_mask << 1);
    }

  if (address == first + 0x1cu)
    {
      return 11u << 5;
    }

  if (address == first + 0x30u)
    {
      return (uint32_t)(finish_pending || initial_pending) << 18;
    }

  return UINT32_MAX;
}
#endif

static void *record_sram_copy(void *dst, const void *src, size_t size)
{
  sram_copy_calls++;
  return memcpy(dst, src, size);
}

#define memcpy record_sram_copy
#include "lower.inc"
#undef memcpy

#ifdef HAS_TX_QUARANTINE
/* Compile the real task-entry guards on result and lifecycle. The stand-ins
 * record any attempted SDK operation behind those guards.
 */

struct bk7258_sdio_board_s { int unused; };
enum sdio_clock_e { CLOCK_IDMODE };
static unsigned int lifecycle_calls, command_calls, receive_calls;
static unsigned int blocksetup_calls;
static void bk7258_sdio_reset_locked(struct sdio_dev_s *dev)
{ (void)dev; lifecycle_calls++; }
static void bk7258_sdio_widebus_locked(struct sdio_dev_s *dev, bool enable)
{ (void)dev; (void)enable; lifecycle_calls++; }
static void bk7258_sdio_clock_locked(struct sdio_dev_s *dev,
                                     enum sdio_clock_e rate)
{ (void)dev; (void)rate; lifecycle_calls++; }
static void bk7258_sdio_blocksetup_locked(struct sdio_dev_s *dev,
                                          unsigned int len, unsigned int n)
{ (void)dev; (void)len; (void)n; lifecycle_calls++; blocksetup_calls++; }
static int bk7258_sdio_initialize_locked(struct sdio_dev_s **dev,
                                          const struct bk7258_sdio_board_s *b)
{ (void)dev; (void)b; lifecycle_calls++; return OK; }
#ifndef HAS_CHECKED_COMMAND
static int bk7258_sdio_sendcmd_locked(struct sdio_dev_s *dev, uint32_t cmd,
                                      uint32_t arg)
{ (void)dev; (void)cmd; (void)arg; command_calls++; return OK; }
#endif
static int bk7258_sdio_recvsetup_locked(struct sdio_dev_s *dev,
                                        uint8_t *data, size_t len)
{ (void)dev; (void)data; (void)len; receive_calls++; return OK; }
static int bk7258_sdio_cancel_locked(struct sdio_dev_s *dev)
{ (void)dev; lifecycle_calls++; return OK; }
#include "gates.inc"
#endif

static void simulated_cold_restart(void)
{
#ifdef HAS_CHECKED_COMMAND
  memset(&s_checked_cmd, 0, sizeof(s_checked_cmd));
  command_queue_depth = 0;
#endif
  /* Hardware mock explicitly drains pending interrupts and resets both
   * engines. Resetting static state below models BSS initialization after
   * that hardware reset. No production operation can clear quarantine.
   */

  dma_active = finish_mask = finish_pending = initial_pending = false;
  keep_active = keep_mask = dma_reassert_pending = bad_status_read = false;
  enable_result = stop_result = disable_result = 0;
#ifdef HAS_TX_QUARANTINE
  g_sdio_tx_state = BK7258_SDIO_TX_IDLE;
#endif
}

static int replay_dma_stop(const char *name)
{
  struct bk7258_sdio_priv_s priv = {
    .initialized = true, .blocklen = 512, .nblocks = 1, .dma_tx_channel = 3,
    .single_write = true
  };
  _Alignas(4) uint8_t first[512], second[512];
  memset(first, 0x35, sizeof(first));
  memset(second, 0xca, sizeof(second));
  bool recover = !strcmp(name, "hardware-recovered");
  stop_result = (!strcmp(name, "stop-only") ||
                 !strcmp(name, "stop-disable-fail")) ? -33 : 0;
  disable_result = (!strcmp(name, "disable-only") ||
                    !strcmp(name, "stop-disable-fail")) ? -34 : 0;
  keep_active = !strcmp(name, "stop-ok-still-active") ||
                !strcmp(name, "stop-disable-fail");
  keep_mask = !strcmp(name, "finish-mask-stuck");
  dma_reassert_pending = !strcmp(name, "finish-pending");
  bad_status_read = !strcmp(name, "status-read-fail");
  bool false_success = !strcmp(name, "false-sdk-success");
  card_result = !strcmp(name, "cmd12-failure") ? -81 : 0;
  force_active_at_return = false_success;
  keep_active |= false_success;
  fifo_result = false_success ? BK_OK : -77;
  int a = bk7258_sdio_sendsetup(&priv.dev, first, sizeof(first));
  if (a != -EIO || stop_calls != 1 || disable_calls != 1 ||
      last_dma_source != (const uint8_t *)g_sdio_tx_sram ||
      memcmp(g_sdio_tx_sram, first, sizeof(first)) != 0)
    {
      fputs("fixture failed to capture A's source and cleanup\n", stderr);
      return 2;
    }

  unsigned int previous_card_stops = card_stops;
  unsigned int previous_resets = reset_calls;
  if (recover)
    {
#ifdef HAS_TX_QUARANTINE
      /* Quiet readback alone still does not release a quarantined owner. */

      if (bk7258_sdio_sendsetup(&priv.dev, second, sizeof(second)) != -EIO ||
          memcmp(g_sdio_tx_sram, first, sizeof(first)) != 0)
        {
          return 1;
        }
#endif
      simulated_cold_restart();
      fifo_result = BK_OK;
      int b = bk7258_sdio_sendsetup(&priv.dev, second, sizeof(second));
      printf("A_result=%d B_result=%d write_calls=%u explicit_mock_cold_boot=1\n",
             a, b, write_calls);
      return b == BK_OK && !dma_active && write_calls == 2 &&
             !memcmp(g_sdio_tx_sram, second, sizeof(second)) ? 0 : 1;
    }

  fifo_result = BK_OK;
  bool all_rejected = true;
  for (unsigned int attempt = 0; attempt < 3; attempt++)
    {
      int b = bk7258_sdio_sendsetup(&priv.dev, second, sizeof(second));
      printf("attempt=%u A_result=%d stop=%d disable=%d B_result=%d "
             "DMA_active=%u A_source_preserved=%u configs=%u "
             "write_calls=%u enable_calls=%u\n",
             attempt + 1, a, stop_result, disable_result, b, dma_active,
             memcmp(g_sdio_tx_sram, first, sizeof(first)) == 0,
             config_calls, write_calls, enable_calls);
      all_rejected &= b == -EIO;
    }

#ifdef HAS_TX_QUARANTINE
  struct sdio_dev_s *dev = &priv.dev;
  bk7258_sdio_reset(dev);
  bk7258_sdio_widebus(dev, true);
  bk7258_sdio_clock(dev, CLOCK_IDMODE);
  bk7258_sdio_blocksetup(dev, 256, 2);
  all_rejected &= bk7258_sdio_initialize(&dev, NULL) == -EIO;
  all_rejected &= bk7258_sdio_sendcmd(dev, 24, 0) == -EIO;
  all_rejected &= bk7258_sdio_sendcmd(dev, 25, 0) == -EIO;
  all_rejected &= bk7258_sdio_recvsetup(dev, second, sizeof(second)) == -EIO;
  all_rejected &= bk7258_sdio_cancel(dev) == -EIO;
  all_rejected &= lifecycle_calls == 0 && receive_calls == 0 && command_calls == 0;
  bool quiet = !stop_result && !disable_result && !keep_active && !keep_mask &&
               !dma_reassert_pending && !bad_status_read;
  all_rejected &= previous_card_stops == (unsigned int)quiet &&
                  previous_resets == (quiet ? 2u : 0u);
#endif
  return all_rejected && config_calls == 1 && write_calls == 1 &&
         enable_calls == 1 && stop_calls == 1 && disable_calls == 1 &&
         card_stops == previous_card_stops && reset_calls == previous_resets &&
         !memcmp(g_sdio_tx_sram, first, sizeof(first)) ? 0 : 1;
}

static int replay_preflight_fault(const char *name)
{
  _Alignas(4) uint8_t tx[512];
  memset(tx, 0xef, sizeof(tx));
  struct bk7258_sdio_priv_s priv = {
    .initialized = true, .blocklen = 512, .nblocks = 1, .dma_tx_channel = 3
  };
  initial_pending = !strcmp(name, "pending-before-arm");
  unexpected_owner = !strcmp(name, "wrong-owner-before-arm");
  enable_result = !strcmp(name, "enable-failure") ? -21 : 0;
  int a = bk7258_sdio_sendsetup(&priv.dev, tx, sizeof(tx));
  int b = bk7258_sdio_sendsetup(&priv.dev, tx, sizeof(tx));
  unsigned int enabled = enable_result ? 1 : 0;
  printf("preflight A=%d B=%d configs=%u starts=%u enables=%u cleanup=%u\n",
         a, b, config_calls, write_calls, enable_calls, stop_calls);
  return a == -EIO && b == -EIO && config_calls == enabled &&
         enable_calls == enabled && write_calls == 0 && stop_calls == enabled &&
         g_sdio_tx_sram[0] == 0 ? 0 : 1;
}

struct submit_s
{
  struct bk7258_sdio_priv_s *priv;
  uint8_t *buffer;
  int result;
};

static void *submit_thread(void *arg)
{
  struct submit_s *submit = arg;
  submit->result = bk7258_sdio_sendsetup(&submit->priv->dev, submit->buffer,
                                        512);
  return NULL;
}

static int replay_concurrent(void)
{
  _Alignas(4) uint8_t first[512], second[512];
  memset(first, 0x35, sizeof(first));
  memset(second, 0xca, sizeof(second));
  mock_channel = 12;
  struct bk7258_sdio_priv_s priv = {
    .initialized = true, .blocklen = 512, .nblocks = 1, .dma_tx_channel = 12
  };
  struct submit_s submit = { .priv = &priv, .buffer = first };
  pthread_t owner;
  hold_fifo = true;
  if (pthread_create(&owner, NULL, submit_thread, &submit) != 0)
    {
      return 2;
    }

  pthread_mutex_lock(&fifo_barrier);
  while (!fifo_entered)
    {
      pthread_cond_wait(&fifo_event, &fifo_barrier);
    }

  pthread_mutex_unlock(&fifo_barrier);
  int b = bk7258_sdio_sendsetup(&priv.dev, second, sizeof(second));
  bool intact = memcmp(g_sdio_tx_sram, first, sizeof(first)) == 0;
  pthread_mutex_lock(&fifo_barrier);
  release_fifo = true;
  pthread_cond_broadcast(&fifo_event);
  pthread_mutex_unlock(&fifo_barrier);
  pthread_join(owner, NULL);

  printf("concurrent A=%d B=%d source_preserved=%u configs=%u "
         "writes=%u enables=%u\n", submit.result, b, intact, config_calls,
         write_calls, enable_calls);
  return submit.result == OK && b == -EBUSY && intact && config_calls == 1 &&
         write_calls == 1 && enable_calls == 1 ? 0 : 1;
}

#ifdef HAS_TX_IRQ_BARRIER
#define FIXTURE_RX_END  (1u << 3)
#define FIXTURE_TX_END  (1u << 4)
#define FIXTURE_TIMEOUT (1u << 5)
#define FIXTURE_CMD_END (1u << 1)
#define FIXTURE_RX      (FIXTURE_RX_END | (1u << 12))
#define FIXTURE_CMD     (FIXTURE_CMD_END | (1u << 10))

static void shared_fixture_init(void)
{
  sdk_mode = true;
  s_sdio_host.dma_tx_id = mock_channel;
  pending = (1u << 9) | (2u << 20);
  hw.sd_cmd_rsp_int_mask.v = FIXTURE_RX_END | FIXTURE_TX_END |
                             FIXTURE_CMD_END | FIXTURE_TIMEOUT;
#ifdef HAS_CHECKED_COMMAND
  hw.sd_cmd_rsp_int_mask.v |= SDIO_CMD_RESPONSE_TIMEOUT;
#endif
  shared_gdma_pending = true;
}

static void shared_trace(const char *name, const char *point, int result)
{
  printf("%s %s result=%d raw=%08lx mask=%08lx NVIC_pending=%u ISR_active=%u "
         "ISR_entries=%u TX_token=%d TX_posts=%u RX_events=%u CMD_events=%u "
         "timeout_events=%u ARM=%u ICPR_writes=%u GDMA_pending=%u "
         "level_repends=%u TX_posts_before_fresh=%u\n",
         name, point, result, (unsigned long)pending,
         (unsigned long)hw.sd_cmd_rsp_int_mask.v, nvic_pending, active_irq,
         isr_entries, TX_TOKEN, tx_posts, rx_events, command_events,
         timeout_events, arm_calls, clear_calls, shared_gdma_pending,
         level_repends, tx_posts_before_fresh);
}

static int replay_shared_boundary(const char *name)
{
  shared_fixture_init();
  bool no_delivery = !strcmp(name, "shared-no-delivery");
  bool retry = !strcmp(name, "shared-retry");
  uint32_t events = FIXTURE_RX;
  level_rx = !strcmp(name, "shared-rx-level");
  if (!strcmp(name, "shared-cmd-edge"))
    {
      events = FIXTURE_CMD;
    }
  else if (!strcmp(name, "shared-timeout-edge"))
    {
      /* A stale CRC_OK bit is not an RX completion. */
      events = FIXTURE_TIMEOUT | (1u << 12);
    }
  else if (!strcmp(name, "shared-rx-crc"))
    {
      events = FIXTURE_RX_END | (1u << 13);
    }
  else if (!strcmp(name, "shared-coalesced"))
    {
      events = FIXTURE_RX | FIXTURE_CMD | FIXTURE_TIMEOUT;
    }
  else if (!strcmp(name, "shared-old-tx-rx"))
    {
      events = FIXTURE_RX | FIXTURE_TX_END;
    }

  if (no_delivery)
    {
      pending |= FIXTURE_RX;
    }
  else
    {
      event_at_pending_observation = events;
    }

  shared_trace(name, "before-barrier", 0);
  int status = bk_sdio_host_tx_barrier();
  shared_trace(name, "after-barrier", status);
  if (status == BK_OK || arm_calls != 0 || TX_TOKEN || tx_posts || active_irq)
    {
      return 1;
    }

  static uint8_t input[512];
  if (no_delivery)
    {
      int refused = sdio_dma_write_fifo(input, sizeof(input));
      shared_trace(name, "before-IRQ-delivery", refused);
      if (refused == BK_OK || arm_calls != 0 || rx_events || isr_entries ||
          !(pending & FIXTURE_RX_END))
        {
          return 1;
        }

      latch_event(FIXTURE_RX);
      dispatch_pending();
      shared_trace(name, "after-IRQ-delivery", 0);
    }

  bool consumed = isr_entries == 1 &&
                  rx_events == !!(events & FIXTURE_RX_END) &&
                  command_events == !!(events & FIXTURE_CMD_END) &&
                  timeout_events == !!(events & FIXTURE_TIMEOUT) &&
                  !(pending & (events & 0x3fu)) &&
                  shared_gdma_pending && !unexpected_w1c &&
                  level_repends == (unsigned int)level_rx &&
                  !TX_TOKEN && !tx_posts && !clear_calls;
  if (!strcmp(name, "shared-rx-crc"))
    {
      nvic_pending = true; /* An extra shared IRQ carries no fresh RX_END. */
      dispatch_pending();
      shared_trace(name, "after-duplicate-IRQ", 0);
      consumed &= s_sdio_host_data_crc_error && rx_events == 1 &&
                  !TX_TOKEN && !(pending & FIXTURE_RX_END) &&
                  (pending & (1u << 13));
    }

  if (!retry || !consumed)
    {
      return consumed ? 0 : 1;
    }

  /* Only the SDK barrier is explicitly retried here. The task-level
   * lower half retains FAULTED if its recovery ever failed.
   */

  status = bk_sdio_host_tx_barrier();
  int result = BK_FAIL;
  if (status == BK_OK)
    {
      wait_phase = WAIT_B_FRESH;
      result = sdio_dma_write_fifo(input, sizeof(input));
    }

  shared_trace(name, "after-explicit-sdk-retry", result);
  return status == BK_OK && result == BK_OK && rx_events == 1 &&
         arm_calls == 1 && own_fifo_empty && !TX_TOKEN && !clear_calls ? 0 : 1;
}

static int replay_shared_late_or_post_recovery(const char *name)
{
  static uint8_t input[512];
  shared_fixture_init();
  bool after_recovery = !strcmp(name, "shared-post-recovery");
  wait_phase = WAIT_B_FRESH;
  if (after_recovery)
    {
      wait_phase = WAIT_A;
      int first = sdio_dma_write_fifo(input, sizeof(input));
      inject_late();
      if (first == BK_OK || bk_sdio_host_tx_barrier() != BK_OK || TX_TOKEN)
        {
          return 1;
        }

      latch_event(FIXTURE_RX);
      dispatch_pending();
      shared_trace(name, "RX-after-recovery", 0);
      return rx_events == 1 && arm_calls == 1 && tx_posts == 0 &&
             !TX_TOKEN && !clear_calls && !(pending & FIXTURE_RX_END) ? 0 : 1;
    }

  /* Replaces the old after-ICPR window: inject beyond the final check,
   * with the new DMA being armed and local interrupts still masked.
   */

  event_at_arm = FIXTURE_CMD | FIXTURE_RX | FIXTURE_TX_END;
  int result = sdio_dma_write_fifo(input, sizeof(input));
  shared_trace(name, "after-B", result);
  unsigned expected_isr_entries = 2;
#ifdef HAS_BLOCK_RESPONSE
  /* The qualified DATA_WR_END is a separate delivery after FIFO drain. */
  expected_isr_entries++;
#endif
  return result == BK_OK && own_fifo_empty && arm_calls == 1 &&
         rx_events == 1 && command_events == 1 &&
         isr_entries == expected_isr_entries &&
         tx_posts == 1 && !tx_posts_before_fresh && !TX_TOKEN && !clear_calls &&
         !(pending & (FIXTURE_CMD_END | FIXTURE_RX_END | FIXTURE_TX_END)) ? 0 : 1;
}

struct tx_attempt_s
{
  unsigned int blocksetup, config, copy, dma_config, enable, write, arm;
};

static struct tx_attempt_s tx_attempt_counts(void)
{
  return (struct tx_attempt_s){
    blocksetup_calls, config_calls, sram_copy_calls, dma_config_calls,
    enable_calls, write_calls, arm_calls
  };
}

static uint32_t sram_checksum(const void *buffer, size_t size)
{
  const uint8_t *bytes = buffer;
  uint32_t hash = 2166136261u;

  for (size_t i = 0; i < size; i++)
    {
      hash = (hash ^ bytes[i]) * 16777619u;
    }

  return hash;
}

static int replay_cmd12(const char *name)
{
  _Alignas(4) uint8_t first[512], second[512];
  uint8_t saved_sram[sizeof(g_sdio_tx_sram)];
  struct bk7258_sdio_priv_s priv = {
    .initialized = true, .blocklen = 512, .nblocks = 1, .dma_tx_channel = 3,
    .single_write = true
  };
  struct sdio_dev_s *dev = &priv.dev;
  bool success = !strcmp(name, "cmd12-success");
  bool data_failed = !strcmp(name, "cmd12-first-data-error");
  bool bypass = !strcmp(name, "cmd12-bypass");

  memset(first, 0x35, sizeof(first));
  memset(second, 0xca, sizeof(second));
  if (!strcmp(name, "cmd12-bad-r1") || !strcmp(name, "cmd12-sram"))
    {
      card_r1 = 0x80000900u;
    }
  else if (!success)
    {
      if (!strcmp(name, "cmd12-send-timeout") || bypass)
        {
          card_result = -81; /* Maps to -ETIMEDOUT in the SDK boundary mock. */
        }
      else
        {
          card_wait_result = -81;
        }
    }

#ifdef HAS_BLOCK_RESPONSE
  if (data_failed)
    {
      /* Distinct cleanup error preserves the new typed data timeout. */
      card_wait_result = 0;
      card_r1 = 0x80000900u;
    }
#endif
  int cmd12_result = card_result ? card_result : card_wait_result;
  uint32_t r1 = card_r1;
  int expected_a = data_failed ? EXPECTED_LOWER_TIMEOUT :
                   r1 != 0 ? -EIO : success ? OK : -ETIMEDOUT;

  sdk_mode = true;
  s_sdio_host.dma_tx_id = mock_channel;
  pending = 1u << 9;
  software_generation = 1;
  wait_phase = data_failed ? WAIT_A : WAIT_B_FRESH;
  int a = bk7258_sdio_sendsetup(dev, first, sizeof(first));
  bool faulted = g_sdio_tx_state == BK7258_SDIO_TX_FAULTED;
  bool idle = g_sdio_tx_state == BK7258_SDIO_TX_IDLE;
  bool a_fifo = own_fifo_empty;
  bool a_completed = arm_calls == 1 && write_calls == 1 && sram_copy_calls == 1 &&
                     a_fifo == !data_failed && card_stops == 1 &&
                     card_wait_calls == (unsigned int)(card_result == 0) &&
                     card_r1_calls == (unsigned int)(cmd12_result == 0) &&
                     !memcmp(g_sdio_tx_sram, first, sizeof(first));
  memcpy(saved_sram, g_sdio_tx_sram, sizeof(saved_sram));
  struct tx_attempt_s before = tx_attempt_counts();

  /* Restore a healthy mock card before exercising the real B entry guards.
   * Only a latched software fault can block its normal write path now.
   */

  card_result = card_wait_result = 0;
  card_r1 = 0;
  bool bypass_blocked = true;
  if (bypass)
    {
      bk7258_sdio_reset(dev);
      bk7258_sdio_widebus(dev, true);
      bk7258_sdio_clock(dev, CLOCK_IDMODE);
      int init = bk7258_sdio_initialize(&dev, NULL);
      int cmd24 = bk7258_sdio_sendcmd(dev, 24, 0);
      int cmd25 = bk7258_sdio_sendcmd(dev, 25, 0);
      int cancel = bk7258_sdio_cancel(dev);
      printf("bypass init=%d cmd24=%d cmd25=%d cancel=%d lifecycle=%u commands=%u\n",
             init, cmd24, cmd25, cancel, lifecycle_calls, command_calls);
      bypass_blocked = init == -EIO && cmd24 == -EIO && cmd25 == -EIO &&
                      cancel == -EIO && lifecycle_calls == 0 && command_calls == 0;
    }

  software_generation = 2;
  wait_phase = WAIT_B_FRESH;
  own_fifo_empty = false;
  bk7258_sdio_blocksetup(dev, 512, 1);
  priv.single_write = true;
  int b = bk7258_sdio_sendsetup(dev, second, sizeof(second));
  struct tx_attempt_s after = tx_attempt_counts();
  unsigned int b_blocksetup = after.blocksetup - before.blocksetup;
  unsigned int b_config = after.config - before.config;
  unsigned int b_copy = after.copy - before.copy;
  unsigned int b_dma_config = after.dma_config - before.dma_config;
  unsigned int b_enable = after.enable - before.enable;
  unsigned int b_write = after.write - before.write;
  unsigned int b_arm = after.arm - before.arm;
  bool retained = !memcmp(saved_sram, g_sdio_tx_sram, sizeof(saved_sram));

  printf("%s A_result=%d A_own_fifo=%u CMD12_result=%d R1=%08lx R1_valid=%u "
         "TX_state=%s B_result=%d B_blocksetup_calls=%u B_config_calls=%u "
         "B_memcpy_calls=%u B_DMA_config_calls=%u B_DMA_enable_calls=%u "
         "B_write_calls=%u B_ARM=%u SRAM_before=%08lx SRAM_after=%08lx\n",
         name, a, a_fifo, cmd12_result, (unsigned long)r1, cmd12_result == 0,
         faulted ? "FAULTED" : idle ? "IDLE" : "OTHER", b, b_blocksetup,
         b_config, b_copy, b_dma_config, b_enable, b_write, b_arm,
         (unsigned long)sram_checksum(saved_sram, sizeof(saved_sram)),
         (unsigned long)sram_checksum(g_sdio_tx_sram, sizeof(g_sdio_tx_sram)));

  unsigned int allowed = success;
  return a == expected_a && a_completed && bypass_blocked &&
         (success ? idle : faulted) && b == (success ? OK : -EIO) &&
         b_blocksetup == allowed && b_config == allowed && b_copy == allowed &&
         b_dma_config == 2u * allowed && b_enable == allowed &&
         b_write == allowed && b_arm == allowed && own_fifo_empty == success &&
         card_stops == 1u + allowed &&
         (success ? !memcmp(g_sdio_tx_sram, second, sizeof(second)) :
                    retained && g_sdio_tx_state == BK7258_SDIO_TX_FAULTED) ? 0 : 1;
}

static int replay_lower_recovered(const char *name)
{
  _Alignas(4) uint8_t first[512] = {1}, second[512] = {2};
  struct bk7258_sdio_priv_s priv = {
    .initialized = true, .blocklen = 512, .nblocks = 1, .dma_tx_channel = 3,
    .single_write = true
  };

  sdk_mode = true;
  scenario = name;
  if (!strcmp(name, "irq-lower-bank-one"))
    {
      mock_channel = 12;
      priv.dma_tx_channel = 12;
    }

  s_sdio_host.dma_tx_id = mock_channel;
  pending = 1u << 9;
  software_generation = 1;
  wait_phase = WAIT_A;
  int a = bk7258_sdio_sendsetup(&priv.dev, first, sizeof(first));
  int recovered = g_sdio_tx_state == BK7258_SDIO_TX_IDLE;
  software_generation = 2;
  wait_phase = WAIT_B_STALE;
  priv.single_write = true;
  int b = bk7258_sdio_sendsetup(&priv.dev, second, sizeof(second));
  printf("lower A=%d verified_recovery=%d B=%d own_fifo=%u "
         "CMD12_calls=%u ARM_calls=%u token=%d stop_boundary_irqs=%u\n",
         a, recovered, b, own_fifo_empty, card_stops, arm_calls, TX_TOKEN,
         stop_boundary_irqs);
  if (!strcmp(name, "irq-lower-faulted"))
    {
      return a == EXPECTED_LOWER_TIMEOUT && !recovered && b == -EIO && arm_calls == 1 &&
             g_sdio_tx_state == BK7258_SDIO_TX_FAULTED ? 0 : 1;
    }

  if ((!strcmp(name, "irq-after-inactive") || !strcmp(name, "irq-during-stop")) &&
      stop_boundary_irqs != 1)
    {
      return 1;
    }

  return a == EXPECTED_LOWER_TIMEOUT && recovered && b == OK && own_fifo_empty &&
         card_stops == 2 && arm_calls == 2 && TX_TOKEN == 0 ? 0 : 1;
}
#endif

#ifdef HAS_BLOCK_RESPONSE
static unsigned int posts_before_response;
static unsigned int posts_before_callback;
static uint32_t supplied_response;

static void block_response_inject(unsigned int status, uint32_t other)
{
  supplied_response = (1u << 4) | (status << 20) | other;
  printf("inject DMA_complete=%u remaining=%u FIFO_EMPTY=%u DATA_WR_END=1 "
         "DATA_WR_END_mask=%u WR_STATUS=%u state=%u posts=%u raw=%08lx\n",
         !sdk_dma_active, sdk_remain, !!(pending & (1u << 9)),
         !!(hw.sd_cmd_rsp_int_mask.v & (1u << 4)), status,
         (unsigned int)s_sdio_tx_response, tx_posts,
         (unsigned long)supplied_response);
  inject_write_end(status, other);
}

static void simulate_block_wait(void)
{
  block_waits++;
  if (!s_sdio_host.dma_tx_en)
    {
      block_response_inject(block_waits == 1 ? 6u : 2u, 0);
      return;
    }

  if (!strcmp(scenario, "block-ambiguous"))
    {
      block_response_inject(2, 0);
    }
  else if (!strcmp(scenario, "block-before-callback"))
    {
      sdk_dma_active = false;
      sdk_remain = 0;
      block_response_inject(2, 0);
      posts_before_callback = tx_posts;
    }
  else if (!strcmp(scenario, "block-after-dma"))
    {
      sdk_dma_active = false;
      sdk_remain = 0;
      pending &= ~(1u << 9);
      sdio_dma_tx_finish(s_sdio_host.dma_tx_id);
      posts_before_response = tx_posts;
      block_response_inject(2, 0);
      posts_before_callback = tx_posts; /* FIFO has not drained yet. */
      own_fifo_empty = true;
      inject_fifo_empty();
      return;
    }

  complete_dma_and_drain();
  posts_before_response = tx_posts;
  if (!strcmp(scenario, "block-fifo-only") || !strcmp(scenario, "block-timeout") ||
      !strcmp(scenario, "block-stale") || !strcmp(scenario, "block-before-callback") ||
      !strcmp(scenario, "block-ambiguous"))
    {
      return;
    }

  uint32_t other = !strcmp(scenario, "block-shared")
                    ? FIXTURE_CMD | FIXTURE_RX | FIXTURE_TIMEOUT : 0;
  block_response_inject(!strcmp(scenario, "block-rejected") ? 6u : 2u, other);
  if (!strcmp(scenario, "block-duplicate"))
    {
      block_response_inject(6, 0);
    }
}

static int replay_block_response(const char *name)
{
  shared_fixture_init();
  scenario = name;
  wait_phase = WAIT_BLOCK;
  _Alignas(4) uint8_t input[1024];
  memset(input, 0x5a, sizeof(input));

  if (!strcmp(name, "block-cpu-first"))
    {
      s_sdio_host.dma_tx_en = false;
      memset(g_sdio_tx_sram, 0x7c, sizeof(g_sdio_tx_sram));
      uint32_t before = sram_checksum(g_sdio_tx_sram, sizeof(g_sdio_tx_sram));
      int sdk = sdio_host_cpu_write_fifo(input, sizeof(input));
      uint32_t after = sram_checksum(g_sdio_tx_sram, sizeof(g_sdio_tx_sram));
      printf("%s DMA_completion=NA FIFO_EMPTY=%u DATA_WR_END_raw=%u "
             "DATA_WR_END_mask=%u WR_STATUS=%u response_state=%u confirmed=%u "
             "posts=%u SDK_return=%d lower_return=NA CMD12=NA SRAM_safe=%u "
             "CPU_words=%u waits=%u\n",
             name, !!(pending & (1u << 9)), !!(supplied_response & (1u << 4)),
             !!(hw.sd_cmd_rsp_int_mask.v & (1u << 4)),
             (unsigned int)SDIO_TX_WR_STATUS(s_sdio_tx_response_raw),
             (unsigned int)s_sdio_tx_response, s_sdio_tx_response == SDIO_RESP_ACCEPTED,
             tx_posts, sdk, before == after, cpu_fifo_words, block_waits);
      return sdk == BK_FAIL && s_sdio_tx_response == SDIO_RESP_REJECTED &&
             before == after && cpu_fifo_words == 128 && block_waits == 1 &&
             tx_posts == 1 && TX_TOKEN == 0 ? 0 : 1;
    }

  struct bk7258_sdio_priv_s priv = {
    .initialized = true, .blocklen = 512, .nblocks = 1, .dma_tx_channel = 3,
    .single_write = true,
  };
  if (!strcmp(name, "block-stale"))
    {
      event_at_arm = FIXTURE_TX_END | (2u << 20);
    }
  else if (!strcmp(name, "block-fifo-only"))
    {
      card_write_status = 6;
    }
  else if (!strcmp(name, "block-cmd12"))
    {
      card_wait_result = BK_ERR_SDIO_HOST_CMD_RSP_TIMEOUT;
    }

  bool missing = !strcmp(name, "block-stale") || !strcmp(name, "block-timeout") ||
                 !strcmp(name, "block-fifo-only");
  bool rejected = !strcmp(name, "block-rejected");
  bool ambiguous = !strcmp(name, "block-ambiguous");
  int lower = bk7258_sdio_sendsetup(&priv.dev, input, 512);
  priv.waitset = SDIOWAIT_TRANSFERDONE | SDIOWAIT_TIMEOUT;
  sdio_eventset_t event = bk7258_sdio_eventwait(&priv.dev);
  sdio_eventset_t expected_event = lower == -ETIMEDOUT ? SDIOWAIT_TIMEOUT :
                          lower < 0 ? SDIOWAIT_ERROR : SDIOWAIT_TRANSFERDONE;
  uint32_t raw = s_sdio_tx_response_raw;
  unsigned int posted = tx_posts;
  bool sram_safe = !memcmp(g_sdio_tx_sram, input, 512);
  bool faulted = g_sdio_tx_state == BK7258_SDIO_TX_FAULTED;
  int sdk = sdk_block_result;
  unsigned int expected_state = missing ? SDIO_RESP_TIMEOUT :
      rejected ? SDIO_RESP_REJECTED : ambiguous ? SDIO_RESP_UNCERTAIN : SDIO_RESP_ACCEPTED;
  printf("%s DMA_completion=%u FIFO_EMPTY=%u DATA_WR_END_raw=%u "
         "DATA_WR_END_mask=%u WR_STATUS=%u captured_raw=%08lx response_state=%u "
         "confirmed=%u posts=%u SDK_return=%d lower_return=%d CMD12_calls=%u "
         "CMD12_wait=%d FAULTED=%u SRAM_safe=%u eventwait_flags=%u pending=%08lx\n",
         name, s_sdio_host.tx_transfered_len == 512, own_fifo_empty,
         !!(supplied_response & (1u << 4)), !!(hw.sd_cmd_rsp_int_mask.v & (1u << 4)),
         (unsigned int)SDIO_TX_WR_STATUS(supplied_response ? supplied_response : pending),
         (unsigned long)raw, (unsigned int)s_sdio_tx_response,
         s_sdio_tx_response == SDIO_RESP_ACCEPTED, posted, sdk, lower, card_stops,
         card_wait_result, faulted, sram_safe, event, (unsigned long)pending);

  if (!sram_safe || event != expected_event || priv.events || priv.waitset ||
      card_stops != 1 || !own_fifo_empty ||
      s_sdio_host.tx_transfered_len != 512 || arm_calls != 1 || TX_TOKEN ||
      posts_before_callback || unexpected_w1c || clear_calls ||
      s_sdio_tx_response != expected_state)
    {
      return 1;
    }

  if (!strcmp(name, "block-cmd12"))
    {
      unsigned int enables = enable_calls;
      unsigned int copies = sram_copy_calls;
      input[0] = 0xa5;
      int b = bk7258_sdio_sendsetup(&priv.dev, input, 512);
      printf("%s B_result=%d B_enables=%u B_copies=%u B_ARM=%u\n",
             name, b, enable_calls - enables, sram_copy_calls - copies, arm_calls - 1);
      return sdk == BK_OK && lower == -ETIMEDOUT && faulted && posted == 1 &&
             b == -EIO && enable_calls == enables && sram_copy_calls == copies &&
             arm_calls == 1 && ((const uint8_t *)g_sdio_tx_sram)[0] == 0x5a ? 0 : 1;
    }

  if (!strcmp(name, "block-shared") &&
      (command_events != 1 || rx_events != 1 || timeout_events != 1))
    {
      return 1;
    }

  if (missing)
    {
      return sdk == EXPECTED_WAIT_TIMEOUT && lower == -ETIMEDOUT && !posted &&
             !raw && !posts_before_response ? 0 : 1;
    }

  if (rejected || ambiguous)
    {
      return sdk == BK_FAIL && lower == -EIO && posted == 1 &&
             (raw & FIXTURE_TX_END) && SDIO_TX_WR_STATUS(raw) ==
             (rejected ? 6u : 2u) ? 0 : 1;
    }

  return sdk == BK_OK && lower == OK && posted == 1 &&
         (raw & FIXTURE_TX_END) && SDIO_TX_WR_STATUS(raw) == 2u &&
         (!strcmp(name, "block-before-callback") || !posts_before_response) ? 0 : 1;
}
#endif

#ifdef HAS_CHECKED_COMMAND
static int replay_checked_cmd(const char *name)
{
  checked_case = name;
  struct bk7258_sdio_priv_s priv = { .initialized = true, .cmd_timeout = 240 };
  uint32_t index = name[1] == '2' ? 12u : 13u;
  uint32_t type = SDIO_HOST_CMD_RSP_SHORT;
  int expected = 0;
  int expected_sdk = BK_OK;
  unsigned int expected_wire = 1;
  unsigned int expected_peak = 1;
  bool post_timeout = is_checked_case("13-after-timeout");
  bool post_success = is_checked_case("13-after-success");

  if (is_checked_case("12-send-fail"))
    {
      card_result = BK_FAIL;
      expected = -EIO;
      expected_sdk = BK_FAIL;
      expected_wire = expected_peak = 0;
    }
  else if (is_checked_case("12-timeout") || post_timeout)
    {
      card_wait_result = BK_ERR_SDIO_HOST_CMD_RSP_TIMEOUT;
      expected = -ETIMEDOUT;
      expected_sdk = BK_ERR_SDIO_HOST_CMD_RSP_TIMEOUT;
      expected_peak = 0;
    }
  else if (is_checked_case("12-r1-error"))
    {
      expected = -EIO;
    }
  else if (is_checked_case("13-old") || is_checked_case("13-old-queue") ||
           is_checked_case("13-config-window"))
    {
      expected = -EIO;
      expected_sdk = BK_FAIL;
      expected_wire = expected_peak = 0;
      if (is_checked_case("13-old"))
        pending = (13u << 14) | (1u << 10) | (1u << 1);
      if (is_checked_case("13-old-queue"))
        {
          command_queue_depth = command_queue_peak = expected_peak = 1;
          command_queue_value = (13u << 14) | (1u << 10) | (1u << 1);
        }
    }
  else if (is_checked_case("13-index") || is_checked_case("13-crc") ||
           is_checked_case("13-full") || is_checked_case("13-norsp") ||
           is_checked_case("13-long") || is_checked_case("13-duplicate"))
    {
      expected = -EIO;
      expected_sdk = is_checked_case("13-crc") ?
                     BK_ERR_SDIO_HOST_CMD_RSP_CRC_FAIL : BK_FAIL;
      if (is_checked_case("13-full"))
        {
          command_post_fail = true;
          expected_peak = 16;
        }
    }
  else if (is_checked_case("13-hw-timeout"))
    {
      expected = -ETIMEDOUT;
      expected_sdk = BK_ERR_SDIO_HOST_CMD_RSP_TIMEOUT;
    }
  else if (is_checked_case("13-rx"))
    {
      hw.sd_cmd_rsp_int_mask.v |= 1u << 3;
    }
  else if (is_checked_case("13-tx"))
    {
      s_sdio_host.dma_tx_id = mock_channel;
      sdio_tx_response_begin();
      s_sdio_tx_phase = SDIO_TX_DRAIN;
      hw.sd_cmd_rsp_int_mask.v |= 1u << 9;
    }

  card_r1 = is_checked_case("12-r1-error") ? 0x80000900u : 0x00000900u;
  priv.command_r1 = 0xa5a5a5a5u;
  int actual;
  if (index == 12)
    {
      priv.single_write = true;
      actual = bk7258_sdio_finish_single_transfer(&priv, OK);
    }
  else
    {
      actual = bk7258_sdio_sendcmd(&priv.dev, index | (1u << 6), 0x12340000u);
    }

  bool faulted = g_sdio_tx_state == BK7258_SDIO_TX_FAULTED;
  bool valid = s_checked_cmd.state == SDIO_CMD_IDLE;
  int sdk = checked_sdk_result;
  printf("checked-%s cmd=%u type=%u raw=%08x rsp0=%08x current_raw=%08x "
         "queue_len=%u queue_peak=%u attribution=%s sdk=%d lower=%d faulted=%u "
         "wire=%u configs=%u wait_ms=%u model_elapsed_ms=%u tx_posts=%u rx_calls=%u lower_r1=%08x\n",
         name, (unsigned)index, (unsigned)type, (unsigned)s_checked_cmd.raw,
         (unsigned)s_checked_cmd.rsp0, (unsigned)(pending | model_cmd_raw),
         command_queue_depth, command_queue_peak, valid ? "owned" : "fault",
         sdk, actual, faulted, model_wire_starts, model_cmd_cfg, old_wait_budget,
         model_wait_elapsed,
         tx_posts, rx_events, (unsigned)priv.command_r1);

  if (actual != expected || sdk != expected_sdk || faulted != (expected != 0) ||
      valid != (expected_sdk == BK_OK) || model_wire_starts != expected_wire ||
      command_queue_peak != expected_peak)
    return 1;
  if (is_checked_case("13-rx") && rx_events != 1) return 1;
  if (is_checked_case("13-tx") &&
      (s_sdio_tx_response != SDIO_RESP_ACCEPTED || tx_posts != 1u)) return 1;
  if (actual == OK && index == 13 &&
      (priv.command_r1 != card_r1 || model_rsp0 != 0xdeadbeef))
    return 1;
  if (expected != 0 && index == 13 && priv.command_r1 != 0) return 1;
  if (expected_wire && old_wait_budget != BK7258_SDIO_CMD_WAIT_MS) return 1;

  if (is_checked_case("13-late") && model_wait_elapsed != 99) return 1;
  if (post_success || post_timeout || is_checked_case("13-hw-timeout") ||
      is_checked_case("13-old") || is_checked_case("12-timeout"))
    {
      unsigned int wire_before = model_wire_starts;
      command_model_queue = true;
      command_inject((index << 14) | (1u << 10) | (1u << 1), 0x100);
      command_model_queue = false;
      bk_sdio_host_reset_sd_state();
      const sdio_host_cmd_cfg_t cfg = { .cmd_index = index, .response = type,
        .crc_check = true };
      uint32_t r1 = 0xfeed;
      card_wait_result = BK_OK;
      int again = bk_sdio_host_command_r1_checked(&cfg, 100, &r1);
      int lower_again = bk7258_sdio_sendcmd(&priv.dev, index | (1u << 6), 0);
      printf("late cmd=%u raw=%08x rsp0=%08x queue_len=%u attribution=fault "
             "retry_sdk=%d retry_lower=%d faulted=%u wire_delta=%u\n",
             (unsigned)index, (unsigned)model_cmd_raw, (unsigned)model_rsp0,
             command_queue_depth, again, lower_again,
             g_sdio_tx_state == BK7258_SDIO_TX_FAULTED,
             model_wire_starts - wire_before);
      if (again != BK_FAIL || lower_again != -EIO || command_queue_depth ||
          model_wire_starts != wire_before || r1 != 0xfeed ||
          g_sdio_tx_state != BK7258_SDIO_TX_FAULTED)
        return 1;
    }

  return 0;
}
#endif


#ifdef HAS_TX_QUARANTINE
static int replay_sram_bounds(void)
{
  struct bk7258_sdio_priv_s dev = {
    .initialized = true, .blocklen = 512, .nblocks = 1, .dma_tx_channel = 3,
  };
  _Alignas(4) uint8_t input[8704];

  for (size_t index = 0; index < sizeof(input); index++)
    {
      input[index] = (uint8_t)(index * 37u + 11u);
    }

  for (size_t bytes = 512; bytes <= 8192; bytes += 7680)
    {
      dev.nblocks = bytes / 512;
      int ret = bk7258_sdio_sendsetup(&dev.dev, input, bytes);
      printf("SRAM bytes=%zu ret=%d config=%u writes=%u copies=%u\n",
             bytes, ret, config_calls, write_calls, sram_copy_calls);
      if (ret != OK || last_dma_source != (const uint8_t *)g_sdio_tx_sram ||
          memcmp(g_sdio_tx_sram, input, bytes) != 0)
        {
          return 1;
        }
    }

  unsigned int writes = write_calls;
  unsigned int copies = sram_copy_calls;
  dev.nblocks = 1;
  if (bk7258_sdio_sendsetup(&dev.dev, NULL, 512) != -EINVAL ||
      bk7258_sdio_sendsetup(&dev.dev, input, 0) != -EINVAL ||
      bk7258_sdio_sendsetup(&dev.dev, input, 1024) != -EINVAL)
    {
      return 1;
    }

  dev.nblocks = sizeof(input) / 512;
  if (bk7258_sdio_sendsetup(&dev.dev, input, sizeof(input)) != -E2BIG ||
      write_calls != writes || sram_copy_calls != copies)
    {
      return 1;
    }

  puts("SDIO shared TX SRAM: 512 and 8192-byte snapshots and invalid bounds PASS");
  return 0;
}
#endif

int main(int argc, char **argv)
{
  if (argc != 2) return 2;
  const char *name = argv[1];
#ifdef HAS_TX_QUARANTINE
  if (!strcmp(name, "sram-bounds")) return replay_sram_bounds();
#endif
#ifdef HAS_BLOCK_RESPONSE
  hw.sd_cmd_rsp_int_mask.v |= 1u << 4;
#ifdef HAS_CHECKED_COMMAND
  hw.sd_cmd_rsp_int_mask.v |= SDIO_IRQ_CMD_EVENTS;
  if (!strncmp(name, "checked-", 8)) return replay_checked_cmd(name + 8);
#endif
  if (!strncmp(name, "block-", 6)) return replay_block_response(name);
#endif
#ifdef HAS_TX_IRQ_BARRIER
  if (!strcmp(name, "shared-late-arm") || !strcmp(name, "shared-post-recovery"))
    return replay_shared_late_or_post_recovery(name);
  if (!strncmp(name, "shared-", 7)) return replay_shared_boundary(name);
  if (!strncmp(name, "cmd12-", 6)) return replay_cmd12(name);
  if (!strncmp(name, "irq-lower-", 10) || !strcmp(name, "irq-during-stop") ||
      !strcmp(name, "irq-after-inactive")) return replay_lower_recovered(name);
  if (!strncmp(name, "irq-", 4)) return replay_recovery(name);
#endif
  if (!strcmp(name, "stale-irq")) return replay_irq(true);
  if (!strcmp(name, "reject-card-status")) return replay_rejected_card_write();
  if (!strcmp(name, "fresh-irq")) return replay_irq(false);
  if (!strcmp(name, "concurrent")) return replay_concurrent();
  if (!strcmp(name, "pending-before-arm") ||
      !strcmp(name, "wrong-owner-before-arm") ||
      !strcmp(name, "enable-failure"))
    {
      return replay_preflight_fault(name);
    }

  return replay_dma_stop(name);
}
