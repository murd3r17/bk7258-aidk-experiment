/* SPDX-License-Identifier: Apache-2.0 */

#ifndef __APP_BK7258_KVDB_SNAPSHOT_H
#define __APP_BK7258_KVDB_SNAPSHOT_H

#include <stdint.h>

#define BK7258_KVDB_PATH_MAX 192

/* The caller serializes selection, staging and publication. The writable
 * root is an admitted LittleFS directory. Legacy is a read-only source.
 */

struct bk7258_kvdb_snapshot_s
{
  const char *directory;
  const char *legacy;
  char active[BK7258_KVDB_PATH_MAX];
  char staging[BK7258_KVDB_PATH_MAX];
  uint64_t generation;
};

int bk7258_kvdb_snapshot_select(struct bk7258_kvdb_snapshot_s *store);
int bk7258_kvdb_snapshot_stage(struct bk7258_kvdb_snapshot_s *store);
int bk7258_kvdb_snapshot_publish(struct bk7258_kvdb_snapshot_s *store);

#endif
