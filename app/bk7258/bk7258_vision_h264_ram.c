/* SPDX-License-Identifier: Apache-2.0 */

#include <nuttx/config.h>

#include "bk7258_vision_h264_ram.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/videoio.h>
#include <syslog.h>
#include <unistd.h>

#include <nuttx/clock.h>

#define H264_CAPTURE_LIMIT_MS 5000

static bool g_capture_faulted;

int bkvision_h264_capture_ram(uint8_t *data, size_t capacity, size_t *used,
                              uint32_t frames)
{
  struct bkvision_h264_headers_s headers = {0};
  enum v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
  struct v4l2_format format = {0};
  struct v4l2_requestbuffers request = {0};
  struct v4l2_buffer buffer = {0};
  struct pollfd wait = {0};
  const char *stage = "open";
  void *mapping = MAP_FAILED;
  clock_t start;
  int cleanup = 0;
  int ret = 0;
  int fd;
  uint32_t pictures = 0;
  size_t length = 0;
  size_t written = 0;
  bool streaming = false;

  *used = 0;
  if (g_capture_faulted)
    {
      return -EIO;
    }

  fd = open(CONFIG_BK7258_VISION_DEVPATH, O_RDWR | O_NONBLOCK);
  if (fd < 0)
    {
      ret = -errno;
      goto out;
    }

  format.type = type;
  format.fmt.pix.width = 640;
  format.fmt.pix.height = 480;
  format.fmt.pix.field = V4L2_FIELD_ANY;
  format.fmt.pix.pixelformat = V4L2_PIX_FMT_H264;
  format.fmt.pix.sizeimage = capacity;
  stage = "format";
  if (ioctl(fd, VIDIOC_S_FMT, (unsigned long)&format) < 0 ||
      ioctl(fd, VIDIOC_G_FMT, (unsigned long)&format) < 0)
    {
      ret = -errno;
      goto out;
    }

  if (format.fmt.pix.pixelformat != V4L2_PIX_FMT_H264 ||
      format.fmt.pix.width != 640 || format.fmt.pix.height != 480 ||
      format.fmt.pix.sizeimage == 0 || format.fmt.pix.sizeimage > capacity)
    {
      ret = -EPROTO;
      goto out;
    }

  request.type = type;
  request.memory = V4L2_MEMORY_MMAP;
  request.mode = V4L2_BUF_MODE_FIFO;
  request.count = 1;
  stage = "reqbufs";
  if (ioctl(fd, VIDIOC_REQBUFS, (unsigned long)&request) < 0)
    {
      ret = -errno;
      goto out;
    }

  if (request.count != 1)
    {
      ret = -ENOMEM;
      goto out;
    }

  buffer.type = type;
  buffer.memory = V4L2_MEMORY_MMAP;
  stage = "querybuf";
  if (ioctl(fd, VIDIOC_QUERYBUF, (unsigned long)&buffer) < 0)
    {
      ret = -errno;
      goto out;
    }

  length = buffer.length;
  if (length < format.fmt.pix.sizeimage)
    {
      ret = -EOVERFLOW;
      goto out;
    }

  stage = "mmap";
  mapping = mmap(NULL, length, PROT_READ | PROT_WRITE, MAP_SHARED, fd,
                 buffer.m.offset);
  if (mapping == MAP_FAILED)
    {
      ret = -errno;
      goto out;
    }

  stage = "streamon";
  if (ioctl(fd, VIDIOC_QBUF, (unsigned long)&buffer) < 0 ||
      ioctl(fd, VIDIOC_STREAMON, (unsigned long)&type) < 0)
    {
      ret = -errno;
      goto out;
    }

  streaming = true;
  wait.fd = fd;
  wait.events = POLLIN;
  start = clock_systime_ticks();
  while (pictures < frames)
    {
      clock_t elapsed = clock_systime_ticks() - start;
      int ready;
      int kind;

      stage = "wait";
      if (elapsed >= MSEC2TICK(H264_CAPTURE_LIMIT_MS))
        {
          ret = -ETIMEDOUT;
          goto out;
        }

      ready = poll(&wait, 1, H264_CAPTURE_LIMIT_MS - TICK2MSEC(elapsed));
      if (ready < 0 && errno == EINTR)
        {
          continue;
        }

      if (ready <= 0 || (wait.revents & (POLLERR | POLLHUP | POLLNVAL)) != 0)
        {
          ret = ready < 0 ? -errno : ready == 0 ? -ETIMEDOUT : -EIO;
          goto out;
        }

      memset(&buffer, 0, sizeof(buffer));
      buffer.type = type;
      buffer.memory = V4L2_MEMORY_MMAP;
      stage = "dqbuf";
      if (ioctl(fd, VIDIOC_DQBUF, (unsigned long)&buffer) < 0)
        {
          if (errno == EAGAIN || errno == EINTR)
            {
              continue;
            }

          ret = -errno;
          goto out;
        }

      if (buffer.index != 0 || (buffer.flags & V4L2_BUF_FLAG_ERROR) != 0 ||
          buffer.bytesused > length)
        {
          ret = -EIO;
          goto out;
        }

      stage = "annexb";
      kind = bkvision_h264_select(&headers, mapping, buffer.bytesused);
      if (kind < 0)
        {
          ret = kind;
          goto out;
        }

      if (kind > 0)
        {
          if (buffer.bytesused > capacity - written)
            {
              ret = -ENOSPC;
              goto out;
            }

          memcpy(data + written, mapping, buffer.bytesused);
          written += buffer.bytesused;
          pictures += kind == 2;
        }

      if (pictures < frames && ioctl(fd, VIDIOC_QBUF, (unsigned long)&buffer) < 0)
        {
          stage = "qbuf";
          ret = -errno;
          goto out;
        }
    }

out:
  if (streaming && ioctl(fd, VIDIOC_STREAMOFF, (unsigned long)&type) < 0)
    {
      cleanup = -errno;
    }

  if (mapping != MAP_FAILED && munmap(mapping, length) < 0 && cleanup == 0)
    {
      cleanup = -errno;
    }

  if (fd >= 0 && close(fd) < 0 && cleanup == 0)
    {
      cleanup = -errno;
    }

  syslog(ret < 0 || cleanup < 0 ? LOG_ERR : LOG_INFO,
         "BKH264 CAPTURE stage=%s ret=%d cleanup=%d buffers=%lu bytes=%lu\n",
         stage, ret, cleanup, (unsigned long)pictures, (unsigned long)written);
  if (cleanup < 0)
    {
      g_capture_faulted = true;
    }

  if (ret < 0 || cleanup < 0)
    {
      return ret < 0 ? ret : cleanup;
    }

  *used = written;
  return 0;
}
