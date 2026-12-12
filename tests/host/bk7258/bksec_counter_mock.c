/* SPDX-License-Identifier: Apache-2.0 */

#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bk7258_sec_counter.h"

#define CONFIG_SPE 1
#define CONFIG_AON_ENCP 1
#define CONFIG_ATE_TEST 0

enum
{
  OTP_BL1_SECURITY_COUNTER = 10,
  OTP_BL2_SECURITY_COUNTER = 11,
  OTP_READ_WRITE = 0,
  OTP_READ_ONLY = 3,
  OTP_NO_ACCESS = 15,
  BK_OK = 0,
  BK_FAIL = -1,
  BK_ERR_OTP_INDEX_WRONG = -14,
  BK_ERR_OTP_OPERATION_ERROR = -8,
  BK_ERR_NO_READ_PERMISSION = -3,
  BK_ERR_OTP_READ_BUFFER_NULL = -2,
  BK_ERR_OTP_ADDR_OUT_OF_RANGE = -5,
  BK_ERR_OTP_INIT_FAIL = -13
};

static const struct
{
  uint32_t allocated_size;
  uint32_t offset;
} otp_map[] =
{
  [BKSEC_BL1_ITEM] = {BKSEC_BL1_SIZE, 0x188},
  [BKSEC_BL2_ITEM] = {BKSEC_BL2_SIZE, 0x200}
};

static struct
{
  int hal;
} s_otp;

static bool active;
static bool init_error;
static bool map_busy;
static uint32_t intr;
static uint32_t status_bits;
static uint32_t fail_word = UINT32_MAX;
static unsigned int call_count;
static unsigned int opens;
static unsigned int closes;
static uint32_t words[144];
static uint32_t perms[144];
static uint32_t masks[144];

static int switch_map(uint8_t id)
{
  assert(id == 1 && !active);
  if (map_busy)
    {
      return -1;
    }

  active = true;
  opens++;
  return 0;
}

static int otp_active(void)
{
  return init_error ? -1 : 0;
}

static void sleep_otp(void)
{
  assert(active);
  active = false;
  closes++;
}

#define OTP_SLEEP() sleep_otp();

static uint32_t otp_hal_read_intrpt_status(int *hal)
{
  assert(active && hal == &s_otp.hal);
  return intr;
}

static uint32_t otp_hal_read_status(int *hal)
{
  assert(active && hal == &s_otp.hal);
  return status_bits;
}

static uint32_t otp_hal_read_otp_permission(int *hal, uint32_t word)
{
  assert(active && hal == &s_otp.hal && (word == 98 || word >= 128));
  return perms[word];
}

static uint32_t otp_hal_read_otp_mask(int *hal, uint32_t word)
{
  assert(active && hal == &s_otp.hal && (word == 98 || word >= 128));
  return masks[word];
}

static uint32_t otp_read_otp(uint32_t word)
{
  assert(active && (word == 98 || (word >= 128 && word < 144)));
  call_count++;
  if (word == fail_word)
    {
      status_bits = 2;
    }

  return words[word];
}

#include "otp-counter-readonly.inc"

#define FAR
#define main bksec_main
#include "bk7258_sec_main.c"
#undef main

static void expect_rejection(unsigned int item, uint32_t size,
                             enum bksec_status_e wanted, int32_t error,
                             int32_t permission, int32_t mask,
                             unsigned int read_calls)
{
  uint8_t buffer[BKSEC_BL2_SIZE];
  struct bksec_result_s result;
  unsigned int i;

  memset(buffer, 0xa5, sizeof(buffer));
  assert(bk7258_otp_counter_read(item, buffer, size, &result) == wanted);
  assert(result.api_error == error);
  assert(result.permission == permission);
  assert(result.mask == mask);
  assert(!active && opens == closes);
  assert(call_count == read_calls);
  for (i = 0; i < sizeof(buffer); i++)
    {
      assert(buffer[i] == 0xa5);
    }
}

