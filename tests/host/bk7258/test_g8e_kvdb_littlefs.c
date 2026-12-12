/* SPDX-License-Identifier: Apache-2.0 */

/* Bind the production snapshot syscalls to the fixed LittleFS engine.
 * The private NOR model cuts power before/after each erase, program or sync.
 */

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "bk7258_kvdb_snapshot.h"
#include "lfs.h"

#define ERASE_BYTES 4096
#define PROG_BYTES 256
#define BLOCKS 64
#define HANDLES 4
#define EXIT_CUT 77

static lfs_t g_lfs;
static lfs_file_t g_files[HANDLES];
static bool g_open[HANDLES];
static int g_disk;
static unsigned int g_event;
static unsigned int g_cut;
static const char *g_mode;

static bool boundary(const char *operation)
{
  if (g_mode == NULL)
    {
      return false;
    }

  g_event++;
  fprintf(stderr, "%u %s\n", g_event, operation);
  if (g_cut == g_event && strcmp(g_mode, "before") == 0)
    {
      _exit(EXIT_CUT);
    }

  return g_cut == g_event;
}

static void finish(bool cut)
{
  if (cut)
    {
      _exit(EXIT_CUT);
    }
}

static int disk_read(const struct lfs_config *cfg, lfs_block_t block,
                      lfs_off_t pos, void *buffer, lfs_size_t count)
{
  off_t offset = (off_t)block * cfg->block_size + pos;

  return pread(g_disk, buffer, count, offset) == (ssize_t)count ?
         0 : LFS_ERR_IO;
}

static int disk_program(const struct lfs_config *cfg, lfs_block_t block,
                         lfs_off_t pos, const void *buffer, lfs_size_t count)
{
  uint8_t old[ERASE_BYTES];
  const uint8_t *next = buffer;
  off_t offset = (off_t)block * cfg->block_size + pos;
  bool cut = boundary("prog");
  int ret;

  assert(count <= sizeof(old));
  assert(pread(g_disk, old, count, offset) == (ssize_t)count);
  for (lfs_size_t i = 0; i < count; i++)
    {
      assert((old[i] & next[i]) == next[i]);
    }

  if (cut && strcmp(g_mode, "torn") == 0)
    {
      count /= 2;
    }

  ret = pwrite(g_disk, buffer, count, offset) == (ssize_t)count ?
        0 : LFS_ERR_IO;
  finish(cut);
  return ret;
}

static int disk_erase(const struct lfs_config *cfg, lfs_block_t block)
{
  uint8_t erased[ERASE_BYTES];
  bool cut = boundary("erase");
  size_t count = sizeof(erased);
  int ret;

  memset(erased, 0xff, sizeof(erased));
  if (cut && strcmp(g_mode, "torn") == 0)
    {
      count /= 2;
    }

  ret = pwrite(g_disk, erased, count, (off_t)block * cfg->block_size) ==
        (ssize_t)count ? 0 : LFS_ERR_IO;
  finish(cut);
  return ret;
}

static int disk_sync(const struct lfs_config *cfg)
{
  bool cut = boundary("sync");
  int ret = fsync(g_disk);
  (void)cfg;
  finish(cut);
  return ret == 0 ? 0 : LFS_ERR_IO;
}

static struct lfs_config g_config =
{
  .read = disk_read, .prog = disk_program, .erase = disk_erase,
  .sync = disk_sync, .read_size = PROG_BYTES, .prog_size = PROG_BYTES,
  .block_size = ERASE_BYTES, .block_count = BLOCKS, .cache_size = PROG_BYTES,
  .lookahead_size = 16, .block_cycles = 500,
};

static int result(int value)
{
  if (value < 0)
    {
      errno = -value;
      return -1;
    }

  return value;
}

static lfs_file_t *file(int fd)
{
  assert(fd >= 0 && fd < HANDLES && g_open[fd]);
  return &g_files[fd];
}

int g8e_lfs_open(const char *path, int flags, ...)
{
  static const int access[] = {LFS_O_RDONLY, LFS_O_WRONLY, LFS_O_RDWR};
  int mode = access[flags & O_ACCMODE];

  if (flags & O_CREAT) mode |= LFS_O_CREAT;
  if (flags & O_EXCL) mode |= LFS_O_EXCL;
  if (flags & O_TRUNC) mode |= LFS_O_TRUNC;

  for (unsigned int i = 0; i < HANDLES; i++)
    {
      if (!g_open[i])
        {
          int rc = lfs_file_open(&g_lfs, &g_files[i], path, mode);
          if (rc < 0) return result(rc);
          g_open[i] = true;
          return i;
        }
    }

  return result(-EMFILE);
}

int g8e_lfs_close(int fd)
{
  int rc = lfs_file_close(&g_lfs, file(fd));
  g_open[fd] = false;
  return result(rc);
}

