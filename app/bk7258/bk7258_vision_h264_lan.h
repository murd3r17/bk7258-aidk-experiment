/* SPDX-License-Identifier: Apache-2.0 */

#ifndef BK7258_VISION_H264_LAN_H
#define BK7258_VISION_H264_LAN_H

#include <stddef.h>
#include <stdint.h>

int bkvision_h264_lan_push(uint32_t host, uint16_t port, uint32_t session,
                           uint32_t sequence, const uint8_t *data,
                           size_t size, uint32_t checksum);

#endif
