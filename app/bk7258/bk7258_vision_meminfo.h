/* SPDX-License-Identifier: Apache-2.0 */

#ifndef __APP_BK7258_BKVISION_MEMINFO_H
#define __APP_BK7258_BKVISION_MEMINFO_H

#include "bk7258_vision_protocol.h"

void bkvision_meminfo_reply(const struct bkvision_rpc_request_s *request,
                            struct bkvision_rpc_response_s *response);
int bkvision_meminfo_main(void);

#endif
