#ifndef MOCK_POLL_H
#define MOCK_POLL_H
#define POLLIN 1
#define POLLOUT 4
struct pollfd
{
  int fd;
  short events;
  short revents;
  void *arg;
  void (*cb)(struct pollfd *);
};
void poll_default_cb(struct pollfd *);
#endif
