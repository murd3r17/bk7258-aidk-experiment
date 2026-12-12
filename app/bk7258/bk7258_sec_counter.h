/* SPDX-License-Identifier: Apache-2.0 */
#ifndef __APP_BK7258_BK7258_SEC_COUNTER_H
#define __APP_BK7258_BK7258_SEC_COUNTER_H

#include <stdint.h>

#define BKSEC_BL1_ITEM 10
#define BKSEC_BL2_ITEM 11
#define BKSEC_BL1_SIZE 4
#define BKSEC_BL2_SIZE 64

enum bksec_status_e
{
  BKSEC_OK,
  BKSEC_PERMISSION_DENIED,
  BKSEC_MASKED,
  BKSEC_LENGTH_ERROR,
  BKSEC_CONTROLLER_FAILURE
};

struct bksec_result_s
{
  int32_t permission;  /* Largest SDK permission encoding, or -1 if unknown */
  int32_t mask;        /* OR of the mask encodings, or -1 if unknown */
  int32_t api_error;   /* Beken status, independent of the diagnostic state */
};

enum bksec_status_e bk7258_otp_counter_read(unsigned int item, uint8_t *data,
                                          uint32_t size,
                                          struct bksec_result_s *result);
#endif
