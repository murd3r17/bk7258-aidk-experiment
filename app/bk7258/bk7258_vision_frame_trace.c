/* SPDX-License-Identifier: Apache-2.0 */

#include <nuttx/config.h>
#include <nuttx/fs/fs.h>
#include <nuttx/kmalloc.h>
#include <nuttx/mutex.h>

#include <errno.h>
#include <fcntl.h>
#include <stddef.h>
#include <string.h>
#include <sys/time.h>

#include "bk7258_vision_frame_trace.h"

#if __BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__
#  error BKVF export requires a little-endian target
#endif

struct bkvision_frame_mark_s
{
  uint64_t ap_worker_us;
  uint32_t sequence;
  uint32_t valid;
};

struct bkvision_frame_header_s
{
  char     magic[4];
  uint16_t version;
  uint16_t record_size;
  uint32_t session;
  uint32_t request;
  uint32_t saved;
  uint32_t elapsed_ms;
  uint32_t marked;
  uint32_t omitted;
};

struct bkvision_frame_trace_s
{
  struct bkvision_frame_header_s header;
  struct bkvision_frame_mark_s   records[BKVISION_FRAME_TRACE_DEPTH];
};

_Static_assert(sizeof(struct bkvision_frame_header_s) == 32 &&
               sizeof(struct bkvision_frame_mark_s) == 16 &&
               offsetof(struct bkvision_frame_trace_s, records) == 32,
               "BKVF version 1 layout");

static mutex_t g_bkvision_frame_trace_lock = NXMUTEX_INITIALIZER;
static FAR struct bkvision_frame_trace_s *g_bkvision_frame_trace;

FAR struct bkvision_frame_trace_s *
bkvision_frame_trace_begin(uint32_t session, uint32_t sequence)
{
  FAR struct bkvision_frame_trace_s *trace = kmm_zalloc(sizeof(*trace));

  if (trace != NULL)
    {
      memcpy(trace->header.magic, "BKVF", 4);
      trace->header.version = 1;
      trace->header.record_size = sizeof(trace->records[0]);
      trace->header.session = session;
      trace->header.request = sequence;
    }

  return trace;
}

void bkvision_frame_trace_add(FAR struct bkvision_frame_trace_s *trace,
                              uint32_t sequence, FAR const struct timeval *stamp)
{
  FAR struct bkvision_frame_mark_s *mark;

  if (trace == NULL || trace->header.marked >= BKVISION_FRAME_TRACE_DEPTH)
    {
      return;
    }

  mark = &trace->records[trace->header.marked++];
  mark->sequence = sequence;
  if (stamp->tv_sec >= 0 && stamp->tv_usec >= 0 && stamp->tv_usec < 1000000 &&
      (uint64_t)stamp->tv_sec <= (UINT64_MAX - stamp->tv_usec) / 1000000)
    {
      mark->ap_worker_us = (uint64_t)stamp->tv_sec * 1000000 + stamp->tv_usec;
      mark->valid = 1;
    }
}

int bkvision_frame_trace_finish(FAR struct bkvision_frame_trace_s *trace,
                                int committed, uint32_t frames,
                                uint32_t elapsed_ms)
{
  FAR struct bkvision_frame_trace_s *old;
  int ret;

  if (trace == NULL)
    {
      return -ENOMEM;
    }

  if (!committed || trace->header.marked > frames)
    {
      kmm_free(trace);
      return committed ? -EINVAL : 0;
    }

  trace->header.saved = frames;
  trace->header.elapsed_ms = elapsed_ms;
  trace->header.omitted = frames - trace->header.marked;
  ret = nxmutex_lock(&g_bkvision_frame_trace_lock);
  if (ret < 0)
    {
      kmm_free(trace);
      return ret;
    }

  old = g_bkvision_frame_trace;
  g_bkvision_frame_trace = trace;
  nxmutex_unlock(&g_bkvision_frame_trace_lock);
  kmm_free(old);
  return 0;
}

int bkvision_frame_trace_copy(uint32_t session, uint32_t sequence,
                              uint32_t offset, FAR void *data,
                              size_t capacity, FAR uint32_t *total)
{
  FAR const struct bkvision_frame_trace_s *trace;
  uint32_t size;
  size_t length;
  int ret;

  if (session == 0 || sequence == 0 || data == NULL || capacity == 0 ||
      total == NULL)
    {
      return -EINVAL;
    }

  ret = nxmutex_lock(&g_bkvision_frame_trace_lock);
  if (ret < 0)
    {
      return ret;
    }

  trace = g_bkvision_frame_trace;
  if (trace == NULL)
    {
      ret = -ENODATA;
    }
  else if (trace->header.session != session || trace->header.request != sequence)
    {
      ret = -ESTALE;
    }
  else
    {
      size = sizeof(trace->header) +
             trace->header.marked * sizeof(trace->records[0]);
      if (offset >= size)
        {
          ret = -ERANGE;
        }
      else
        {
          length = size - offset;
          if (length > capacity)
            {
              length = capacity;
            }

          memcpy(data, (FAR const uint8_t *)trace + offset, length);
          *total = size;
          ret = length;
        }
    }

  nxmutex_unlock(&g_bkvision_frame_trace_lock);
  return ret;
}

static int bkvision_frame_trace_open(FAR struct file *filep)
{
  FAR struct bkvision_frame_trace_s *snap;
  int ret;

  if ((filep->f_oflags & O_ACCMODE) != O_RDONLY)
    {
      return -EACCES;
    }

  snap = kmm_malloc(sizeof(*snap));
  if (snap == NULL)
    {
      return -ENOMEM;
    }

  ret = nxmutex_lock(&g_bkvision_frame_trace_lock);
  if (ret < 0)
    {
      kmm_free(snap);
      return ret;
    }

  if (g_bkvision_frame_trace == NULL)
    {
      nxmutex_unlock(&g_bkvision_frame_trace_lock);
      kmm_free(snap);
      return -ENODATA;
    }

  memcpy(snap, g_bkvision_frame_trace, sizeof(*snap));
  nxmutex_unlock(&g_bkvision_frame_trace_lock);
  filep->f_priv = snap;
  return 0;
}

static int bkvision_frame_trace_close(FAR struct file *filep)
{
  kmm_free(filep->f_priv);
  filep->f_priv = NULL;
  return 0;
}

static ssize_t bkvision_frame_trace_read(FAR struct file *filep,
                                        FAR char *buffer, size_t buflen)
{
  FAR const struct bkvision_frame_trace_s *snap = filep->f_priv;
  size_t end = sizeof(snap->header) +
               snap->header.marked * sizeof(snap->records[0]);
  size_t pos;

  if (filep->f_pos < 0)
    {
      return -EINVAL;
    }

  pos = filep->f_pos;
  if (pos >= end || buflen == 0)
    {
      return 0;
    }

  if (buflen > end - pos)
    {
      buflen = end - pos;
    }

  memcpy(buffer, (FAR const char *)snap + pos, buflen);
  filep->f_pos += buflen;
  return buflen;
}

static const struct file_operations g_bkvision_frame_trace_fops =
{
  .open = bkvision_frame_trace_open,
  .close = bkvision_frame_trace_close,
  .read = bkvision_frame_trace_read
};

int bkvision_frame_trace_register(void)
{
  static bool registered;
  int ret = 0;

  /* Called from the Vision server's serialized initializer. */

  if (!registered)
    {
      ret = register_driver("/dev/bkvision-frame-trace",
                            &g_bkvision_frame_trace_fops, 0400, NULL);
      registered = ret == 0;
    }

  return ret;
}
