#include <stdbool.h>
#include <stdint.h>

struct mm_allocnode_s
{
  uint32_t size;
  bool allocated;
  bool psram;
};
#define MM_SIZEOF_NODE(n) ((n)->size)
#define MM_NODE_IS_ALLOC(n) ((n)->allocated)
void mm_foreach(struct mm_heap_s *, void (*)(struct mm_allocnode_s *, void *), void *);