int main(int argc, char **argv)
{
  const char *mode;
  char *command[] = {"bksec", "counter", NULL};
  int ret;

  assert(argc == 2);
  mode = argv[1];

  if (strcmp(mode, "zero") == 0)
    {
      assert(bksec_main(2, command) == EXIT_SUCCESS);
      assert(call_count == 17 && opens == 2 && closes == 2);
    }
  else if (strcmp(mode, "ones") == 0)
    {
      memset(words, 0xff, sizeof(words));
      assert(bksec_main(2, command) == EXIT_SUCCESS);
    }
  else if (strcmp(mode, "endian") == 0)
    {
      words[98] = 0x010003ff;
      words[128] = 0x00000081;
      words[143] = 0x80000000;
      assert(bksec_main(2, command) == EXIT_SUCCESS);
    }
  else if (strcmp(mode, "broken") == 0)
    {
      words[98] = 0x80000017;
      assert(bksec_main(2, command) == EXIT_SUCCESS);
    }
  else if (strcmp(mode, "mask") == 0)
    {
      masks[143] = 3;
      expect_rejection(BKSEC_BL2_ITEM, 64, BKSEC_MASKED,
                       BK_ERR_NO_READ_PERMISSION, 0, 3, 0);
      ret = bksec_main(2, command);
      assert(ret == EXIT_FAILURE && call_count == 1);
    }
  else if (strcmp(mode, "denied") == 0)
    {
      perms[143] = OTP_NO_ACCESS;
      expect_rejection(BKSEC_BL2_ITEM, 64, BKSEC_PERMISSION_DENIED,
                       BK_ERR_NO_READ_PERMISSION, OTP_NO_ACCESS, 0, 0);
    }
  else if (strcmp(mode, "permission-fault") == 0)
    {
      intr = 1u << 4;
      expect_rejection(BKSEC_BL1_ITEM, 4, BKSEC_PERMISSION_DENIED,
                       BK_ERR_NO_READ_PERMISSION, -1, -1, 0);
    }
  else if (strcmp(mode, "readonly") == 0)
    {
      perms[98] = OTP_READ_ONLY;
      perms[143] = OTP_READ_ONLY;
      assert(bksec_main(2, command) == EXIT_SUCCESS);
    }
  else if (strcmp(mode, "length") == 0)
    {
      expect_rejection(BKSEC_BL2_ITEM, 63, BKSEC_LENGTH_ERROR,
                       BK_ERR_OTP_ADDR_OUT_OF_RANGE, -1, -1, 0);
      expect_rejection(BKSEC_BL1_ITEM, 5, BKSEC_LENGTH_ERROR,
                       BK_ERR_OTP_ADDR_OUT_OF_RANGE, -1, -1, 0);
      assert(opens == 0);
    }
  else if (strcmp(mode, "controller") == 0)
    {
      fail_word = 143;
      expect_rejection(BKSEC_BL2_ITEM, 64, BKSEC_CONTROLLER_FAILURE,
                       BK_ERR_OTP_OPERATION_ERROR, 0, 0, 16);
    }
  else if (strcmp(mode, "init") == 0)
    {
      init_error = true;
      expect_rejection(BKSEC_BL1_ITEM, 4, BKSEC_CONTROLLER_FAILURE,
                       BK_ERR_OTP_INIT_FAIL, -1, -1, 0);
    }
  else if (strcmp(mode, "busy") == 0)
    {
      map_busy = true;
      expect_rejection(BKSEC_BL2_ITEM, 64, BKSEC_CONTROLLER_FAILURE,
                       BK_FAIL, -1, -1, 0);
      assert(opens == 0);
    }
  else if (strcmp(mode, "other-field") == 0)
    {
      expect_rejection(12, 4, BKSEC_LENGTH_ERROR, BK_ERR_OTP_INDEX_WRONG,
                       -1, -1, 0);
      assert(opens == 0);
    }
  else if (strcmp(mode, "usage") == 0)
    {
      command[1] = "12";
      assert(bksec_main(2, command) == EXIT_FAILURE && opens == 0);
    }
  else
    {
      assert(false);
    }

  printf("TEST %s passed (data_reads=%u)\n", mode, call_count);
  return EXIT_SUCCESS;
}
