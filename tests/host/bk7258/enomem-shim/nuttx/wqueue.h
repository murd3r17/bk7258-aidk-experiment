/* SPDX-License-Identifier: Apache-2.0 */

#include <time.h>
struct work_s { int backing; };
#define HPWORK 0
int work_queue(int qid, struct work_s *work, void (*worker)(void *),
               void *arg, clock_t delay);
