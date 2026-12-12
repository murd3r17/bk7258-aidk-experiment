/* SPDX-License-Identifier: Apache-2.0 */

#ifndef BK7258_VISION_AV_H
#define BK7258_VISION_AV_H

#include <stdbool.h>
#include <stdint.h>

struct bkvision_av_s;

/* The product task is the only caller of this admission/restore step. */
bool bkvision_av_owner_step(bool allowed, bool wake_started,
                            int (*pause_wake)(void), int (*resume_wake)(void));

int bkvision_av_start(struct bkvision_av_s **session, uint32_t duration_ms);
/* Stop and join the audio reader before touching its result or releasing
 * storage. The primary video error always takes precedence over audio.
 */
int bkvision_av_stop(struct bkvision_av_s *session, int primary,
                     uint32_t video_elapsed_ms);
int bkvision_av_save(struct bkvision_av_s *session, const char *path,
                     bool *created, uint32_t *samples);
bool bkvision_av_busy(void);
bool bkvision_av_canceled(void);
void bkvision_av_free(struct bkvision_av_s *session);

#endif
