// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef AEGIS_COMPAT_OS_LOCK_H
#define AEGIS_COMPAT_OS_LOCK_H

#include <pthread.h>

typedef pthread_mutex_t os_unfair_lock;
#define OS_UNFAIR_LOCK_INIT PTHREAD_MUTEX_INITIALIZER

static inline void os_unfair_lock_lock(os_unfair_lock *lock) {
    pthread_mutex_lock(lock);
}

static inline void os_unfair_lock_unlock(os_unfair_lock *lock) {
    pthread_mutex_unlock(lock);
}

static inline int os_unfair_lock_trylock(os_unfair_lock *lock) {
    return pthread_mutex_trylock(lock) == 0;
}

#endif
