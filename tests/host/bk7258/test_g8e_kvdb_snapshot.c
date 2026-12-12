/* SPDX-License-Identifier: Apache-2.0 */

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <nuttx/mutex.h>
#include <kvdb.h>
#include <unqlite.h>

#include "bk7258_preferences_storage.h"

#define OLD_A "persist.g8e.old-a"
#define OLD_B "persist.g8e.old-b"
#define KEEP "persist.g8e.keep"
#define NEW_KEY "persist.g8e.new-key"
#define EXIT_CUT 77

static const char *const g_deleted[] = {OLD_A, OLD_B};
static const char g_a[] = "original A";
static const char g_b[] = "original B";
static const char g_keep[] = "unchanged preference";
static unsigned int g_operation;
static unsigned int g_cut;
static const char *g_mode;
static bool g_arm;
static bool g_lease = true;

bool bk7258_preferences_storage_legacy_owned(void)
{
  return g_lease;
}

int nxmutex_lock(mutex_t *mutex)
{
  return -pthread_mutex_lock(mutex);
}

int nxmutex_unlock(mutex_t *mutex)
{
  return -pthread_mutex_unlock(mutex);
}

static bool point(const char *event)
{
  if (!g_arm)
    {
      return false;
    }

  g_operation++;
  fprintf(stderr, "%u %s\n", g_operation, event);
  if (g_operation == g_cut && strcmp(g_mode, "before") == 0)
    {
      _exit(EXIT_CUT);
    }

  return g_operation == g_cut;
}

static void finish(bool cut)
{
  if (cut)
    {
      _exit(EXIT_CUT);
    }
}

ssize_t __real_write(int fd, const void *data, size_t count);
ssize_t __wrap_write(int fd, const void *data, size_t count)
{
  bool cut = point("write");
  ssize_t ret;

  if (cut && strcmp(g_mode, "torn") == 0 && count > 1)
    {
      size_t partial = count / 2;
      assert(__real_write(fd, data, partial) == (ssize_t)partial);
      _exit(EXIT_CUT);
    }

  ret = __real_write(fd, data, count);
  finish(cut);
  return ret;
}

int __real_close(int fd);
int __wrap_close(int fd)
{
  bool cut = point("close");
  int ret = __real_close(fd);
  finish(cut);
  return ret;
}

int __real_fsync(int fd);
int __wrap_fsync(int fd)
{
  bool cut = point("fsync");
  int ret = __real_fsync(fd);
  finish(cut);
  return ret;
}

int __real_fdatasync(int fd);
int __wrap_fdatasync(int fd)
{
  bool cut = point("fdatasync");
  int ret = __real_fdatasync(fd);
  finish(cut);
  return ret;
}

off_t __real_lseek(int fd, off_t offset, int whence);
off_t __wrap_lseek(int fd, off_t offset, int whence)
{
  bool cut = point("lseek");
  off_t ret = __real_lseek(fd, offset, whence);
  finish(cut);
  return ret;
}

int __real_rename(const char *from, const char *to);
int __wrap_rename(const char *from, const char *to)
{
  bool cut = point("rename");
  int ret = __real_rename(from, to);
  finish(cut);
  return ret;
}

int __real_unqlite_commit(unqlite *db);
int __wrap_unqlite_commit(unqlite *db)
{
  bool cut = point("unqlite_commit");
  int ret = __real_unqlite_commit(db);
  finish(cut);
  return ret;
}

static void seed(void)
{
  unqlite *db = NULL;

  assert(unqlite_open(&db, CONFIG_KVDB_PERSIST_PATH,
                       UNQLITE_OPEN_READWRITE |
                       UNQLITE_OPEN_OMIT_JOURNALING) == UNQLITE_OK);
  assert(unqlite_kv_store(db, OLD_A, sizeof(OLD_A), g_a, sizeof(g_a)) ==
         UNQLITE_OK);
  assert(unqlite_kv_store(db, OLD_B, sizeof(OLD_B), g_b, sizeof(g_b)) ==
         UNQLITE_OK);
  assert(unqlite_kv_store(db, KEEP, sizeof(KEEP), g_keep, sizeof(g_keep)) ==
         UNQLITE_OK);
  assert(unqlite_commit(db) == UNQLITE_OK);
  assert(unqlite_close(db) == UNQLITE_OK);
}

static char inspect(const char *key, const char *expected)
{
  char value[PROP_VALUE_MAX] = {0};
  int ret = property_get_with_err(key, value);

  if (ret == -ENODATA)
    {
      return '-';
    }

  if (ret < 0 || strcmp(value, expected) != 0)
    {
      return '?';
    }

  return '+';
}

int main(int argc, char **argv)
{
  char a;
  char b;
  char keep;

  assert(argc >= 2);
  if (strcmp(argv[1], "seed") == 0)
    {
      seed();
    }
  else if (strcmp(argv[1], "prime") == 0)
    {
      assert(property_set(NEW_KEY, "value one") == 0);
      assert(property_set(NEW_KEY, "value two") == 0);
      assert(inspect(NEW_KEY, "value two") == '+');
    }
  else if (strcmp(argv[1], "reset") == 0)
    {
      assert(argc == 4);
      g_cut = strtoul(argv[2], NULL, 10);
      g_mode = argv[3];
      g_arm = true;
      assert(bk7258_kvdb_delete_keys(g_deleted, 2) == 0);
      g_arm = false;
    }
  else if (strcmp(argv[1], "no-lease") == 0)
    {
      g_lease = false;
      assert(property_set(NEW_KEY, "must not bootstrap") == -ENOMEDIUM);
    }
  else
    {
      assert(strcmp(argv[1], "read") == 0);
      a = inspect(OLD_A, g_a);
      b = inspect(OLD_B, g_b);
      keep = inspect(KEEP, g_keep);
      printf("%c%c%c\n", a, b, keep);
    }

  return 0;
}
