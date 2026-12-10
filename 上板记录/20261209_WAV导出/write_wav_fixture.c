/* SPDX-License-Identifier: Apache-2.0 */
#include "bk7258_capture_wav.h"

#include <fcntl.h>
#include <stdint.h>
#include <unistd.h>

int main(int argc, char **argv)
{
  int16_t samples[3200];

  if (argc != 2)
    {
      return 2;
    }

  for (unsigned int i = 0; i < 3200; i++)
    {
      samples[i] = i >= 1600 ? (i % 32 < 16 ? 12000 : -12000) : 0;
    }

  int fd = open(argv[1], O_WRONLY | O_CREAT | O_EXCL, 0600);
  if (fd < 0)
    {
      return 3;
    }

  int result = bk7258_capture_wav_write(fd, samples, 3200);
  int closed = close(fd);
  return result != 0 || closed != 0;
}
