// SPDX-License-Identifier: GPL-3.0-or-later
// Keep Darwin condition state out of serializable Android LP64 objects.
#include "acompat.h"
#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

extern pthread_mutex_t *mapple_bionic_mutex_real(const void *);
extern pthread_condattr_t *mapple_real_condattr(const void *);
extern int mapple_condattr_clock(const void *);
enum { BUCKETS = 1024, ANDROID_COND_BYTES = 48 };
struct cond_entry {
  const void *address;
  pthread_cond_t cond;
  struct cond_entry *next;
};
static pthread_mutex_t entries_lock = PTHREAD_MUTEX_INITIALIZER;
static struct cond_entry *entries[BUCKETS];
static struct cond_entry **find_entry(const void *address) {
  struct cond_entry **at = &entries[((uintptr_t)address >> 2) % BUCKETS];
  while (*at && (*at)->address != address)
    at = &(*at)->next;
  return at;
}
static struct cond_entry *make_entry(const void *address,
                                     const pthread_condattr_t *attr) {
  struct cond_entry *entry = calloc(1, sizeof *entry);
  if (!entry) {
    errno = ENOMEM;
    return NULL;
  }
  int result = pthread_cond_init(&entry->cond, attr);
  if (result) {
    free(entry);
    errno = result;
    return NULL;
  }
  entry->address = address;
  return entry;
}
static pthread_cond_t *real_cond(const void *address) {
  if (!address) {
    errno = EINVAL;
    return NULL;
  }
  pthread_mutex_lock(&entries_lock);
  struct cond_entry **at = find_entry(address);
  if (!*at) {
    uint32_t state;
    memcpy(&state, address, sizeof state);
    if (state & ~2u) {
      pthread_mutex_unlock(&entries_lock);
      errno = EINVAL;
      return NULL;
    }
    *at = make_entry(address, NULL);
  }
  pthread_cond_t *result = *at ? &(*at)->cond : NULL;
  pthread_mutex_unlock(&entries_lock);
  return result;
}
int bionic_pthread_cond_init(void *address, const void *android_attr) {
  if (!address)
    return 22;
  const pthread_condattr_t *attr = mapple_real_condattr(android_attr);
  int shared = PTHREAD_PROCESS_PRIVATE;
  if (attr) {
    int result = pthread_condattr_getpshared(attr, &shared);
    if (result)
      return xlat_errno_d2l(result);
  }
  if (shared != PTHREAD_PROCESS_PRIVATE)
    return 95;
  struct cond_entry *entry = make_entry(address, attr);
  if (!entry)
    return xlat_errno_d2l(errno);
  pthread_mutex_lock(&entries_lock);
  struct cond_entry **at = find_entry(address);
  if (*at) {
    pthread_mutex_unlock(&entries_lock);
    pthread_cond_destroy(&entry->cond);
    free(entry);
    return 16;
  }
  memset(address, 0, ANDROID_COND_BYTES);
  const uint32_t state = mapple_condattr_clock(android_attr) ? 2 : 0;
  memcpy(address, &state, sizeof state);
  *at = entry;
  pthread_mutex_unlock(&entries_lock);
  return 0;
}
int bionic_pthread_cond_destroy(void *address) {
  if (!address)
    return 22;
  pthread_mutex_lock(&entries_lock);
  struct cond_entry **at = find_entry(address);
  if (!*at) {
    pthread_mutex_unlock(&entries_lock);
    return 0;
  }
  struct cond_entry *entry = *at;
  int result = pthread_cond_destroy(&entry->cond);
  if (!result) {
    *at = entry->next;
    free(entry);
  }
  pthread_mutex_unlock(&entries_lock);
  return xlat_errno_d2l(result);
}
#define COND_CALL(NAME)                                                        \
  int bionic_##NAME(void *address) {                                           \
    pthread_cond_t *cond = real_cond(address);                                 \
    return cond ? xlat_errno_d2l(NAME(cond)) : xlat_errno_d2l(errno);          \
  }
COND_CALL(pthread_cond_signal)
COND_CALL(pthread_cond_broadcast)
int bionic_pthread_cond_wait(void *address, void *mutex_address) {
  pthread_cond_t *cond = real_cond(address);
  if (!cond)
    return xlat_errno_d2l(errno);
  pthread_mutex_t *mutex = mapple_bionic_mutex_real(mutex_address);
  if (!mutex)
    return xlat_errno_d2l(errno);
  return xlat_errno_d2l(pthread_cond_wait(cond, mutex));
}
int bionic_pthread_cond_timedwait_relative_np(void *address,
                                              void *mutex_address,
                                              const struct timespec *relative) {
  if (!relative || relative->tv_nsec < 0 || relative->tv_nsec >= 1000000000L)
    return 22;
  pthread_cond_t *cond = real_cond(address);
  if (!cond)
    return xlat_errno_d2l(errno);
  pthread_mutex_t *mutex = mapple_bionic_mutex_real(mutex_address);
  if (!mutex)
    return xlat_errno_d2l(errno);
  struct timespec timeout = *relative;
  if (timeout.tv_sec < 0)
    timeout = (struct timespec){0, 0};
  return xlat_errno_d2l(
      pthread_cond_timedwait_relative_np(cond, mutex, &timeout));
}
int bionic_pthread_cond_clockwait(void *address, void *mutex_address, int clock,
                                  const struct timespec *deadline) {
  if ((clock != 0 && clock != 1) || !deadline || deadline->tv_nsec < 0 ||
      deadline->tv_nsec >= 1000000000L)
    return 22;
  struct timespec now;
  clock_gettime(clock ? CLOCK_MONOTONIC : CLOCK_REALTIME, &now);
  struct timespec relative = {deadline->tv_sec - now.tv_sec,
                              deadline->tv_nsec - now.tv_nsec};
  if (relative.tv_nsec < 0) {
    --relative.tv_sec;
    relative.tv_nsec += 1000000000L;
  }
  return bionic_pthread_cond_timedwait_relative_np(address, mutex_address,
                                                   &relative);
}
int bionic_pthread_cond_timedwait(void *address, void *mutex,
                                  const struct timespec *deadline) {
  if (!address)
    return 22;
  uint32_t state;
  memcpy(&state, address, sizeof state);
  return bionic_pthread_cond_clockwait(address, mutex, (state & 2u) != 0,
                                       deadline);
}
int bionic_pthread_cond_timedwait_monotonic_np(
    void *address, void *mutex, const struct timespec *deadline) {
  return bionic_pthread_cond_clockwait(address, mutex, 1, deadline);
}
