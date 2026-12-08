#pragma once
#include <stdio.h>
static inline size_t __fbufsize(FILE *f) { (void)f; return 0; }
static inline int __fpending(FILE *f) { (void)f; return 0; }
static inline void __fpurge(FILE *f) { fpurge(f); }
