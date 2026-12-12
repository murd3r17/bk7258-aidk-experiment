/* SPDX-License-Identifier: Apache-2.0 */
/* Host V4L2, microphone and FAT boundaries for the D recording service. */

#include <assert.h>
#include <limits.h>
#include <sched.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <sys/time.h>
#include <syslog.h>
#include <arch/chip/bk7258_ota_rpmsg.h>
#include <nuttx/mutex.h>
#include <nuttx/rpmsg/rpmsg.h>
int nxmutex_trylock(mutex_t *mutex);

int rpmsg_trysend(struct rpmsg_endpoint *ept, const void *data, int len);
int task_create(const char *, int, int, int (*)(int, char **), char *const *);

#include "bk7258_vision_service.c"
#include "voice/audio_capture.h"

#define VIDEO_FD 91
#define PER_FRAME_SAMPLES 1600u
#define FRAME_MS 100u
#define SESSION 0xaabb00ccu
#define BUFFERS CONFIG_BK7258_VISION_RECORD_BUFFERS

static const char *g_folder;
static uint8_t g_jpeg[4096];
static size_t g_length;
static uint8_t g_video[BUFFERS][CONFIG_BK7258_VISION_JPEG_BUFFER_BYTES];
static uint8_t g_buffer_state[BUFFERS];
static unsigned int g_frame;
static unsigned int g_allocations;
static unsigned int g_unlinks;
static unsigned int g_pause;
static unsigned int g_resume;
static unsigned int g_times_mounted;
static unsigned int g_lease_calls;
static unsigned int g_mkdir_calls;
static unsigned int g_open_calls;
static unsigned int g_audio_open_calls;
static unsigned int g_pair_queries;
static uint32_t g_pair_state = BK7258_OTA_PAIR_CONFIRMED;
static int g_pair_error;
static int g_avi = -1, g_wav = -1;
static bool g_camera_open;
static bool g_streaming;
static bool g_leased;
static bool g_mounted;
static bool g_fail_unmount;
static bool g_fail_wav_sync;
static bool g_fail_avi_write;
static atomic_uint g_clock;
static atomic_uint g_audio_limit;
static atomic_uint g_audio_settled;
static unsigned int g_audio_read;
static bool g_audio_open;
static bool g_audio_started;
static char g_video_path[PATH_MAX];
static char g_audio_path[PATH_MAX];

int __real_open(const char *, int, ...);
int __real_close(int);
int __real_fsync(int);
int __real_unlink(const char *);
ssize_t __real_write(int, const void *, size_t);
int __real_pthread_attr_setstacksize(pthread_attr_t *, size_t);

static void file_path(char path[PATH_MAX], const char *path_on_board)
{
  const char *prefix = BKVISION_RECORD_ROOT "/";
  assert(strncmp(path_on_board, prefix, strlen(prefix)) == 0);
  assert(strchr(path_on_board + strlen(prefix), '/') == NULL);
  int n = snprintf(path, PATH_MAX, "%s/%s", g_folder, path_on_board + strlen(prefix));
  assert(n > 0 && n < PATH_MAX);
}

int __wrap_open(const char *path, int flags, ...)
{
  g_open_calls++;
  if (strcmp(path, CONFIG_BK7258_VISION_DEVPATH) == 0)
    {
      assert(g_leased && g_mounted && !g_camera_open);
      g_camera_open = true;
      g_frame = 0;
      memset(g_buffer_state, 0, sizeof(g_buffer_state));
      return VIDEO_FD;
    }

  assert(g_leased && g_mounted && (flags & O_EXCL) && (flags & O_CREAT));
  bool wav = strstr(path, ".wav") != NULL;
  char *host = wav ? g_audio_path : g_video_path;
  file_path(host, path);
  int fd = __real_open(host, flags, 0600);
  if (fd >= 0)
    {
      *(wav ? &g_wav : &g_avi) = fd;
    }

  return fd;
}

int __wrap_close(int fd)
{
  if (fd == VIDEO_FD)
    {
      assert(g_camera_open && !g_streaming);
      g_camera_open = false;
      return 0;
    }

  assert(g_mounted);
  if (fd == g_avi) g_avi = -1;
  else if (fd == g_wav) g_wav = -1;
  else assert(false);
  return __real_close(fd);
}

