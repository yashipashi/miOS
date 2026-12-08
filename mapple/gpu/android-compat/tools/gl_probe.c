// SPDX-License-Identifier: GPL-3.0-or-later
// M2 check: load the stock GL stack (libEGL_mtk, libGLESv2_mtk, libGLESv1_CM_mtk -> libIMGegl, libsrv_um, ...) and
// call eglGetDisplay / eglInitialize until the first kernel dependency.
#include <stdio.h>
#include "acompat.h"
extern void *android_dlopen(const char *filename, int flag);
extern void *android_dlsym(void *handle, const char *symbol);
extern const char *android_dlerror(void);

int main(int argc, char **argv)
{
	acompat_install_crash_handler();
	acompat_install_hooks();
	setvbuf(stdout, NULL, _IONBF, 0);
	static const char *libs[] = { "libEGL_mtk.so", "libGLESv2_mtk.so", "libGLESv1_CM_mtk.so" };
	void *egl = NULL;
	for (int i = 0; i < 3; i++) {
		void *h = android_dlopen(libs[i], 2);
		printf("%s: dlopen %s %s\n", h ? "OK" : "FAIL", libs[i], h ? "" : android_dlerror());
		if (!h)
			return 1;
		if (i == 0)
			egl = h;
	}
	void *(*getdpy)(void *) = android_dlsym(egl, "eglGetDisplay");
	unsigned (*init)(void *, int *, int *) = android_dlsym(egl, "eglInitialize");
	const char *(*qs)(void *, int) = android_dlsym(egl, "eglQueryString");
	printf("eglGetDisplay %p eglInitialize %p\n", (void *)getdpy, (void *)init);
	if (argc > 1 && argv[1][0] == 'n')
		return 0;
	void *dpy = getdpy ? getdpy(NULL) : NULL;
	printf("%s: eglGetDisplay(EGL_DEFAULT_DISPLAY) = %p\n", dpy ? "OK" : "FAIL", dpy);
	int maj = 0, min = 0;
	unsigned ok = init && dpy ? init(dpy, &maj, &min) : 0;
	printf("%s: eglInitialize = %u (EGL %d.%d)\n", ok ? "OK" : "FAIL", ok, maj, min);
	if (ok && qs)
		printf("EGL_VENDOR '%s' EGL_VERSION '%s'\n", qs(dpy, 0x3053), qs(dpy, 0x3054));
	dev_report();
	return 0;
}
