/* SPDX-License-Identifier: Apache-2.0 */
#include "bk7258_capture_wav_sd.h"
#include "bk7258_media_volume.h"

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

static bool held;
static bool mounted;
static bool partial[4];
static bool complete[4];
static int opened_slot;
static int write_error;
static int release_error;
static int unmount_error;
static int rename_error;
static int mount_error;

static int slot_of(const char *path)
{
  const char *name = strrchr(path, '/');
  int slot;
  assert(name && sscanf(name, "/pcm-%d", &slot) == 1);
  assert(slot >= 0 && slot < 4);
  return slot;
}

int bk7258_media_volume_acquire(enum bk7258_media_volume_owner_e owner)
{
  assert(owner == BK7258_MEDIA_VOLUME_CAPTURE && !held && !mounted);
  held = true;
  return 0;
}

int bk7258_media_volume_release(enum bk7258_media_volume_owner_e owner)
{
  assert(owner == BK7258_MEDIA_VOLUME_CAPTURE && held && !mounted);
  if (release_error)
    {
      return -EBUSY;
    }

  held = false;
  return 0;
}

int __wrap_mount(const char *src, const char *dst, const char *type,
                 unsigned long flags, const void *data)
{
  assert(held && !mounted && !strcmp(src, "/dev/mmcsd0") &&
         !strcmp(dst, "/mnt/sdnand") && !strcmp(type, "vfat") &&
         flags == 0 && data == NULL);
  if (mount_error)
    {
      errno = EBUSY;
      return -1;
    }

  mounted = true;
  return 0;
}

int __wrap_umount(const char *path)
{
  assert(held && mounted && !strcmp(path, "/mnt/sdnand"));
  if (unmount_error)
    {
      errno = EBUSY;
      return -1;
    }

  mounted = false;
  return 0;
}

int __wrap_mkdir(const char *path, mode_t mode)
{
  assert(held && mode == 0777);
  assert(strncmp(path, "/mnt", 4) == 0);
  if (!strcmp(path, "/mnt/sdnand/recordings"))
    {
      assert(mounted);
    }

  errno = EEXIST;
  return -1;
}

int __wrap_stat(const char *path, struct stat *info)
{
  if (strstr(path, ".wav"))
    {
      assert(held && mounted);
      if (!complete[slot_of(path)])
        {
          errno = ENOENT;
          return -1;
        }

      info->st_mode = S_IFREG;
    }
  else
    {
      info->st_mode = S_IFDIR;
    }

  return 0;
}

int __wrap_open(const char *path, int flags, ...)
{
  assert(held && mounted && opened_slot == -1 && strstr(path, ".part"));
  assert(flags == (O_WRONLY | O_CREAT | O_EXCL));
  int slot = slot_of(path);
  if (partial[slot])
    {
      errno = EEXIST;
      return -1;
    }

  opened_slot = slot;
  partial[opened_slot] = true;
  return 10;
}

int bk7258_capture_wav_write(int fd, const int16_t *samples, size_t count)
{
  assert(fd == 10 && opened_slot >= 0 && samples && count == 3200);
  return write_error ? -ENOSPC : 0;
}

int __wrap_fsync(int fd)
{
  assert(fd == 10 && opened_slot >= 0 && !write_error);
  return 0;
}

int __wrap_close(int fd)
{
  assert(fd == 10 && opened_slot >= 0);
  opened_slot = -1;
  return 0;
}

int __wrap_rename(const char *src, const char *dst)
{
  int slot = slot_of(src);
  assert(opened_slot == -1 && held && mounted && slot == slot_of(dst));
  assert(partial[slot] && !complete[slot]);
  if (rename_error)
    {
      errno = EIO;
      return -1;
    }

  partial[slot] = false;
  complete[slot] = true;
  return 0;
}

int __wrap_unlink(const char *path)
{
  int slot = slot_of(path);
  assert(held && mounted && strstr(path, ".part") && partial[slot]);
  partial[slot] = false;
  return 0;
}

int main(void)
{
  int16_t samples[3200] = {0};
  opened_slot = -1;
  complete[0] = true;
  partial[1] = true;

  mount_error = 1;
  assert(bk7258_capture_wav_sd_store(samples, 3200, 0) == -EBUSY);
  assert(!held && !mounted);
  mount_error = 0;

  write_error = 1;
  assert(bk7258_capture_wav_sd_store(samples, 3200, 0) == -ENOSPC);
  assert(!held && !mounted && !partial[2] && !complete[2]);
  write_error = 0;

  rename_error = 1;
  assert(bk7258_capture_wav_sd_store(samples, 3200, 0) == -EIO);
  assert(!held && !mounted && !partial[2] && !complete[2]);
  rename_error = 0;

  unmount_error = 1;
  assert(bk7258_capture_wav_sd_store(samples, 3200, 0) == -EBUSY);
  assert(held && mounted && complete[2] && !partial[2]);
  unmount_error = 0;

  release_error = 1;
  assert(bk7258_capture_wav_sd_store(samples, 3200, 1) == -EBUSY);
  assert(held && !mounted && !complete[3]);
  release_error = 0;

  assert(bk7258_capture_wav_sd_store(samples, 3200, 1) == 0);
  assert(!held && !mounted && complete[0] && partial[1] &&
         complete[2] && complete[3] && !partial[3]);
  puts("BKWAV SD host: PASS (occupied slots, mount/write/rename/cleanup)");
  return 0;
}