ssize_t __wrap_write(int fd, const void *buffer, size_t length)
{
  assert(g_mounted && (fd == g_avi || fd == g_wav));
  if (fd == g_avi && g_fail_avi_write && g_frame > 0)
    {
      errno = ENOSPC;
      return -1;
    }

  /* Force the real writers to finish partial writes on both descriptors. */
  return __real_write(fd, buffer, length > 113 ? 113 : length);
}

int __wrap_fsync(int fd)
{
  assert(g_mounted && (fd == g_avi || fd == g_wav));
  if (fd == g_wav && g_fail_wav_sync)
    {
      errno = EIO;
      return -1;
    }

  return __real_fsync(fd);
}

int __wrap_unlink(const char *path)
{
  char host[PATH_MAX];
  assert(g_mounted && g_leased && g_avi == -1 && g_wav == -1);
  file_path(host, path);
  g_unlinks++;
  return __real_unlink(host);
}

int __wrap_mkdir(const char *path, mode_t mode)
{
  g_mkdir_calls++;
  (void)mode;
  assert(strcmp(path, "/mnt") == 0 || strcmp(path, BKVISION_MOUNTPOINT) == 0 ||
         strcmp(path, BKVISION_RECORD_ROOT) == 0);
  assert(g_leased);
  return 0;
}

int __wrap_mount(const char *source, const char *dest, const char *kind,
                 unsigned long flags, const void *options)
{
  assert(g_leased && !g_mounted && options == NULL && flags == 0);
  assert(strcmp(source, "/dev/mmcsd0") == 0);
  assert(strcmp(dest, BKVISION_MOUNTPOINT) == 0 && strcmp(kind, "vfat") == 0);
  g_mounted = true;
  g_times_mounted++;
  return 0;
}

int __wrap_umount(const char *path)
{
  assert(strcmp(path, BKVISION_MOUNTPOINT) == 0 && g_leased && g_mounted);
  assert(!g_audio_open && !g_camera_open && g_avi == -1 && g_wav == -1);
  if (g_fail_unmount)
    {
      errno = EBUSY;
      return -1;
    }

  g_mounted = false;
  return 0;
}

int bk7258_ota_rpmsg_pair_status(struct bk7258_ota_pair_snapshot_s *pair,
                                uint32_t timeout_ms)
{
  assert(timeout_ms > 0 && !g_leased && !g_mounted);
  g_pair_queries++;
  pair->state = g_pair_state;
  return g_pair_error;
}

int bk7258_usbmode_blockdev_acquire(void)
{
  g_lease_calls++;
  assert(!g_mounted && !g_leased);
  g_leased = true;
  return 0;
}

int bk7258_usbmode_blockdev_release(void)
{
  assert(!g_mounted && g_leased);
  g_leased = false;
  return 0;
}

void *__wrap_mmap(void *address, size_t length, int prot, int flags,
                  int fd, off_t offset)
{
  (void)address;
  (void)prot;
  (void)flags;
  assert(fd == VIDEO_FD && length == sizeof(g_video[0]));
  assert((size_t)offset < BUFFERS && g_buffer_state[offset] == 0);
  g_buffer_state[offset] = 1;
  return g_video[offset];
}

int __wrap_munmap(void *mapping, size_t length)
{
  assert(!g_streaming && length == sizeof(g_video[0]));
  for (unsigned int i = 0; i < BUFFERS; i++)
    {
      if (mapping == g_video[i])
        {
          assert(g_buffer_state[i] != 0);
          g_buffer_state[i] = 0;
          return 0;
        }
    }

  assert(false);
  return -1;
}

