/* SPDX-License-Identifier: Apache-2.0 */
/* Included only in the isolated secure CP SDK OTP driver. */

#include "bk7258_sec_counter.h"

#if !CONFIG_SPE || !CONFIG_AON_ENCP || CONFIG_ATE_TEST
#error "The OTP counter diagnostic requires the AIDK secure CP OTP backend"
#endif

#define BKSEC_INTR_ACCESS_DENIED (1u << 4)
#define BKSEC_INTR_READ_FAULTS 0x6fu

_Static_assert(OTP_BL1_SECURITY_COUNTER == BKSEC_BL1_ITEM, "BL1 OTP item");
_Static_assert(OTP_BL2_SECURITY_COUNTER == BKSEC_BL2_ITEM, "BL2 OTP item");

static enum bksec_status_e otp_counter_status(struct bksec_result_s *result)
{
	uint32_t intr = otp_hal_read_intrpt_status(&s_otp.hal);

	if (intr & BKSEC_INTR_ACCESS_DENIED) {
		result->api_error = BK_ERR_NO_READ_PERMISSION;
		return BKSEC_PERMISSION_DENIED;
	}
	if ((intr & BKSEC_INTR_READ_FAULTS) || otp_hal_read_status(&s_otp.hal)) {
		result->api_error = BK_ERR_OTP_OPERATION_ERROR;
		return BKSEC_CONTROLLER_FAILURE;
	}
	return BKSEC_OK;
}

enum bksec_status_e bk7258_otp_counter_read(unsigned int item, uint8_t *data,
                                          uint32_t size,
                                          struct bksec_result_s *result)
{
	uint8_t raw[BKSEC_BL2_SIZE];
	uint32_t expected;
	uint32_t first;
	uint32_t i;
	bool denied = false;
	enum bksec_status_e status;

	if (!result)
		return BKSEC_LENGTH_ERROR;

	*result = (struct bksec_result_s){ -1, -1, BK_OK };
	switch (item) {
	case BKSEC_BL1_ITEM:
		expected = BKSEC_BL1_SIZE;
		break;
	case BKSEC_BL2_ITEM:
		expected = BKSEC_BL2_SIZE;
		break;
	default:
		result->api_error = BK_ERR_OTP_INDEX_WRONG;
		return BKSEC_LENGTH_ERROR;
	}
	if (!data || size != expected) {
		result->api_error = !data ? BK_ERR_OTP_READ_BUFFER_NULL :
		                          BK_ERR_OTP_ADDR_OUT_OF_RANGE;
		return BKSEC_LENGTH_ERROR;
	}
	if (switch_map(1) != 0) {
		result->api_error = BK_FAIL;
		return BKSEC_CONTROLLER_FAILURE;
	}
	if (otp_active() != 0) {
		result->api_error = BK_ERR_OTP_INIT_FAIL;
		abort_map();
		return BKSEC_CONTROLLER_FAILURE;
	}

	status = otp_counter_status(result);
	if (status != BKSEC_OK)
		goto out;

	if (otp_map[item].allocated_size != expected ||
	    (otp_map[item].offset & 3u) != 0) {
		result->api_error = BK_ERR_OTP_ADDR_OUT_OF_RANGE;
		status = BKSEC_LENGTH_ERROR;
		goto out;
	}
	first = otp_map[item].offset / 4;
	result->permission = 0;
	result->mask = 0;
	for (i = 0; i < size / 4; i++) {
		uint32_t permission = otp_hal_read_otp_permission(&s_otp.hal, first + i);
		uint32_t mask = otp_hal_read_otp_mask(&s_otp.hal, first + i);

		if (permission > (uint32_t)result->permission)
			result->permission = permission;
		result->mask |= mask;
		if (permission != OTP_READ_WRITE && permission != OTP_READ_ONLY)
			denied = true;
	}
	status = otp_counter_status(result);
	if (status != BKSEC_OK) {
		result->permission = -1;
		result->mask = -1;
		goto out;
	}
	if (result->mask != 0 || denied) {
		result->api_error = BK_ERR_NO_READ_PERMISSION;
		status = result->mask != 0 ? BKSEC_MASKED : BKSEC_PERMISSION_DENIED;
		goto out;
	}

	for (i = 0; i < size / 4; i++) {
		uint32_t word = otp_read_otp(first + i);

		status = otp_counter_status(result);
		if (status != BKSEC_OK)
			goto out;

		raw[4 * i] = (uint8_t)word;
		raw[4 * i + 1] = (uint8_t)(word >> 8);
		raw[4 * i + 2] = (uint8_t)(word >> 16);
		raw[4 * i + 3] = (uint8_t)(word >> 24);
	}
out:
	if (finish_map() != 0 && status == BKSEC_OK) {
		result->api_error = BK_ERR_OTP_OPERATION_ERROR;
		return BKSEC_CONTROLLER_FAILURE;
	}
	if (status == BKSEC_OK) {
		for (i = 0; i < size; i++)
			data[i] = raw[i];
	}
	return status;
}
