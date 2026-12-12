/* SPDX-License-Identifier: Apache-2.0 */

#include <nuttx/config.h>
#include <nuttx/clock.h>
#include <nuttx/signal.h>

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <syslog.h>
#include <time.h>
#include <unistd.h>

#include "bk7258_capture_wav.h"
#include "bk7258_vision_av.h"
#include "bk7258_vision_protocol.h"
#include "voice/audio_capture.h"

#define AV_OWNER_WAIT_MS 3000u
#define AV_START_WAIT_MS 5000u
#define AV_HEADROOM_MS   1500u
#define AV_SLICE_SAMPLES 320u
#define AV_WORKER_STACK  4096u

enum av_owner_e
{
  AV_IDLE,
  AV_PENDING,
  AV_CLAIMING,
  AV_GRANTED,
  AV_CANCELED,
  AV_REFUSED,
  AV_REFUSED_RESTORE,
  AV_RELEASED
};

static atomic_int g_av_owner;
static int g_av_refusal;
static bool g_av_rearm;
static bool g_av_wake_restore;
static bool g_av_cleanup_pending;
static clock_t g_av_retry;
static bool g_av_restore_wait;

struct bkvision_av_s
{
  pthread_t reader;
  atomic_int ready;
  atomic_bool stop;
  uint64_t next;
  uint64_t first_sample;
  uint64_t first_arrival_us;
  size_t count;
  size_t capacity;
  int result;
  bool running;
  bool needs_cleanup;
  int16_t samples[];
};

static bool av_transition(int from, int to)
{
  return atomic_compare_exchange_strong(&g_av_owner, &from, to);
}

/* Run pause and recovery only from the original product task, outside
 * atomic state changes. A timed-out requester may withdraw during pause.
 */
bool bkvision_av_owner_step(bool allowed, bool wake_started,
                            int (*pause_wake)(void), int (*resume_wake)(void))
{
  int state = atomic_load(&g_av_owner);
  clock_t now = clock_systime_ticks();

  if (state == AV_PENDING && av_transition(AV_PENDING, AV_CLAIMING))
    {
      int ret = !allowed ? -EBUSY : wake_started ? pause_wake() : 0;

      if (ret < 0)
        {
          g_av_refusal = ret;
          /* A failed wake pause can have joined its reader but retained
           * the recorder handle. Recovery belongs to the wake owner.
           */
          g_av_wake_restore = allowed && wake_started;
          g_av_rearm = g_av_wake_restore;
          int refusal = g_av_wake_restore ? AV_REFUSED_RESTORE : AV_REFUSED;
          if (!av_transition(AV_CLAIMING, refusal) && !g_av_wake_restore)
            {
              av_transition(AV_RELEASED, AV_IDLE);
            }
        }
      else
        {
          g_av_rearm = wake_started;
          av_transition(AV_CLAIMING, AV_GRANTED);
        }
    }
  else if (state == AV_GRANTED && !allowed)
    {
      av_transition(AV_GRANTED, AV_CANCELED);
    }
  else if (state == AV_RELEASED &&
           (!g_av_restore_wait || now - g_av_retry >= MSEC2TICK(1000)))
    {
      int ret = 0;
      if (g_av_wake_restore)
        {
          if (!allowed && wake_started)
            {
              return true;
            }

          ret = wake_started ? pause_wake() : 0;
          g_av_wake_restore = ret < 0;
        }

      if (ret == 0 && g_av_cleanup_pending)
        {
          ret = audio_capture_cleanup(200);
          g_av_cleanup_pending = ret < 0;
        }

      if (ret >= 0 && g_av_rearm && wake_started)
        {
          if (!allowed)
            {
              return true;
            }

          ret = resume_wake();
        }

      if (ret == 0)
        {
          g_av_rearm = false;
          g_av_restore_wait = false;
          atomic_store(&g_av_owner, AV_IDLE);
        }
      else
        {
          g_av_retry = now;
          g_av_restore_wait = true;
          syslog(LOG_WARNING, "BKVISION AV capture restore=%d\n", ret);
        }
    }

  return atomic_load(&g_av_owner) != AV_IDLE;
}

