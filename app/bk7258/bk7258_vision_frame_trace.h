/* SPDX-License-Identifier: Apache-2.0 */
#ifndef __BK7258_VISION_FRAME_TRACE_H
#define __BK7258_VISION_FRAME_TRACE_H

#include <stddef.h>
#include <stdint.h>

#define BKVISION_FRAME_TRACE_DEPTH 512u

struct timeval;
struct bkvision_frame_trace_s;

struct bkvision_frame_trace_s *bkvision_frame_trace_begin(uint32_t session,
                                                          uint32_t sequence);
void bkvision_frame_trace_add(struct bkvision_frame_trace_s *trace,
                              uint32_t sequence, const struct timeval *stamp);

/* When committed is true, consume trace and publish the completed session.
 * Otherwise release it. Instrumentation failure is independent of AVI I/O.
 */

int bkvision_frame_trace_finish(struct bkvision_frame_trace_s *trace,
                                int committed, uint32_t frames,
                                uint32_t elapsed_ms);
int bkvision_frame_trace_register(void);

int bkvision_frame_trace_copy(uint32_t session, uint32_t sequence,
                              uint32_t offset, void *data, size_t capacity,
                              uint32_t *total);

#endif
