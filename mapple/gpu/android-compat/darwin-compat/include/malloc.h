#pragma once
#include <malloc/malloc.h>
#include <stdlib.h>
static inline void *memalign(size_t a, size_t n) { void *p = 0; return posix_memalign(&p, a < sizeof(void*) ? sizeof(void*) : a, n) ? 0 : p; }
static inline void *pvalloc(size_t n) { return valloc(n); }
static inline size_t malloc_usable_size(const void *p) { return malloc_size(p); }