bool bkvision_av_busy(void)
{
  int state = atomic_load(&g_av_owner);
  return state == AV_CLAIMING || state == AV_GRANTED ||
         state == AV_CANCELED || state == AV_REFUSED_RESTORE ||
         state == AV_RELEASED;
}

bool bkvision_av_canceled(void)
{
  return atomic_load(&g_av_owner) == AV_CANCELED;
}

static int av_claim(void)
{
  clock_t start = clock_systime_ticks();

  if (!av_transition(AV_IDLE, AV_PENDING))
    {
      return -EBUSY;
    }

  for (; ; )
    {
      int state = atomic_load(&g_av_owner);
      if (state == AV_REFUSED || state == AV_REFUSED_RESTORE)
        {
          int ret = g_av_refusal;
          atomic_store(&g_av_owner, state == AV_REFUSED ? AV_IDLE : AV_RELEASED);
          return ret;
        }

      if (state == AV_GRANTED)
        {
          return 0;
        }

      if (state == AV_CANCELED)
        {
          atomic_store(&g_av_owner, AV_RELEASED);
          return -ECANCELED;
        }

      if (clock_systime_ticks() - start >= MSEC2TICK(AV_OWNER_WAIT_MS) &&
          (av_transition(AV_PENDING, AV_IDLE) ||
           av_transition(AV_CLAIMING, AV_RELEASED)))
        {
          return -ETIMEDOUT;
        }

      nxsig_usleep(20000);
    }
}

static void *av_read(void *arg)
{
  struct bkvision_av_s *session = arg;
  audio_capture_t *cap = audio_capture_open_local(NULL,
                                      BK7258_CAPTURE_WAV_RATE, 1, 16);
  int ret = cap == NULL ? (errno ? -errno : -EIO) : audio_capture_start(cap);

  while (ret >= 0 && !atomic_load(&session->stop) && !bkvision_av_canceled())
    {
      uint64_t first;
      size_t available = session->capacity - session->count;
      size_t limit = available < AV_SLICE_SAMPLES ? available : AV_SLICE_SAMPLES;
      if (limit == 0)
        {
          ret = -ENOSPC;
          break;
        }

      int n = audio_capture_read_local(cap, session->samples + session->count,
                                       limit * sizeof(int16_t), &first);
      if (n == -EAGAIN || n == -EINTR)
        {
          continue;
        }

      if (n < 0)
        {
          ret = n;
          break;
        }

      if (n == 0 || (n % sizeof(int16_t)) != 0 ||
          (size_t)n > limit * sizeof(int16_t) ||
          (session->count > 0 && first != session->next))
        {
          ret = -EPROTO;
          break;
        }

      if (session->count == 0)
        {
          struct timespec now;
          if (clock_gettime(CLOCK_MONOTONIC, &now) < 0)
            {
              ret = -errno;
              break;
            }

          session->first_sample = first;
          session->first_arrival_us = (uint64_t)now.tv_sec * 1000000u +
                                     now.tv_nsec / 1000u;
        }

      size_t samples = (size_t)n / sizeof(int16_t);
      session->count += samples;
      session->next = first + samples;
      atomic_store(&session->ready, 1);
    }

  if (ret == 0 && bkvision_av_canceled())
    {
      ret = -ECANCELED;
    }

  if (ret < 0)
    {
      atomic_store(&session->ready, ret);
    }

  if (cap == NULL)
    {
      /* EBUSY identifies an existing owner. A failed open that acquired
       * a recorder may instead have retained our partial session.
       */
      session->needs_cleanup = ret != -EBUSY;
    }
  else
    {
      int closed = audio_capture_close(cap);
      session->needs_cleanup = closed < 0;
      if (ret >= 0)
        {
          ret = closed;
        }
    }

  session->result = ret;
  return NULL;
}

