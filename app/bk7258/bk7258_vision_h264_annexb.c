/* SPDX-License-Identifier: Apache-2.0 */

#include "bk7258_vision_h264_ram.h"

#include <errno.h>

static size_t start_code(const uint8_t *p, size_t size)
{
  if (size < 3 || p[0] != 0 || p[1] != 0)
    {
      return 0;
    }

  if (p[2] == 1)
    {
      return 3;
    }

  return size >= 4 && p[2] == 0 && p[3] == 1 ? 4 : 0;
}

int bkvision_h264_select(struct bkvision_h264_headers_s *headers,
                         const uint8_t *data, size_t size)
{
  struct bkvision_h264_headers_s next = *headers;
  bool picture = false;
  bool parameters = false;
  size_t offset = 0;

  if (size == 0)
    {
      return -EBADMSG;
    }

  while (offset < size)
    {
      size_t prefix = start_code(data + offset, size - offset);
      unsigned int type;

      if (prefix == 0 || size - offset <= prefix)
        {
          return -EBADMSG;
        }

      offset += prefix;
      type = data[offset] & 31u;
      if ((data[offset] & 0x80u) != 0 || type == 0 || type > 23)
        {
          return -EBADMSG;
        }

      if (type == 7)
        {
          next.sps = true;
          parameters = true;
        }
      else if (type == 8 && next.sps)
        {
          next.pps = true;
          parameters = true;
        }
      else if (type >= 1 && type <= 5)
        {
          if (!next.started && (type != 5 || !next.pps))
            {
              return 0;
            }

          next.started = true;
          picture = true;
        }

      /* The hardware hands off whole buffers.  Keep their original byte
       * boundaries and leave RBSP and complete picture validation to the
       * strict host decoder.
       */

      do
        {
          offset++;
        }
      while (offset < size && start_code(data + offset, size - offset) == 0);
    }

  if (!picture && !next.started && !parameters)
    {
      return 0;
    }

  *headers = next;
  return picture ? 2 : 1;
}
