#include <stddef.h>

struct tcb_s
{
  const char *name;
  size_t adj_stack_size;
  int pid;
};

void nxsched_foreach(void (*)(struct tcb_s *, void *), void *);
