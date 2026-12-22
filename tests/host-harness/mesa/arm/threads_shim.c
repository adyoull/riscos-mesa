/*
 * threads_shim.c - mutexes for threads.c. UnixLib's are laid out
 * differently from glibc's, and shim.c's do nothing (its checks have one
 * thread): here each of Mesa's has a glibc one, found by its address.
 * Part of riscos-mesa, MIT licence.
 */
#include <pthread.h>
#define N 4096
static struct { void *key; pthread_mutex_t m; } table[N];
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t *find(void *key)
{
    unsigned h = ((unsigned) key >> 2) % N;
    pthread_mutex_lock(&lock);
    while (table[h].key && table[h].key != key)
        h = (h + 1) % N;
    if (!table[h].key) {
        pthread_mutexattr_t a;
        pthread_mutexattr_init(&a);
        pthread_mutexattr_settype(&a, PTHREAD_MUTEX_RECURSIVE);
        pthread_mutex_init(&table[h].m, &a);
        table[h].key = key;
    }
    pthread_mutex_unlock(&lock);
    return &table[h].m;
}
int ro_pthread_mutex_init_shim(void *m, const void *a) { (void) a; find(m); return 0; }
int ro_pthread_mutex_lock_shim(void *m) { return pthread_mutex_lock(find(m)); }
int ro_pthread_mutex_unlock_shim(void *m) { return pthread_mutex_unlock(find(m)); }
