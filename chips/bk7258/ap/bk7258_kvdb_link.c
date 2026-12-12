/* SPDX-License-Identifier: Apache-2.0 */

/* Keep GNU link interception in the chip layer. The storage policy and
 * implementation remain in the application layer.
 */

#include <arch/chip/bk7258_kvdb_backend.h>
#include "internal.h"

int __wrap_kvdb_persist_init(struct kvdb **handle)
{
  return bk7258_kvdb_persist_init(handle);
}

void __wrap_kvdb_persist_uninit(struct kvdb *kvdb)
{
  bk7258_kvdb_persist_uninit(kvdb);
}

ssize_t __wrap_kvdb_persist_get(struct kvdb *kvdb, const char *key,
                               size_t key_len, void *value, size_t capacity)
{
  return bk7258_kvdb_persist_get(kvdb, key, key_len, value, capacity);
}

int __wrap_kvdb_persist_set(struct kvdb *kvdb, const char *key, size_t key_len,
                            const void *value, size_t length, bool force)
{
  return bk7258_kvdb_persist_set(kvdb, key, key_len, value, length, force);
}

int __wrap_kvdb_persist_delete(struct kvdb *kvdb, const char *key,
                               size_t key_len)
{
  return bk7258_kvdb_persist_delete(kvdb, key, key_len);
}

int __wrap_kvdb_persist_list(struct kvdb *kvdb, kvdb_consume consume,
                             void *cookie)
{
  return bk7258_kvdb_persist_list(kvdb, consume, cookie);
}

int __wrap_kvdb_persist_commit(struct kvdb *kvdb)
{
  return bk7258_kvdb_persist_commit(kvdb);
}
