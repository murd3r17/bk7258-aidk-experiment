/* SPDX-License-Identifier: Apache-2.0 */

#include <nuttx/config.h>

#include "bk7258_enomem_heap.h"
#include "bk7258_kvdb_snapshot.h"
#include "bk7258_preferences_storage.h"
#include "bk7258_provision_store.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unqlite.h>

#include <nuttx/mutex.h>

#include <arch/chip/bk7258_kvdb_backend.h>
#include "internal.h"

#ifndef BK7258_KVDB_CP_ROOT
#  define BK7258_KVDB_CP_ROOT "/cpdata"
#endif

#define KVDB_PARENT BK7258_KVDB_CP_ROOT "/shaniu"
#define KVDB_ROOT KVDB_PARENT "/kvdb-v1"

struct kvdb
{
  struct bk7258_kvdb_snapshot_s store;
  unqlite *reader;
};

struct kvdb_listing_s
{
  unqlite_kv_cursor *cursor;
  kvdb_consume consume;
  void *cookie;
  const char *key;
  int error;
};

static mutex_t g_kvdb_lock = NXMUTEX_INITIALIZER;

static int kvdb_status(int ret)
{
  switch (ret)
    {
      case UNQLITE_OK: return 0;
      case UNQLITE_NOTFOUND: return -ENODATA;
      case UNQLITE_NOMEM:
        bk7258_enomem_note("preferences.unqlite", ret, 0);
        return -ENOMEM;
      case UNQLITE_BUSY:
      case UNQLITE_LOCKED:
      case UNQLITE_LOCKERR: return -EBUSY;
      case UNQLITE_CORRUPT: return -EBADMSG;
      case UNQLITE_READ_ONLY: return -EROFS;
      default: return -EIO;
    }
}

static int kvdb_open_reader(struct kvdb *kvdb)
{
  struct stat info;
  int ret;

  if (kvdb->reader != NULL)
    {
      return 0;
    }

  if (stat(kvdb->store.active, &info) < 0)
    {
      return errno == ENOENT && kvdb->store.generation == 0 ?
             -ENODATA : -errno;
    }

  ret = unqlite_open(&kvdb->reader, kvdb->store.active, UNQLITE_OPEN_READONLY);
  return kvdb_status(ret);
}

static int kvdb_close_reader(struct kvdb *kvdb)
{
  int ret = 0;

  if (kvdb->reader != NULL)
    {
      ret = kvdb_status(unqlite_close(kvdb->reader));
      kvdb->reader = NULL;
    }

  return ret;
}

int bk7258_kvdb_persist_init(struct kvdb **handle)
{
  struct kvdb *kvdb;
  int ret;

  *handle = NULL;
  ret = nxmutex_lock(&g_kvdb_lock);
  if (ret < 0)
    {
      return ret;
    }

  kvdb = calloc(1, sizeof(*kvdb));
  if (kvdb == NULL)
    {
      bk7258_enomem_note("preferences.kvdb-handle", -ENOMEM, sizeof(*kvdb));
      ret = -ENOMEM;
    }
  else
    {
      kvdb->store.directory = KVDB_ROOT;
      kvdb->store.legacy = CONFIG_KVDB_PERSIST_PATH;

      ret = bkprov_store_check_filesystem(BK7258_KVDB_CP_ROOT);
      if (ret == 0)
        {
          ret = bk7258_kvdb_snapshot_select(&kvdb->store);
        }

      /* Access the removable legacy file only inside the calling task's
       * existing media lease and read-only mount.
       */

      if (ret == 0 && kvdb->store.generation == 0 &&
          !bk7258_preferences_storage_legacy_owned())
        {
          ret = -ENOMEDIUM;
        }
    }

  if (ret < 0)
    {
      free(kvdb);
      nxmutex_unlock(&g_kvdb_lock);
    }
  else
    {
      *handle = kvdb;
    }

  return ret;
}

void bk7258_kvdb_persist_uninit(struct kvdb *kvdb)
{
  if (kvdb != NULL)
    {
      (void)kvdb_close_reader(kvdb);
      free(kvdb);
      nxmutex_unlock(&g_kvdb_lock);
    }
}

ssize_t bk7258_kvdb_persist_get(struct kvdb *kvdb, const char *key,
                                size_t key_len, void *value, size_t capacity)
{
  unqlite_int64 length = capacity;
  int ret = kvdb_open_reader(kvdb);

  if (ret == 0)
    {
      ret = kvdb_status(unqlite_kv_fetch(kvdb->reader, key, key_len, value,
                                         &length));
    }

  if (ret < 0)
    {
      return ret;
    }

  return length > 0 ? length : -EINVAL;
}

static int kvdb_create_directory(const char *path, const char *parent)
{
  struct stat info;

  if (mkdir(path, 0700) == 0)
    {
      return bkprov_store_sync_directory(parent);
    }

  if (errno != EEXIST)
    {
      return -errno;
    }

  if (lstat(path, &info) < 0)
    {
      return -errno;
    }

  return S_ISDIR(info.st_mode) ? 0 : -ENOTDIR;
}

static int kvdb_begin_update(struct kvdb *kvdb, unqlite **stage)
{
  int ret = kvdb_close_reader(kvdb);

  if (ret == 0)
    {
      ret = kvdb_create_directory(KVDB_PARENT, BK7258_KVDB_CP_ROOT);
    }

  if (ret == 0)
    {
      ret = kvdb_create_directory(KVDB_ROOT, KVDB_PARENT);
    }

  if (ret == 0)
    {
      ret = bk7258_kvdb_snapshot_stage(&kvdb->store);
    }

  if (ret == 0)
    {
      /* In-place pager writes are restricted to the private staging copy. */

      ret = kvdb_status(unqlite_open(stage, kvdb->store.staging,
                       UNQLITE_OPEN_CREATE | UNQLITE_OPEN_OMIT_JOURNALING));
    }

  return ret;
}