int __wrap_ioctl(int fd, int request, ...)
{
  va_list args;
  va_start(args, request);
  void *pointer = (void *)(uintptr_t)va_arg(args, unsigned long);
  va_end(args);
  assert(fd == VIDEO_FD && g_camera_open);
  struct v4l2_format *format = pointer;
  struct v4l2_streamparm *parm = pointer;
  struct v4l2_buffer *buf = pointer;
  switch (request)
    {
      case VIDIOC_S_FMT:
      case VIDIOC_S_PARM:
        break;
      case VIDIOC_G_FMT:
        format->fmt.pix.width = CONFIG_BK7258_VISION_WIDTH;
        format->fmt.pix.height = CONFIG_BK7258_VISION_HEIGHT;
        format->fmt.pix.sizeimage = sizeof(g_video[0]);
        format->fmt.pix.pixelformat = V4L2_PIX_FMT_JPEG;
        break;
      case VIDIOC_G_PARM:
        parm->parm.capture.capability = V4L2_CAP_TIMEPERFRAME;
        parm->parm.capture.timeperframe.numerator = 1;
        parm->parm.capture.timeperframe.denominator = CONFIG_BK7258_VISION_FPS;
        break;
      case VIDIOC_REQBUFS:
        assert(((struct v4l2_requestbuffers *)pointer)->count == BUFFERS);
        break;
      case VIDIOC_QUERYBUF:
        assert(buf->index < BUFFERS);
        buf->length = sizeof(g_video[0]);
        buf->m.offset = buf->index;
        break;
      case VIDIOC_QBUF:
        assert(buf->index < BUFFERS && g_buffer_state[buf->index] == 1);
        g_buffer_state[buf->index] = 2;
        break;
      case VIDIOC_STREAMON:
        assert(!g_streaming && g_audio_started);
        g_streaming = true;
        break;
      case VIDIOC_STREAMOFF:
        assert(g_streaming);
        g_streaming = false;
        break;
      case VIDIOC_DQBUF:
        assert(g_streaming);
        buf->index = g_frame % BUFFERS;
        assert(g_buffer_state[buf->index] == 2);
        g_buffer_state[buf->index] = 1;
        memcpy(g_video[buf->index], g_jpeg, g_length);
        buf->bytesused = g_length;
        buf->sequence = 100 + g_frame++;
        buf->timestamp.tv_sec = 1 + g_frame / 10;
        buf->timestamp.tv_usec = (g_frame % 10) * 100000u;
        unsigned int limit = atomic_fetch_add(&g_audio_limit, PER_FRAME_SAMPLES);
        while (atomic_load(&g_audio_settled) < limit + PER_FRAME_SAMPLES) sched_yield();
        atomic_fetch_add(&g_clock, FRAME_MS);
        break;
      default:
        assert(false);
    }

  return 0;
}

static int pause_wake(void)
{
  g_pause++;
  return 0;
}

static int resume_wake(void)
{
  g_resume++;
  return 0;
}

clock_t clock_systime_ticks(void)
{
  return atomic_load(&g_clock);
}

int nxsig_usleep(uint32_t usec)
{
  bkvision_av_owner_step(true, true, pause_wake, resume_wake);
  atomic_fetch_add(&g_clock, usec / 1000);
  /* Hand execution to the real PCM reader thread. */
  const struct timespec delay = { .tv_nsec = 1000000 };
  nanosleep(&delay, NULL);
  return 0;
}

int __wrap_pthread_attr_setstacksize(pthread_attr_t *attr, size_t size)
{
  assert(size == 4096);
  /* NuttX's stack setting is valid on the board; ASan/libpthread need more. */
  return __real_pthread_attr_setstacksize(attr, 1024 * 1024);
}

audio_capture_t *audio_capture_open_local(const char *device, unsigned int rate,
                                          unsigned int channels,
                                          unsigned int bits)
{
  assert(device == NULL && rate == 16000 && channels == 1 && bits == 16);
  assert(!g_audio_open);
  g_audio_open_calls++;
  g_audio_open = true;
  g_audio_read = 0;
  return (audio_capture_t *)&g_audio_open;
}

int audio_capture_start(audio_capture_t *cap)
{
  assert(cap == (audio_capture_t *)&g_audio_open && !g_audio_started);
  g_audio_started = true;
  return 0;
}

