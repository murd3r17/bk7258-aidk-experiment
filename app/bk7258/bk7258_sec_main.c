/* SPDX-License-Identifier: Apache-2.0 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bk7258_sec_counter.h"

static unsigned int bksec_decode_bl1(const uint8_t *bytes)
{
  uint32_t bitmap = (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8) |
                    ((uint32_t)bytes[2] << 16) | ((uint32_t)bytes[3] << 24);
  unsigned int count = 0;

  while ((bitmap & 1) != 0)
    {
      count++;
      bitmap >>= 1;
    }

  return count;
}

static unsigned int bksec_decode_bl2(const uint8_t *bytes)
{
  unsigned int count = 0;
  unsigned int i;

  for (i = 0; i < BKSEC_BL2_SIZE; i++)
    {
      uint8_t value = bytes[i];
      while (value != 0)
        {
          count++;
          value &= value - 1;
        }
    }

  return count;
}

static const char *bksec_status_name(enum bksec_status_e status)
{
  switch (status)
    {
      case BKSEC_OK:
        return "ok";
      case BKSEC_PERMISSION_DENIED:
        return "permission-denied";
      case BKSEC_MASKED:
        return "masked";
      case BKSEC_LENGTH_ERROR:
        return "length-error";
      default:
        return "controller-failure";
    }
}

static enum bksec_status_e bksec_print(const char *name, unsigned int item,
                                      uint32_t size)
{
  static const char hex[] = "0123456789abcdef";
  uint8_t bytes[BKSEC_BL2_SIZE];
  char encoded[2 * BKSEC_BL2_SIZE + 1];
  char suffix[sizeof(encoded) + 32] = {0};
  struct bksec_result_s result;
  enum bksec_status_e status;
  uint32_t i;

  status = bk7258_otp_counter_read(item, bytes, size, &result);
  if (status == BKSEC_OK)
    {
      unsigned int counter = item == BKSEC_BL1_ITEM ?
                             bksec_decode_bl1(bytes) : bksec_decode_bl2(bytes);

      for (i = 0; i < size; i++)
        {
          encoded[2 * i] = hex[bytes[i] >> 4];
          encoded[2 * i + 1] = hex[bytes[i] & 15];
        }

      encoded[2 * size] = '\0';
      snprintf(suffix, sizeof(suffix), " %s=%u raw=%s",
               item == BKSEC_BL1_ITEM ? "counter" : "popcount",
               counter, encoded);
    }

  printf("BKSEC %s status=%s permission=%d mask=%d api=%d%s\n",
         name, bksec_status_name(status), (int)result.permission,
         (int)result.mask, (int)result.api_error, suffix);
  return status;
}

int main(int argc, FAR char *argv[])
{
  enum bksec_status_e bl1;
  enum bksec_status_e bl2;

  if (argc != 2 || strcmp(argv[1], "counter") != 0)
    {
      puts("usage: bksec counter");
      return EXIT_FAILURE;
    }

  bl1 = bksec_print("BL1", BKSEC_BL1_ITEM, BKSEC_BL1_SIZE);
  bl2 = bksec_print("BL2", BKSEC_BL2_ITEM, BKSEC_BL2_SIZE);
  return bl1 == BKSEC_OK && bl2 == BKSEC_OK ? EXIT_SUCCESS : EXIT_FAILURE;
}
