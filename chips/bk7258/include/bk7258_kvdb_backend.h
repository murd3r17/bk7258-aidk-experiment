/* SPDX-License-Identifier: Apache-2.0 */

#ifndef __CHIPS_BK7258_INCLUDE_BK7258_KVDB_BACKEND_H
#define __CHIPS_BK7258_INCLUDE_BK7258_KVDB_BACKEND_H

#include <stdbool.h>
#include <sys/types.h>

struct kvdb;
typedef void (*bk7258_kvdb_consume_t)(const char *key, const void *value,
                                      size_t length, void *cookie);

int bk7258_kvdb_persist_init(struct kvdb **handle);
void bk7258_kvdb_persist_uninit(struct kvdb *kvdb);
ssize_t bk7258_kvdb_persist_get(struct kvdb *kvdb, const char *key,
                               size_t key_len, void *value, size_t capacity);
int bk7258_kvdb_persist_set(struct kvdb *kvdb, const char *key, size_t key_len,
                           const void *value, size_t length, bool force);
int bk7258_kvdb_persist_delete(struct kvdb *kvdb, const char *key,
                              size_t key_len);
int bk7258_kvdb_persist_list(struct kvdb *kvdb, bk7258_kvdb_consume_t consume,
                            void *cookie);
int bk7258_kvdb_persist_commit(struct kvdb *kvdb);

#endif /* __CHIPS_BK7258_INCLUDE_BK7258_KVDB_BACKEND_H */
