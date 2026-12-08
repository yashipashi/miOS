/* mapple: kernel-only <stdio.h> for the DDK translation units: only the printf family libkern has. */
#ifndef PVR_XNU_STDIO_H
#define PVR_XNU_STDIO_H
#include <stddef.h>
#include <stdarg.h>
int printf(const char *, ...);
int snprintf(char *, size_t, const char *, ...);
int vsnprintf(char *, size_t, const char *, va_list);
#endif
