#include <time.h>
typedef int sem_t;
int nxsem_init(sem_t *, int, unsigned);
int nxsem_destroy(sem_t *);
int nxsem_tickwait_uninterruptible(sem_t *, clock_t);
