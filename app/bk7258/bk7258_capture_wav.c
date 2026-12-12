/****************************************************************************
 * app/bk7258/bk7258_capture_wav.c
 *
 * SPDX-License-Identifier: Apache-2.0
 ****************************************************************************/

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <string.h>
#include <unistd.h>

#include "bk7258_capture_wav.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define WAV_HEADER_BYTES 44u
#define WAV_SAMPLE_BYTES 2u
#define WAV_BLOCK_SAMPLES 128u

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static void put_le16(uint8_t *bytes, uint16_t value)
{
  bytes[0] = (uint8_t)value;
  bytes[1] = (uint8_t)(value >> 8);
}

static void put_le32(uint8_t *bytes, uint32_t value)
{
  put_le16(bytes, (uint16_t)value);
  put_le16(bytes + 2, (uint16_t)(value >> 16));
}

static int write_all(int fd, const uint8_t *bytes, size_t count)
{
  ssize_t written;

  while (count != 0)
    {
      written = write(fd, bytes, count);
      if (written < 0)
        {
          if (errno == EINTR)
            {
              continue;
            }

          return -errno;
        }

      if (written == 0)
        {
          return -EIO;
        }

      bytes += written;
      count -= written;
    }

  return 0;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int bk7258_capture_wav_write(int fd, const int16_t *samples, size_t count)
{
  uint8_t header[WAV_HEADER_BYTES];
  uint8_t block[WAV_BLOCK_SAMPLES * WAV_SAMPLE_BYTES];
  uint32_t data_bytes;
  size_t block_samples;
  size_t i;
  int ret;

  if (samples == NULL || count == 0 ||
      count > BK7258_CAPTURE_WAV_MAX_SAMPLES)
    {
      return -EINVAL;
    }

  data_bytes = (uint32_t)(count * WAV_SAMPLE_BYTES);
  memcpy(header, "RIFF", 4);
  put_le32(header + 4, WAV_HEADER_BYTES - 8 + data_bytes);
  memcpy(header + 8, "WAVEfmt ", 8);
  put_le32(header + 16, 16); /* PCM format chunk size */
  put_le16(header + 20, 1);  /* PCM */
  put_le16(header + 22, 1);  /* Mono */
  put_le32(header + 24, BK7258_CAPTURE_WAV_RATE);
  put_le32(header + 28, BK7258_CAPTURE_WAV_RATE * WAV_SAMPLE_BYTES);
  put_le16(header + 32, WAV_SAMPLE_BYTES);
  put_le16(header + 34, 16); /* Bits per sample */
  memcpy(header + 36, "data", 4);
  put_le32(header + 40, data_bytes);

  ret = write_all(fd, header, sizeof(header));
  if (ret < 0)
    {
      return ret;
    }

  while (count != 0)
    {
      block_samples = count;
      if (block_samples > WAV_BLOCK_SAMPLES)
        {
          block_samples = WAV_BLOCK_SAMPLES;
        }

      for (i = 0; i < block_samples; i++)
        {
          put_le16(block + i * WAV_SAMPLE_BYTES, (uint16_t)samples[i]);
        }

      ret = write_all(fd, block, block_samples * WAV_SAMPLE_BYTES);
      if (ret < 0)
        {
          return ret;
        }

      samples += block_samples;
      count -= block_samples;
    }

  return 0;
}
