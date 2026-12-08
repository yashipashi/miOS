// SPDX-License-Identifier: GPL-3.0-or-later
// Darwin mutexes live outside Android objects. Inserting a host pointer in an
// Android pthread_mutex_t polluted Vulkan cache data with process-local
// addresses.
#include "acompat.h"
#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

extern pthread_mutexattr_t *mapple_real_mutexattr(const void *);
extern int pthread_mutex_timedlock(pthread_mutex_t *, const struct timespec *);
enum {
  BUCKETS = 1024,
  ANDROID_MUTEX_BYTES = 40,
  RECURSIVE = 0x4000,
  ERRORCHECK = 0x8000
};
struct mutex_entry {
  const void *address;
  pthread_mutex_t mutex;
  struct mutex_entry *next;
};
static pthread_mutex_t entries_lock = PTHREAD_MUTEX_INITIALIZER;
static struct mutex_entry *entries[BUCKETS];
static struct mutex_entry **find_entry(const void *address) {
  struct mutex_entry **at = &entries[((uintptr_t)address >> 3) % BUCKETS];
  while (*at && (*at)->address != address)
    at = &(*at)->next;
  return at;
}
static struct mutex_entry *make_entry(const void *address,
                                      const pthread_mutexattr_t *attr) {
  struct mutex_entry *entry = calloc(1, sizeof *entry);
  if (!entry) {
    errno = ENOMEM;
    return NULL;
  }
  int result = pthread_mutex_init(&entry->mutex, attr);
  if (result) {
    free(entry);
    errno = result;
    return NULL;
  }
  entry->address = address;
  return entry;
}
// Used by libhybris's condition waits too: they must release/reacquire the same
// native mutex that the ordinary Android lock/unlock entry points use.
pthread_mutex_t *mapple_bionic_mutex_real(const void *address) {
  if (!address) {
    errno = EINVAL;
    return NULL;
  }
  pthread_mutex_lock(&entries_lock);
  struct mutex_entry **at = find_entry(address);
  if (!*at) {
    uint32_t state;
    memcpy(&state, address, sizeof state);
    if (state & ~(RECURSIVE | ERRORCHECK)) {
      pthread_mutex_unlock(&entries_lock);
      errno = EINVAL;
      return NULL;
    }
    pthread_mutexattr_t attr;
    pthread_mutexattr_init(&attr);
    if (state & RECURSIVE)
      pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_RECURSIVE);
    else if (state & ERRORCHECK)
      pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_ERRORCHECK);
    *at = make_entry(address, &attr);
    pthread_mutexattr_destroy(&attr);
  }
  pthread_mutex_t *result = *at ? &(*at)->mutex : NULL;
  pthread_mutex_unlock(&entries_lock);
  return result;
}
int bionic_pthread_mutex_init(void *address, const void *android_attr) {
  if (!address)
    return 22;
  const pthread_mutexattr_t *attr = mapple_real_mutexattr(android_attr);
  int type = PTHREAD_MUTEX_NORMAL, shared = PTHREAD_PROCESS_PRIVATE;
  if (attr) {
    int result = pthread_mutexattr_gettype(attr, &type);
    if (result)
      return xlat_errno_d2l(result);
    result = pthread_mutexattr_getpshared(attr, &shared);
    if (result)
      return xlat_errno_d2l(result);
  }
  if (shared != PTHREAD_PROCESS_PRIVATE)
    return 95;
  struct mutex_entry *entry = make_entry(address, attr);
  if (!entry)
    return xlat_errno_d2l(errno);
  pthread_mutex_lock(&entries_lock);
  struct mutex_entry **at = find_entry(address);
  if (*at) {
    pthread_mutex_unlock(&entries_lock);
    pthread_mutex_destroy(&entry->mutex);
    free(entry);
    return 16;
  }
  // LP64 Android pthread_mutex_t is 40 bytes. Preserve its initializer/type,
  // with no Darwin pointer or native lock state exposed in these bytes.
  memset(address, 0, ANDROID_MUTEX_BYTES);
  const uint32_t state = type == PTHREAD_MUTEX_RECURSIVE    ? RECURSIVE
                         : type == PTHREAD_MUTEX_ERRORCHECK ? ERRORCHECK
                                                            : 0;
  memcpy(address, &state, sizeof state);
  *at = entry;
  pthread_mutex_unlock(&entries_lock);
  return 0;
}
int bionic_pthread_mutex_destroy(void *address) {
  if (!address)
    return 22;
  pthread_mutex_lock(&entries_lock);
  struct mutex_entry **at = find_entry(address);
  if (!*at) {
    pthread_mutex_unlock(&entries_lock);
    return 0;
  }
  struct mutex_entry *entry = *at;
  int result = pthread_mutex_destroy(&entry->mutex);
  if (!result) {
    *at = entry->next;
    free(entry);
  }
  pthread_mutex_unlock(&entries_lock);
  return xlat_errno_d2l(result);
}
#define MUTEX_CALL(NAME)                                                       \
  int bionic_##NAME(void *address) {                                           \
    pthread_mutex_t *mutex = mapple_bionic_mutex_real(address);                \
    return mutex ? xlat_errno_d2l(NAME(mutex)) : xlat_errno_d2l(errno);        \
  }
MUTEX_CALL(pthread_mutex_lock)
MUTEX_CALL(pthread_mutex_trylock)
MUTEX_CALL(pthread_mutex_unlock)
int bionic_pthread_mutex_timedlock(void *address,
                                   const struct timespec *deadline) {
  pthread_mutex_t *mutex = mapple_bionic_mutex_real(address);
  return mutex ? xlat_errno_d2l(pthread_mutex_timedlock(mutex, deadline))
               : xlat_errno_d2l(errno);
}
int bionic_pthread_mutex_lock_timeout_np(void *address, unsigned milliseconds) {
  struct timespec deadline;
  clock_gettime(CLOCK_REALTIME, &deadline);
  deadline.tv_sec += milliseconds / 1000;
  deadline.tv_nsec += (milliseconds % 1000) * 1000000L;
  if (deadline.tv_nsec >= 1000000000L) {
    ++deadline.tv_sec;
    deadline.tv_nsec -= 1000000000L;
  }
  return bionic_pthread_mutex_timedlock(address, &deadline);
}
