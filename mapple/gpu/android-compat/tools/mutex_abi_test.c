// SPDX-License-Identifier: GPL-3.0-or-later
// Exercise the actual Android hook table: serialization, concurrency and cond
// waits.
#include <assert.h>
#include <dlfcn.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
typedef struct {
  uint64_t words[5];
} android_mutex;
typedef struct {
  uint64_t words[6];
} android_cond;
static int (*lock_mutex)(void *), (*unlock_mutex)(void *);
static int (*signal_cond)(void *);
static android_mutex shared;
static android_cond condition;
static unsigned counter, ready;
static void *increment(void *unused) {
  (void)unused;
  for (unsigned i = 0; i < 100000; ++i) {
    assert(!lock_mutex(&shared));
    ++counter;
    assert(!unlock_mutex(&shared));
  }
  return NULL;
}
static void *signal_ready(void *unused) {
  (void)unused;
  usleep(20000);
  assert(!lock_mutex(&shared));
  ready = 1;
  assert(!signal_cond(&condition));
  assert(!unlock_mutex(&shared));
  return NULL;
}
#define LOAD(T, N)                                                             \
  T N = (T)lookup(#N);                                                         \
  assert(N)
typedef int (*one)(void *);
typedef int (*init_fn)(void *, const void *);
typedef int (*wait_fn)(void *, void *);
typedef int (*timed_fn)(void *, const struct timespec *);
typedef int (*cond_timed_fn)(void *, void *, const struct timespec *);
typedef int (*attr_type_fn)(void *, int);
typedef int (*clockwait_fn)(void *, void *, int, const struct timespec *);
int main(int argc, char **argv) {
  assert(argc == 2);
  alarm(15);
  void *lib = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
  if (!lib) {
    fprintf(stderr, "%s\n", dlerror());
    return 2;
  }
  void *(*lookup)(const char *) =
      (void *(*)(const char *))dlsym(lib, "acompat_shim_lookup");
  assert(lookup);
  void (*install)(void) = (void (*)(void))dlsym(lib, "acompat_install_hooks");
  assert(install);
  install();
  int (*guest_pagesize)(void) = (int (*)(void))lookup("getpagesize");
  long (*guest_sysconf)(int) = (long (*)(int))lookup("sysconf");
  unsigned long (*guest_auxval)(unsigned long) =
      (unsigned long (*)(unsigned long))lookup("getauxval");
  assert(guest_pagesize && guest_sysconf && guest_auxval);
  assert(guest_pagesize() == 4096 || guest_pagesize() == getpagesize());
  assert(guest_pagesize() == guest_sysconf(0x27));
  assert(guest_auxval(6) == (unsigned long)guest_pagesize());
  assert(guest_sysconf(0x62) * guest_pagesize() ==
         sysconf(_SC_PHYS_PAGES) * getpagesize());
  LOAD(init_fn, pthread_mutex_init);
  LOAD(one, pthread_mutex_destroy);
  LOAD(one, pthread_mutex_lock);
  LOAD(one, pthread_mutex_unlock);
  LOAD(one, pthread_mutex_trylock);
  LOAD(timed_fn, pthread_mutex_timedlock);
  lock_mutex = pthread_mutex_lock;
  unlock_mutex = pthread_mutex_unlock;
  const unsigned char zero[40] = {0};
  struct {
    uint64_t before;
    android_mutex mutex;
    uint64_t after;
  } guarded = {.before = 0xdeadbeef12345678, .after = 0x76543210feedbeef};
  memset(&guarded.mutex, 0xa5, sizeof guarded.mutex);
  assert(!pthread_mutex_init(&guarded.mutex, NULL));
  assert(guarded.before == 0xdeadbeef12345678 &&
         guarded.after == 0x76543210feedbeef);
  assert(!memcmp(&guarded.mutex, zero, sizeof zero));
  assert(!pthread_mutex_lock(&guarded.mutex));
  assert(!memcmp(&guarded.mutex, zero, sizeof zero));
  assert(!pthread_mutex_unlock(&guarded.mutex));
  android_mutex serialized = guarded.mutex;
  assert(!pthread_mutex_destroy(&guarded.mutex));
  assert(!pthread_mutex_lock(&serialized));
  assert(!pthread_mutex_unlock(&serialized));
  assert(!pthread_mutex_destroy(&serialized));
  assert(!pthread_mutex_lock(&shared));
  assert(pthread_mutex_trylock(&shared) == 16);
  struct timespec deadline;
  clock_gettime(CLOCK_REALTIME, &deadline);
  deadline.tv_nsec += 20000000;
  if (deadline.tv_nsec >= 1000000000) {
    ++deadline.tv_sec;
    deadline.tv_nsec -= 1000000000;
  }
  assert(pthread_mutex_timedlock(&shared, &deadline) == 110);
  assert(!pthread_mutex_unlock(&shared));
  pthread_t workers[2];
  for (unsigned i = 0; i < 2; ++i)
    assert(!pthread_create(&workers[i], NULL, increment, NULL));
  for (unsigned i = 0; i < 2; ++i)
    assert(!pthread_join(workers[i], NULL));
  assert(counter == 200000);
  assert(!memcmp(&shared, zero, sizeof zero));
  init_fn cond_init = (init_fn)lookup("pthread_cond_init");
  one cond_destroy = (one)lookup("pthread_cond_destroy");
  wait_fn cond_wait = (wait_fn)lookup("pthread_cond_wait");
  cond_timed_fn cond_timed = (cond_timed_fn)lookup("pthread_cond_timedwait");
  signal_cond = (one)lookup("pthread_cond_signal");
  assert(cond_init && cond_destroy && cond_wait && cond_timed && signal_cond);
  assert(!cond_init(&condition, NULL));
  const unsigned char cond_zero[48] = {0};
  assert(!memcmp(&condition, cond_zero, sizeof condition));
  assert(!lock_mutex(&shared));
  assert(!pthread_create(&workers[0], NULL, signal_ready, NULL));
  while (!ready)
    assert(!cond_wait(&condition, &shared));
  clock_gettime(CLOCK_REALTIME, &deadline);
  --deadline.tv_sec;
  assert(cond_timed(&condition, &shared, &deadline) == 110);
  assert(!unlock_mutex(&shared));
  assert(!pthread_join(workers[0], NULL));
  assert(!memcmp(&condition, cond_zero, sizeof condition));
  android_cond serialized_cond = condition;
  assert(!cond_destroy(&condition));
  assert(!signal_cond(&serialized_cond));
  assert(!cond_destroy(&serialized_cond));
  struct {
    uint32_t before;
    unsigned char object[48];
    uint32_t after;
  } guarded_cond = {.before = 0xdeadbeef, .after = 0xfeedface};
  assert(!cond_init(guarded_cond.object, NULL));
  assert(!cond_destroy(guarded_cond.object));
  assert(guarded_cond.before == 0xdeadbeef && guarded_cond.after == 0xfeedface);
  LOAD(one, pthread_condattr_init);
  LOAD(one, pthread_condattr_destroy);
  LOAD(attr_type_fn, pthread_condattr_setclock);
  clockwait_fn cond_clockwait = (clockwait_fn)lookup("pthread_cond_clockwait");
  assert(cond_clockwait);
  void *cond_attr = NULL;
  assert(!pthread_condattr_init(&cond_attr));
  assert(!pthread_condattr_setclock(&cond_attr, 1));
  assert(pthread_condattr_setclock(&cond_attr, 2) == 22);
  assert(!cond_init(&condition, &cond_attr));
  assert(condition.words[0] == 2);
  assert(!pthread_condattr_destroy(&cond_attr));
  assert(!lock_mutex(&shared));
  clock_gettime(CLOCK_MONOTONIC, &deadline);
  deadline.tv_nsec += 20000000;
  if (deadline.tv_nsec >= 1000000000) {
    ++deadline.tv_sec;
    deadline.tv_nsec -= 1000000000;
  }
  struct timespec begin, end;
  clock_gettime(CLOCK_MONOTONIC, &begin);
  assert(cond_timed(&condition, &shared, &deadline) == 110);
  clock_gettime(CLOCK_MONOTONIC, &end);
  assert((end.tv_sec - begin.tv_sec) * 1000000000LL + end.tv_nsec -
             begin.tv_nsec >=
         10000000);
  assert(cond_clockwait(&condition, &shared, 2, &deadline) == 22);
  assert(!unlock_mutex(&shared));
  assert(!cond_destroy(&condition));
  assert(!pthread_mutex_destroy(&shared));
  void *attr = NULL;
  LOAD(one, pthread_mutexattr_init);
  LOAD(one, pthread_mutexattr_destroy);
  LOAD(attr_type_fn, pthread_mutexattr_settype);
  assert(!pthread_mutexattr_init(&attr));
  assert(!pthread_mutexattr_settype(&attr, 1));
  android_mutex recursive = {0};
  assert(!pthread_mutex_init(&recursive, &attr));
  assert(recursive.words[0] == 0x4000);
  assert(!lock_mutex(&recursive));
  assert(!lock_mutex(&recursive));
  assert(!unlock_mutex(&recursive));
  assert(!unlock_mutex(&recursive));
  assert(!pthread_mutex_destroy(&recursive));
  assert(!pthread_mutexattr_destroy(&attr));
  LOAD(attr_type_fn, pthread_mutexattr_setpshared);
  LOAD(attr_type_fn, pthread_condattr_setpshared);
  assert(!pthread_mutexattr_init(&attr));
  int shared_result = pthread_mutexattr_setpshared(&attr, 1);
  assert(shared_result == 0 || shared_result == 95);
  if (!shared_result)
    assert(pthread_mutex_init(&recursive, &attr) == 95);
  assert(!pthread_mutexattr_destroy(&attr));
  assert(!pthread_condattr_init(&cond_attr));
  shared_result = pthread_condattr_setpshared(&cond_attr, 1);
  assert(shared_result == 0 || shared_result == 95);
  if (!shared_result)
    assert(cond_init(&condition, &cond_attr) == 95);
  assert(!pthread_condattr_destroy(&cond_attr));
  puts("Android mutex/condition ABI: pointer-free bytes, serialized copies, "
       "4-byte alignment, 200000 synchronized updates, recursive locks, "
       "condition handoff, monotonic deadlines and Linux timeout codes passed");
  return 0;
}
