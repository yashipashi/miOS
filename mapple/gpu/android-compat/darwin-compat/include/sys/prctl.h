// mapple android-compat (Darwin): prctl() does not exist; the linker only names anonymous VMAs with it.
#pragma once
#define PR_SET_VMA 0x53564d41
#define PR_SET_VMA_ANON_NAME 0
#define PR_SET_DUMPABLE 4
#define PR_GET_DUMPABLE 3
static inline int prctl(int o, ...) { (void)o; return -1; }