int audio_capture_read_local(audio_capture_t *cap, void *buffer, size_t bytes,
                             uint64_t *first)
{
  assert(cap == (audio_capture_t *)&g_audio_open && g_audio_started);
  unsigned int count = bytes / sizeof(int16_t);
  atomic_store(&g_audio_settled, g_audio_read);
  if (g_audio_read + count > atomic_load(&g_audio_limit))
    {
      sched_yield();
      return -EAGAIN;
    }

  *first = 90000u + g_audio_read;
  for (unsigned int i = 0; i < count; i++)
    {
      ((int16_t *)buffer)[i] = (int)((g_audio_read + i) % 320) - 160;
    }

  g_audio_read += count;
  return bytes;
}

int audio_capture_close(audio_capture_t *cap)
{
  assert(cap == (audio_capture_t *)&g_audio_open && g_audio_started);
  g_audio_open = g_audio_started = false;
  return 0;
}

int audio_capture_cleanup(unsigned int timeout)
{
  (void)timeout;
  assert(false && "this fixture has no retained recorder handles");
  return -EIO;
}

int nxmutex_lock(mutex_t *lock) { return -pthread_mutex_lock(lock); }
int nxmutex_trylock(mutex_t *lock) { return -pthread_mutex_trylock(lock); }
int nxmutex_unlock(mutex_t *lock) { return -pthread_mutex_unlock(lock); }

void *kmm_malloc(size_t size)
{
  void *p = malloc(size);
  if (p != NULL) g_allocations++;
  return p;
}

void *kmm_zalloc(size_t size)
{
  void *p = calloc(1, size);
  if (p != NULL) g_allocations++;
  return p;
}

void kmm_free(void *p)
{
  if (p != NULL)
    {
      assert(g_allocations > 0);
      g_allocations--;
      free(p);
    }
}

static int capture(unsigned int sequence)
{
  struct bkvision_rpc_request_s request = {
    .magic = BKVISION_RPC_MAGIC,
    .version = BKVISION_RPC_VERSION,
    .command = BKVISION_RPC_RECORD_AV,
    .session_id = SESSION,
    .sequence = sequence,
    .duration_ms = 1000,
  };
  struct bkvision_rpc_response_s response = {0};
  atomic_store(&g_audio_limit, 320);
  atomic_store(&g_audio_settled, 0);
  g_video_path[0] = g_audio_path[0] = '\0';
  assert(bkvision_rpc_request_valid(&request));
  int ret = bkvision_capture(&request, &response, NULL, 0, NULL, NULL);
  assert(!g_camera_open && !g_streaming && !g_audio_open);
  assert(g_avi == -1 && g_wav == -1);
  for (unsigned int i = 0; i < BUFFERS; i++) assert(g_buffer_state[i] == 0);
  if (ret == 0)
    {
      assert((response.flags & (BKVISION_FLAG_RECORDED | BKVISION_FLAG_PCM)) ==
             (BKVISION_FLAG_RECORDED | BKVISION_FLAG_PCM));
      assert(response.reserved[0] == 10 && response.reserved[1] == 1000);
      assert(response.capture_sequence == 16320);
    }
  else
    {
      assert(response.operation_status == ret);
      assert(response.flags == 0 && response.bytes_used == 0);
    }

  assert(!bkvision_av_owner_step(true, true, pause_wake, resume_wake));
  printf("session=%08x sequence=%08x status=%d frames=%lu pcm=%lu "
         "leases=%u mounted=%u unlinks=%u\n",
         SESSION, sequence, ret, (unsigned long)response.reserved[0],
         (unsigned long)response.capture_sequence, (unsigned int)g_leased,
         (unsigned int)g_mounted, g_unlinks);
  return ret;
}

static void expect_trace(unsigned int sequence, bool committed)
{
  uint8_t page[BKVISION_TRACE_PAGE_BYTES];
  uint32_t total;
  int ret = bkvision_frame_trace_copy(SESSION, sequence, 0, page, sizeof(page), &total);
  if (committed)
    {
      assert(ret > 0 && total == 32 + 10 * 16 && memcmp(page, "BKVF", 4) == 0);
    }
  else
    {
      assert(ret == -ESTALE);
    }
}