int bkvision_av_start(struct bkvision_av_s **out, uint32_t duration_ms)
{
  pthread_attr_t attr;
  struct bkvision_av_s *session;
  int ret;
  clock_t started;
  size_t capacity;

  *out = NULL;
  if (duration_ms < 1000 || duration_ms > BKVISION_AV_MAX_SECONDS * 1000u)
    {
      return -EINVAL;
    }

  capacity = (duration_ms + AV_HEADROOM_MS) *
             (BK7258_CAPTURE_WAV_RATE / 1000u);
  session = calloc(1, sizeof(*session) + capacity * sizeof(int16_t));
  if (session == NULL)
    {
      return -ENOMEM;
    }

  session->capacity = capacity;
  atomic_init(&session->ready, 0);
  atomic_init(&session->stop, false);
  ret = av_claim();
  if (ret < 0)
    {
      free(session);
      return ret;
    }

  *out = session; /* Caller stops/releases it even if thread startup fails. */
  ret = pthread_attr_init(&attr);
  if (ret != 0)
    {
      return -ret;
    }

  ret = pthread_attr_setstacksize(&attr, AV_WORKER_STACK);
  if (ret == 0)
    {
      ret = pthread_create(&session->reader, &attr, av_read, session);
    }

  pthread_attr_destroy(&attr);
  if (ret != 0)
    {
      return -ret;
    }

  session->running = true;
  started = clock_systime_ticks();
  do
    {
      ret = atomic_load(&session->ready);
      if (ret != 0)
        {
          return ret > 0 ? 0 : ret;
        }

      nxsig_usleep(10000);
    }
  while (clock_systime_ticks() - started < MSEC2TICK(AV_START_WAIT_MS) &&
         !bkvision_av_canceled());

  return bkvision_av_canceled() ? -ECANCELED : -ETIMEDOUT;
}

int bkvision_av_stop(struct bkvision_av_s *session, int primary,
                     uint32_t video_elapsed_ms)
{
  if (session == NULL)
    {
      return primary;
    }

  if (session->running)
    {
      atomic_store(&session->stop, true);
      int ret = pthread_join(session->reader, NULL);
      if (ret != 0)
        {
          /* Keep ownership and memory intact if the worker is unjoined. */
          return primary < 0 ? primary : -ret;
        }

      session->running = false;
    }

  if (primary >= 0)
    {
      primary = session->result;
      if (primary >= 0 && (session->count == 0 ||
          session->count + AV_SLICE_SAMPLES < video_elapsed_ms *
                           (BK7258_CAPTURE_WAV_RATE / 1000u)))
        {
          primary = -ENODATA;
        }
    }

  g_av_cleanup_pending = session->needs_cleanup;
  atomic_store(&g_av_owner, AV_RELEASED);
  return primary;
}

int bkvision_av_save(struct bkvision_av_s *session, const char *path,
                     bool *created, uint32_t *samples)
{
  int fd = open(path, O_WRONLY | O_CREAT | O_EXCL, 0600);
  if (fd < 0)
    {
      return -errno;
    }

  *created = true;
  int ret = bk7258_capture_wav_write(fd, session->samples, session->count);
  if (ret >= 0 && fsync(fd) < 0)
    {
      ret = -errno;
    }

  if (close(fd) < 0 && ret >= 0)
    {
      ret = -errno;
    }

  if (ret >= 0)
    {
      *samples = session->count;
      syslog(LOG_NOTICE, "BKVISION AV PCM path=%s samples=%lu first=%llu "
             "first_arrival_us=%llu\n", path, (unsigned long)session->count,
             (unsigned long long)session->first_sample,
             (unsigned long long)session->first_arrival_us);
    }

  return ret;
}

void bkvision_av_free(struct bkvision_av_s *session)
{
  if (session != NULL && !session->running)
    {
      free(session);
    }
}
