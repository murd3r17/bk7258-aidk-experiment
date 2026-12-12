/* SPDX-License-Identifier: Apache-2.0 */

#include <nuttx/config.h>

#include "bk7258_kvdb_snapshot.h"
#include "bk7258_provision_store.h"

#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <nuttx/crc32.h>

#define KVDB_SEAL_MAGIC UINT32_C(0x31444b42) /* BKD1 */
#define KVDB_SEAL_VERSION 1u
#define KVDB_MAX_BYTES (1024u * 1024u)

#if __BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__
#  error BK7258 KVDB snapshot seals use the BK7258 byte order
#endif

struct kvdb_seal_s
{
  uint32_t magic;
  uint32_t version;
  uint64_t generation;
  uint32_t length;
  uint32_t payload_crc;
  uint32_t seal_crc;
  uint32_t reserved;
};

_Static_assert(sizeof(struct kvdb_seal_s) == 32 &&
               offsetof(struct kvdb_seal_s, seal_crc) == 24,
               "KVDB seal format changed");

static int kvdb_path(char path[BK7258_KVDB_PATH_MAX], const char *directory,
                     const char *name)
{
  int count = snprintf(path, BK7258_KVDB_PATH_MAX, "%s/%s", directory, name);
  return count < 0 || count >= BK7258_KVDB_PATH_MAX ? -ENAMETOOLONG : 0;
}

static int kvdb_close(int fd, int status)
{
  if (close(fd) < 0 && status == 0)
    {
      return -errno;
    }

  return status;
}

static int kvdb_write(int fd, const void *data, size_t size)
{
  const uint8_t *bytes = data;

  while (size > 0)
    {
      ssize_t count = write(fd, bytes, size);

      if (count < 0 && errno == EINTR)
        {
          continue;
        }

      if (count <= 0)
        {
          return count < 0 ? -errno : -EIO;
        }

      bytes += count;
      size -= count;
    }

  return 0;
}

static int kvdb_stream(int fd, int target, uint32_t *length, uint32_t *crc)
{
  uint8_t buffer[512];
  struct stat info;
  uint32_t total = 0;
  uint32_t sum = 0;

  if (fstat(fd, &info) < 0)
    {
      return -errno;
    }

  if (!S_ISREG(info.st_mode) || info.st_size < 0)
    {
      return -EBADMSG;
    }

  if (info.st_size > KVDB_MAX_BYTES)
    {
      return -EFBIG;
    }

  for (; ; )
    {
      ssize_t count = read(fd, buffer, sizeof(buffer));

      if (count < 0 && errno == EINTR)
        {
          continue;
        }

      if (count < 0)
        {
          return -errno;
        }

      if (count == 0)
        {
          break;
        }

      if ((size_t)count > KVDB_MAX_BYTES - total)
        {
          return -EFBIG;
        }

      if (target >= 0)
        {
          int ret = kvdb_write(target, buffer, count);

          if (ret < 0)
            {
              return ret;
            }
        }

      sum = crc32part(buffer, count, sum);
      total += count;
    }

  if (total != (uint32_t)info.st_size)
    {
      return -EIO;
    }

  *length = total;
  *crc = sum;
  return 0;
}

static uint32_t kvdb_seal_crc(const struct kvdb_seal_s *seal)
{
  return crc32part((const uint8_t *)seal,
                   offsetof(struct kvdb_seal_s, seal_crc), 0);
}

static int kvdb_slot_paths(const char *root, unsigned int slot,
                            char database[BK7258_KVDB_PATH_MAX],
                            char marker[BK7258_KVDB_PATH_MAX])
{
  int ret = kvdb_path(database, root, slot == 0 ? "state0.db" : "state1.db");
  if (ret < 0)
    {
      return ret;
    }

  return kvdb_path(marker, root, slot == 0 ? "seal0.bin" : "seal1.bin");
}

static int kvdb_read_seal(int fd, struct kvdb_seal_s *seal)
{
  uint8_t *bytes = (uint8_t *)seal;
  struct stat info;
  size_t offset = 0;

  if (fstat(fd, &info) < 0)
    {
      return -errno;
    }

  if (!S_ISREG(info.st_mode) || info.st_size != (off_t)sizeof(*seal))
    {
      return -EBADMSG;
    }

  while (offset < sizeof(*seal))
    {
      ssize_t size = read(fd, bytes + offset, sizeof(*seal) - offset);

      if (size < 0 && errno == EINTR)
        {
          continue;
        }

      if (size <= 0)
        {
          return size < 0 ? -errno : -EBADMSG;
        }

      offset += size;
    }

  return 0;
}

static int kvdb_validate(const char *database, const char *marker,
                          unsigned int slot, uint64_t *generation)
{
  struct kvdb_seal_s seal;
  uint32_t length;
  uint32_t crc;
  int ret;
  int fd = open(marker, O_RDONLY | O_NOFOLLOW);

  if (fd < 0)
    {
      return -errno;
    }

  ret = kvdb_close(fd, kvdb_read_seal(fd, &seal));
  if (ret < 0)
    {
      return ret;
    }

  if (seal.magic != KVDB_SEAL_MAGIC || seal.version != KVDB_SEAL_VERSION ||
      seal.reserved != 0 || seal.generation == 0 ||
      (seal.generation & 1u) != slot ||
      seal.length == 0 || seal.length > KVDB_MAX_BYTES ||
      seal.seal_crc != kvdb_seal_crc(&seal))
    {
      return -EBADMSG;
    }

  fd = open(database, O_RDONLY | O_NOFOLLOW);
  if (fd < 0)
    {
      return errno == ENOENT ? -EBADMSG : -errno;
    }

  ret = kvdb_close(fd, kvdb_stream(fd, -1, &length, &crc));
  if (ret < 0)
    {
      return ret;
    }

  if (length != seal.length || crc != seal.payload_crc)
    {
      return -EBADMSG;
    }

  *generation = seal.generation;
  return 0;
}

