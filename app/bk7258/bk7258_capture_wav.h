/****************************************************************************
 * app/bk7258/bk7258_capture_wav.h
 *
 * SPDX-License-Identifier: Apache-2.0
 ****************************************************************************/

#ifndef __APP_BK7258_BK7258_CAPTURE_WAV_H
#define __APP_BK7258_BK7258_CAPTURE_WAV_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stddef.h>
#include <stdint.h>

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define BK7258_CAPTURE_WAV_RATE 16000u
#define BK7258_CAPTURE_WAV_MAX_SAMPLES ((UINT32_MAX - 36u) / 2u)

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/* Encode 1 to BK7258_CAPTURE_WAV_MAX_SAMPLES of mono 16-bit PCM at the
 * current file position. Return zero or a negative errno. The caller owns
 * the descriptor, including sync, close, and cleanup of any partial WAV.
 */

int bk7258_capture_wav_write(int fd, const int16_t *samples, size_t count);

#endif /* __APP_BK7258_BK7258_CAPTURE_WAV_H */