static int kvdb_end_update(struct kvdb *kvdb, unqlite *stage, int status)
{
  int close_ret;

  if (status == 0)
    {
      status = kvdb_status(unqlite_commit(stage));
    }

  if (status < 0)
    {
      (void)unqlite_config(stage, UNQLITE_CONFIG_DISABLE_AUTO_COMMIT);
    }

  close_ret = kvdb_status(unqlite_close(stage));
  if (status < 0)
    {
      return status;
    }

  if (close_ret < 0)
    {
      return close_ret;
    }

  return bk7258_kvdb_snapshot_publish(&kvdb->store);
}

int bk7258_kvdb_persist_set(struct kvdb *kvdb, const char *key, size_t key_len,
                            const void *value, size_t length, bool force)
{
  unqlite *stage = NULL;
  int ret = kvdb_begin_update(kvdb, &stage);

  (void)force;

  if (ret < 0)
    {
      return ret;
    }

  ret = kvdb_status(unqlite_kv_store(stage, key, key_len, value, length));
  return kvdb_end_update(kvdb, stage, ret);
}

int bk7258_kvdb_persist_delete(struct kvdb *kvdb, const char *key,
                               size_t key_len)
{
  unqlite *stage = NULL;
  int ret = kvdb_begin_update(kvdb, &stage);

  if (ret < 0)
    {
      return ret;
    }

  ret = kvdb_status(unqlite_kv_delete(stage, key, key_len));
  return kvdb_end_update(kvdb, stage, ret);
}

int bk7258_kvdb_delete_keys(const char *const *keys, size_t count)
{
  struct kvdb *kvdb;
  unqlite *stage = NULL;
  bool changed = false;
  int ret = bk7258_kvdb_persist_init(&kvdb);

  if (ret < 0)
    {
      return ret;
    }

  ret = kvdb_begin_update(kvdb, &stage);
  if (ret == 0)
    {
      for (size_t i = 0; i < count; i++)
        {
          int deleted = unqlite_kv_delete(stage, keys[i], strlen(keys[i]) + 1);

          if (deleted == UNQLITE_OK)
            {
              changed = true;
            }
          else if (deleted != UNQLITE_NOTFOUND)
            {
              ret = kvdb_status(deleted);
              break;
            }
        }

      if (ret == 0 && !changed)
        {
          (void)unqlite_config(stage, UNQLITE_CONFIG_DISABLE_AUTO_COMMIT);
          ret = kvdb_status(unqlite_close(stage));
        }
      else
        {
          ret = kvdb_end_update(kvdb, stage, ret);
        }
    }

  bk7258_kvdb_persist_uninit(kvdb);
  return ret;
}

static int kvdb_list_data(const void *value, unsigned int len, void *arg)
{
  struct kvdb_listing_s *listing = arg;

  listing->consume(listing->key, value, len, listing->cookie);
  return 0;
}

static int kvdb_list_key(const void *key, unsigned int len, void *arg)
{
  struct kvdb_listing_s *listing = arg;

  if (len == 0 || ((const char *)key)[len - 1] != '\0')
    {
      listing->error = -EBADMSG;
    }
  else
    {
      listing->key = key;
      listing->error = kvdb_status(unqlite_kv_cursor_data_callback(
                                     listing->cursor, kvdb_list_data,
                                     listing));
    }

  return listing->error < 0 ? UNQLITE_ABORT : UNQLITE_OK;
}

int bk7258_kvdb_persist_list(struct kvdb *kvdb, kvdb_consume consume,
                              void *cookie)
{
  struct kvdb_listing_s listing = { .consume = consume, .cookie = cookie };
  int ret = kvdb_open_reader(kvdb);
  int cursor_ret;

  if (ret == -ENODATA)
    {
      return 0;
    }

  if (ret < 0)
    {
      return ret;
    }

  ret = kvdb_status(unqlite_kv_cursor_init(kvdb->reader, &listing.cursor));
  if (ret < 0)
    {
      return ret;
    }

  cursor_ret = unqlite_kv_cursor_first_entry(listing.cursor);
  while (cursor_ret == UNQLITE_OK &&
         unqlite_kv_cursor_valid_entry(listing.cursor))
    {
      cursor_ret = unqlite_kv_cursor_key_callback(listing.cursor,
                                                  kvdb_list_key, &listing);
      if (cursor_ret != UNQLITE_OK || listing.error < 0)
        {
          break;
        }

      cursor_ret = unqlite_kv_cursor_next_entry(listing.cursor);
    }

  ret = listing.error < 0 ? listing.error :
        cursor_ret == UNQLITE_DONE ? 0 : kvdb_status(cursor_ret);
  cursor_ret = unqlite_kv_cursor_release(kvdb->reader, listing.cursor);
  return ret < 0 ? ret : kvdb_status(cursor_ret);
}

int bk7258_kvdb_persist_commit(struct kvdb *kvdb)
{
  /* Each successful mutating API has already published a full snapshot. */

  (void)kvdb;
  return 0;
}

#define CHECK_BACKEND(name) \
  _Static_assert(__builtin_types_compatible_p(__typeof__(kvdb_persist_##name), \
                 __typeof__(bk7258_kvdb_persist_##name)), "KVDB ABI changed")

CHECK_BACKEND(init);
CHECK_BACKEND(uninit);
CHECK_BACKEND(get);
CHECK_BACKEND(set);
CHECK_BACKEND(delete);
CHECK_BACKEND(list);
CHECK_BACKEND(commit);
