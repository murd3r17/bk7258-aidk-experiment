/* SPDX-License-Identifier: Apache-2.0 */

#ifndef BK7258_VISION_H264_RAM_H
#define BK7258_VISION_H264_RAM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct bkvision_h264_headers_s
{
  bool sps;
  bool pps;
  bool started;
};

/* Returns 0 for a discarded buffer, 1 for headers, 2 for a picture buffer. */

int bkvision_h264_select(struct bkvision_h264_headers_s *headers,
                         const uint8_t *data, size_t size);
int bkvision_h264_capture_ram(uint8_t *data, size_t capacity, size_t *used,
                              uint32_t frames);

struct bkvision_rpc_request_s;
struct bkvision_rpc_response_s;
bool bkvision_h264_buffered(void);
void bkvision_h264_expire(void);
void bkvision_h264_request(const struct bkvision_rpc_request_s *request,
                            struct bkvision_rpc_response_s *response);

#endif
