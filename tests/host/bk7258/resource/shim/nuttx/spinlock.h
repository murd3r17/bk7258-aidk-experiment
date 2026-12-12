#include <pthread.h>

typedef pthread_mutex_t spinlock_t;
typedef unsigned int irqstate_t;
#define SP_UNLOCKED PTHREAD_MUTEX_INITIALIZER

static inline irqstate_t spin_lock_irqsave(spinlock_t *lock)
{
  pthread_mutex_lock(lock);
  return 0;
}

static inline void spin_unlock_irqrestore(spinlock_t *lock, irqstate_t flags)
{
  (void)flags;
  pthread_mutex_unlock(lock);
}