int bk7258_kvdb_snapshot_select(struct bk7258_kvdb_snapshot_s *store)
{
  bool damaged = false;
  int ret;

  store->generation = 0;
  store->active[0] = '\0';

  ret = kvdb_path(store->staging, store->directory, "write.pending");
  if (ret < 0)
    {
      return ret;
    }

  for (unsigned int slot = 0; slot < 2; slot++)
    {
      char database[BK7258_KVDB_PATH_MAX];
      char marker[BK7258_KVDB_PATH_MAX];
      uint64_t generation = 0;

      ret = kvdb_slot_paths(store->directory, slot, database, marker);
      if (ret < 0)
        {
          return ret;
        }

      ret = kvdb_validate(database, marker, slot, &generation);
      if (ret == -EBADMSG || ret == -EFBIG)
        {
          damaged = true;
        }
      else if (ret == 0)
        {
          if (generation > store->generation)
            {
              store->generation = generation;
              strcpy(store->active, database);
            }
        }
      else if (ret != -ENOENT)
        {
          return ret;
        }
    }

  if (store->generation == 0)
    {
      if (damaged)
        {
          return -EBADMSG;
        }

      if (strlen(store->legacy) >= sizeof(store->active))
        {
          return -ENAMETOOLONG;
        }

      strcpy(store->active, store->legacy);
    }

  return 0;
}

int bk7258_kvdb_snapshot_stage(struct bk7258_kvdb_snapshot_s *store)
{
  uint32_t length;
  uint32_t crc;
  int ret = 0;
  int source;
  int target;

  if (store->active[0] == '\0' || store->staging[0] == '\0')
    {
      return -EINVAL;
    }

  if (unlink(store->staging) < 0 && errno != ENOENT)
    {
      return -errno;
    }

  source = open(store->active, O_RDONLY | O_NOFOLLOW);
  if (source < 0 && (errno != ENOENT || store->generation != 0))
    {
      return -errno;
    }

  target = open(store->staging, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW,
                0600);
  if (target < 0)
    {
      ret = -errno;
    }
  else
    {
      if (source >= 0)
        {
          ret = kvdb_stream(source, target, &length, &crc);
        }

      ret = kvdb_close(target, ret);
    }

  return source < 0 ? ret : kvdb_close(source, ret);
}

int bk7258_kvdb_snapshot_publish(struct bk7258_kvdb_snapshot_s *store)
{
  struct kvdb_seal_s seal = { .magic = KVDB_SEAL_MAGIC,
                              .version = KVDB_SEAL_VERSION };
  char database[BK7258_KVDB_PATH_MAX];
  char marker[BK7258_KVDB_PATH_MAX];
  char pending[BK7258_KVDB_PATH_MAX];
  int ret;
  int fd;

  if (store->generation == UINT64_MAX)
    {
      return -EOVERFLOW;
    }

  seal.generation = store->generation + 1;
  ret = kvdb_slot_paths(store->directory, seal.generation & 1u, database,
                         marker);
  if (ret < 0)
    {
      return ret;
    }

  ret = kvdb_path(pending, store->directory, "seal.pending");
  if (ret < 0)
    {
      return ret;
    }

  fd = open(store->staging, O_RDWR | O_NOFOLLOW);
  if (fd < 0)
    {
      return -errno;
    }

  ret = kvdb_stream(fd, -1, &seal.length, &seal.payload_crc);
  if (ret == 0 && seal.length == 0)
    {
      ret = -EBADMSG;
    }

  if (ret == 0 && fsync(fd) < 0)
    {
      ret = -errno;
    }

  ret = kvdb_close(fd, ret);
  if (ret < 0)
    {
      return ret;
    }

  /* The current slot is untouched. An old seal on the destination will
   * either fail verification or describe an identical, older payload.
   */

  if (rename(store->staging, database) < 0)
    {
      return -errno;
    }

  ret = bkprov_store_sync_directory(store->directory);
  if (ret < 0)
    {
      return ret == -EINPROGRESS ? -EIO : ret;
    }

  seal.seal_crc = kvdb_seal_crc(&seal);
  if (unlink(pending) < 0 && errno != ENOENT)
    {
      return -errno;
    }

  fd = open(pending, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);
  if (fd < 0)
    {
      return -errno;
    }

  ret = kvdb_write(fd, &seal, sizeof(seal));
  if (ret == 0 && fsync(fd) < 0)
    {
      ret = -errno;
    }

  ret = kvdb_close(fd, ret);
  if (ret < 0)
    {
      return ret;
    }

  /* Only this rename makes the new generation visible to recovery. */

  if (rename(pending, marker) < 0)
    {
      return -EINPROGRESS;
    }

  ret = bkprov_store_sync_directory(store->directory);
  if (ret < 0)
    {
      return -EINPROGRESS;
    }

  store->generation = seal.generation;
  strcpy(store->active, database);
  return 0;
}
