// mapple android-compat (Darwin): there is no ELF auxiliary vector in a Mach-O process.
#pragma once
#include <unistd.h>
#define AT_NULL 0
#define AT_PHDR 3
#define AT_PHNUM 5
#define AT_PAGESZ 6
#define AT_BASE 7
#define AT_ENTRY 9
#define AT_HWCAP 16
#define AT_SECURE 23
#define AT_RANDOM 25
#define AT_HWCAP2 26
static inline unsigned long getauxval(unsigned long t) { return t == AT_PAGESZ ? (unsigned long)getpagesize() : 0; }