int g8e_lfs_fstat(int fd, struct stat *info)
{
  lfs_soff_t size = lfs_file_size(&g_lfs, file(fd));
  if (size < 0) return result(size);
  memset(info, 0, sizeof(*info));
  info->st_mode = S_IFREG | 0600;
  info->st_size = size;
  return 0;
}

ssize_t g8e_lfs_read(int fd, void *data, size_t length)
{
  return result(lfs_file_read(&g_lfs, file(fd), data, length));
}

ssize_t g8e_lfs_write(int fd, const void *data, size_t length)
{
  return result(lfs_file_write(&g_lfs, file(fd), data, length));
}

int g8e_lfs_fsync(int fd)
{
  return result(lfs_file_sync(&g_lfs, file(fd)));
}

int g8e_lfs_unlink(const char *path)
{
  return result(lfs_remove(&g_lfs, path));
}

int g8e_lfs_rename(const char *old, const char *new_path)
{
  return result(lfs_rename(&g_lfs, old, new_path));
}

int bkprov_store_sync_directory(const char *path)
{
  /* Fixed NuttX LittleFS commits synchronously inside lfs_rename. */
  assert(strcmp(path, "kvdb-v1") == 0);
  return 0;
}

static void import_file(const char *target, const char *source)
{
  uint8_t bytes[512];
  ssize_t count;
  int host = open(source, O_RDONLY);
  int fd = g8e_lfs_open(target, O_WRONLY | O_CREAT | O_TRUNC, 0600);
  assert(host >= 0 && fd >= 0);
  while ((count = read(host, bytes, sizeof(bytes))) > 0)
    {
      assert(g8e_lfs_write(fd, bytes, count) == count);
    }

  assert(count == 0 && close(host) == 0);
  assert(g8e_lfs_fsync(fd) == 0 && g8e_lfs_close(fd) == 0);
}

static bool matches(const char *active, const char *source)
{
  uint8_t left[512];
  uint8_t right[512];
  int host = open(source, O_RDONLY);
  int fd = g8e_lfs_open(active, O_RDONLY);
  bool equal = false;

  assert(host >= 0 && fd >= 0);
  for (; ; )
    {
      ssize_t n = read(host, left, sizeof(left));
      ssize_t m = g8e_lfs_read(fd, right, sizeof(right));
      assert(n >= 0 && m >= 0);
      if (n != m || memcmp(left, right, n) != 0) break;
      if (n == 0)
        {
          equal = true;
          break;
        }
    }

  assert(close(host) == 0 && g8e_lfs_close(fd) == 0);
  return equal;
}

int main(int argc, char **argv)
{
  struct bk7258_kvdb_snapshot_s store =
  {
    .directory = "kvdb-v1",
    .legacy = "legacy.db",
  };

  assert(argc >= 5);
  if (strcmp(argv[1], "prime") == 0)
    {
      g_disk = open(argv[2], O_RDWR | O_CREAT | O_EXCL, 0600);
      assert(g_disk >= 0 && ftruncate(g_disk, ERASE_BYTES * BLOCKS) == 0);
      assert(lfs_format(&g_lfs, &g_config) == 0);
      assert(lfs_mount(&g_lfs, &g_config) == 0);
      assert(lfs_mkdir(&g_lfs, store.directory) == 0);
      import_file(store.legacy, argv[3]);
      assert(bk7258_kvdb_snapshot_select(&store) == 0);
      for (unsigned int i = 0; i < 2; i++)
        {
          int rc = bk7258_kvdb_snapshot_stage(&store);
          if (rc != 0)
            {
              fprintf(stderr, "stage=%d path=%s staging=%s\n", rc,
                      store.active, store.staging);
            }

          assert(rc == 0);
          assert(bk7258_kvdb_snapshot_publish(&store) == 0);
        }
    }
  else
    {
      g_disk = open(argv[2], O_RDWR);
      assert(g_disk >= 0 && lfs_mount(&g_lfs, &g_config) == 0);
      assert(bk7258_kvdb_snapshot_select(&store) == 0);
      if (strcmp(argv[1], "update") == 0)
        {
          assert(argc == 7 && store.generation == 2);
          g_cut = strtoul(argv[5], NULL, 10);
          g_mode = argv[6];
          int rc = bk7258_kvdb_snapshot_stage(&store);
          if (rc != 0)
            {
              fprintf(stderr, "stage=%d path=%s staging=%s\n", rc,
                      store.active, store.staging);
            }

          assert(rc == 0);
          import_file(store.staging, argv[4]);
          assert(bk7258_kvdb_snapshot_publish(&store) == 0);
          g_mode = NULL;
        }
      else
        {
          assert(strcmp(argv[1], "read") == 0);
          assert(matches(store.legacy, argv[3]));
          if (matches(store.active, argv[3])) puts("old");
          else if (matches(store.active, argv[4])) puts("new");
          else puts("invalid");
        }
    }

  assert(lfs_unmount(&g_lfs) == 0 && close(g_disk) == 0);
  return 0;
}
