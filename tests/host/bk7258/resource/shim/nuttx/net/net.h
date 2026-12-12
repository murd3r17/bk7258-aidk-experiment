#include <stdbool.h>
#include <sys/socket.h>
#include <poll.h>
struct socket { int fd; };
int psock_socket(int, int, int, struct socket *);
int psock_ioctl(struct socket *, int, unsigned long);
int psock_connect(struct socket *, const struct sockaddr *, socklen_t);
int psock_getsockopt(struct socket *, int, int, void *, socklen_t *);
ssize_t psock_send(struct socket *, const void *, size_t, int);
ssize_t psock_recv(struct socket *, void *, size_t, int);
int psock_close(struct socket *);
int psock_poll(struct socket *, struct pollfd *, bool);