static void expect_trial_denial(unsigned int sequence, uint32_t state,
                                int query_error, int expected)
{
  g_pair_state = state;
  g_pair_error = query_error;
  unsigned int queries = g_pair_queries;
  int result = capture(sequence);
  printf("trial sequence=%u error=%d queries=%u lease=%u mkdir=%u mount=%u "
         "open=%u pcm_open=%u allocations=%u unlinks=%u\n",
         sequence, result, g_pair_queries - queries, g_lease_calls,
         g_mkdir_calls, g_times_mounted, g_open_calls, g_audio_open_calls,
         g_allocations, g_unlinks);
  fflush(stdout);

  assert(result == expected && g_pair_queries == queries + 1);
  assert(g_lease_calls == 0 && g_mkdir_calls == 0 && g_times_mounted == 0);
  assert(g_open_calls == 0 && g_audio_open_calls == 0);
  assert(g_pause == 0 && g_resume == 0 && g_allocations == 0 && g_unlinks == 0);
  assert(g_video_path[0] == '\0' && g_audio_path[0] == '\0');
  assert(!g_leased && !g_mounted);
  uint8_t page[BKVISION_TRACE_PAGE_BYTES];
  uint32_t total;
  assert(bkvision_frame_trace_copy(SESSION, sequence, 0, page, sizeof(page),
                                  &total) == -ENODATA);
}

int main(int argc, char **argv)
{
  assert(argc == 3 || (argc == 4 && strcmp(argv[3], "trial") == 0));
  g_folder = argv[1];
  FILE *jpeg = fopen(argv[2], "rb");
  assert(jpeg != NULL);
  g_length = fread(g_jpeg, 1, sizeof(g_jpeg), jpeg);
  assert(g_length > 1500 && g_length < sizeof(g_jpeg));
  fclose(jpeg);

  if (argc == 4)
    {
      expect_trial_denial(40, BK7258_OTA_PAIR_PENDING, 0, -EROFS);
      expect_trial_denial(41, BK7258_OTA_PAIR_INVALID, -ETIMEDOUT, -ETIMEDOUT);
    }

  g_pair_state = BK7258_OTA_PAIR_CONFIRMED;
  g_pair_error = 0;
  assert(capture(1) == 0);
  if (argc == 4)
    {
      assert(g_pair_queries == 3);
    }
  expect_trace(1, true);
  assert(g_pause == 1 && g_resume == 1 && g_allocations == 1);

  for (unsigned int i = 0; i < 12; i++)
    {
      unsigned int sequence = 2 + 2 * i;
      g_fail_avi_write = i % 2 == 0;
      g_fail_wav_sync = !g_fail_avi_write;
      assert(capture(sequence) == (g_fail_avi_write ? -ENOSPC : -EIO));
      assert(access(g_video_path, F_OK) == -1);
      assert(g_audio_path[0] == '\0' || access(g_audio_path, F_OK) == -1);
      assert(!g_leased && !g_mounted && g_allocations == 1);
      expect_trace(sequence, false);
      expect_trace(sequence - 1, true);

      g_fail_avi_write = g_fail_wav_sync = false;
      assert(capture(sequence + 1) == 0);
      expect_trace(sequence + 1, true);
    }

  assert(g_unlinks == 18 && g_pause == 25 && g_resume == 25);
  puts("12 alternating video ENOSPC and WAV sync EIO runs with 12 successful retries");

  g_fail_unmount = true;
  assert(capture(28) == -EBUSY && g_mounted && g_leased);
  assert(access(g_video_path, F_OK) == 0 && access(g_audio_path, F_OK) == 0);
  expect_trace(28, false);
  unsigned int previous_mounts = g_times_mounted;
  unsigned int previous_pause = g_pause;
  assert(capture(29) == -EBUSY && g_mounted && g_leased);
  assert(g_times_mounted == previous_mounts && g_pause == previous_pause);
  g_fail_unmount = false;
  assert(capture(30) == 0 && !g_mounted && !g_leased);
  expect_trace(30, true);
  puts("busy unmount retains storage lease; next successful cleanup permits recording");
  return 0;
}
