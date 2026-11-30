#pragma once
typedef struct { volatile int v; } os_unfair_lock;
#define OS_UNFAIR_LOCK_INIT {0}
static inline void os_unfair_lock_lock(os_unfair_lock *l) { while (__atomic_exchange_n(&l->v, 1, __ATOMIC_ACQUIRE)) __builtin_ia32_pause(); }
static inline void os_unfair_lock_unlock(os_unfair_lock *l) { __atomic_store_n(&l->v, 0, __ATOMIC_RELEASE); }
static inline int os_unfair_lock_trylock(os_unfair_lock *l) { return !__atomic_exchange_n(&l->v, 1, __ATOMIC_ACQUIRE); }
