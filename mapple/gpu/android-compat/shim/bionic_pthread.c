// SPDX-License-Identifier: GPL-3.0-or-later
// bionic pthread types whose Darwin counterparts are larger, so libhybris's direct (glibc-ABI) hooks would
// overflow them: pthread_key_t (bionic int, Darwin unsigned long), pthread_once_t (bionic int, Darwin 16 bytes),
// pthread_mutexattr_t / pthread_condattr_t (bionic long, Darwin 16 bytes). Mutex, cond, rwlock and thread
// attributes unwrap native attributes here. Mutexes and conditions use external registries
// (bionic_mutex.c and bionic_cond.c); rwlocks and thread attributes still use libhybris.
#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#include "acompat.h"

// ---------------------------------------------------------------- keys
int bionic_pthread_key_create(int *key, void (*dtor)(void *))
{
	pthread_key_t k;
	int r = pthread_key_create(&k, dtor);
	if (r == 0)
		*key = (int)k;
	return r ? xlat_errno_d2l(r) : 0;
}
int bionic_pthread_key_delete(int key) { return pthread_key_delete((pthread_key_t)key); }
void *bionic_pthread_getspecific(int key) { return pthread_getspecific((pthread_key_t)key); }
int bionic_pthread_setspecific(int key, const void *v) { return pthread_setspecific((pthread_key_t)key, v); }

// ---------------------------------------------------------------- once (bionic: atomic int, 0 = not run)
int bionic_pthread_once(atomic_int *once, void (*fn)(void))
{
	int s = atomic_load_explicit(once, memory_order_acquire);
	if (s == 2)
		return 0;
	int expected = 0;
	if (atomic_compare_exchange_strong(once, &expected, 1)) {
		fn();
		atomic_store_explicit(once, 2, memory_order_release);
		return 0;
	}
	while (atomic_load_explicit(once, memory_order_acquire) != 2)
		sched_yield();
	return 0;
}

// ---------------------------------------------------------------- attributes: bionic object holds a pointer
pthread_mutexattr_t *mapple_real_mutexattr(const void *battr)
{
	return battr ? *(pthread_mutexattr_t *const *)battr : NULL;
}
pthread_condattr_t *mapple_real_condattr(const void *battr)
{
	return battr ? *(pthread_condattr_t *const *)battr : NULL;
}
int bionic_pthread_mutexattr_init(void **a)
{
	pthread_mutexattr_t *r = malloc(sizeof(*r));
	pthread_mutexattr_init(r);
	*a = r;
	return 0;
}
int bionic_pthread_mutexattr_destroy(void **a)
{
	if (*a) {
		pthread_mutexattr_destroy(*a);
		free(*a);
		*a = NULL;
	}
	return 0;
}
int bionic_pthread_mutexattr_settype(void **a, int t)
{
	// bionic: NORMAL 0, RECURSIVE 1, ERRORCHECK 2; Darwin: NORMAL 0, ERRORCHECK 1, RECURSIVE 2
	static const int map[] = { PTHREAD_MUTEX_NORMAL, PTHREAD_MUTEX_RECURSIVE, PTHREAD_MUTEX_ERRORCHECK };
	if (t < 0 || t > 2)
		return 22;
	return pthread_mutexattr_settype(*a, map[t]);
}
int bionic_pthread_mutexattr_gettype(void **a, int *t)
{
	int d;
	pthread_mutexattr_gettype(*a, &d);
	*t = d == PTHREAD_MUTEX_RECURSIVE ? 1 : d == PTHREAD_MUTEX_ERRORCHECK ? 2 : 0;
	return 0;
}
int bionic_pthread_mutexattr_setpshared(void **a, int s)
{
	if (s != 0 && s != 1) return 22;
	return xlat_errno_d2l(pthread_mutexattr_setpshared(*a, s ? PTHREAD_PROCESS_SHARED : PTHREAD_PROCESS_PRIVATE));
}
int bionic_pthread_mutexattr_getpshared(void **a, int *s)
{
	int native;
	int result = pthread_mutexattr_getpshared(*a, &native);
	if (!result) *s = native == PTHREAD_PROCESS_SHARED;
	return xlat_errno_d2l(result);
}
struct mapple_condattr { pthread_condattr_t native; int clock; };
int mapple_condattr_clock(const void *a)
{
	return a ? (*(struct mapple_condattr *const *)a)->clock : 0;
}
int bionic_pthread_condattr_init(void **a)
{
	struct mapple_condattr *r = calloc(1, sizeof(*r));
	if (!r) return 12;
	int result = pthread_condattr_init(&r->native);
	if (result) { free(r); return xlat_errno_d2l(result); }
	*a = r;
	return 0;
}
int bionic_pthread_condattr_destroy(void **a)
{
	if (*a) {
		pthread_condattr_destroy(*a);
		free(*a);
		*a = NULL;
	}
	return 0;
}
int bionic_pthread_condattr_setclock(void **a, int c)
{
	if (c != 0 && c != 1) return 22;
	(*(struct mapple_condattr **)a)->clock = c;
	return 0;
}
int bionic_pthread_condattr_getclock(void **a, int *c) { *c = mapple_condattr_clock(a); return 0; }
int bionic_pthread_condattr_setpshared(void **a, int s)
{
	if (s != 0 && s != 1) return 22;
	return xlat_errno_d2l(pthread_condattr_setpshared(*a, s ? PTHREAD_PROCESS_SHARED : PTHREAD_PROCESS_PRIVATE));
}
int bionic_pthread_condattr_getpshared(void **a, int *s)
{
	int native;
	int result = pthread_condattr_getpshared(*a, &native);
	if (!result) *s = native == PTHREAD_PROCESS_SHARED;
	return xlat_errno_d2l(result);
}
