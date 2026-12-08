// SPDX-License-Identifier: GPL-3.0-or-later
// M2 check: C++ exceptions thrown and caught in ELF code, also across a Darwin callback frame.
#include <stdio.h>
#include "acompat.h"
extern void *android_dlopen(const char *filename, int flag);
extern void *android_dlsym(void *handle, const char *symbol);
extern const char *android_dlerror(void);

static int (*thrower)(int);
static __attribute__((noinline)) int darwin_cb(int v)
{
	int r = thrower(v);   // never returns: the ELF exception unwinds through this Mach-O frame
	printf("unreachable %d\n", r);
	return -1;
}

int main(int argc, char **argv)
{
	acompat_install_crash_handler();
	acompat_install_hooks();
	void *h = android_dlopen(argc > 1 ? argv[1] : "libmapple_ehtest.so", 2);
	if (!h) {
		printf("FAIL: %s\n", android_dlerror());
		return 1;
	}
	int (*local)(int) = android_dlsym(h, "mapple_eh_local");
	int (*cross)(int (*)(int), int) = android_dlsym(h, "mapple_eh_cross");
	thrower = android_dlsym(h, "mapple_eh_thrower");
	int a = local(20);
	printf("%s: throw/catch inside ELF: %d (expect 41)\n", a == 41 ? "OK" : "FAIL", a);
	int b = cross(darwin_cb, 5);
	printf("%s: throw in ELF, through a Darwin frame, catch in ELF: %d (expect 105)\n", b == 105 ? "OK" : "FAIL", b);
	return !(a == 41 && b == 105);
}
