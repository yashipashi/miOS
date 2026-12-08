// SPDX-License-Identifier: GPL-3.0-or-later
// Stand-ins for the Android system and MediaTek helper libraries that the PowerVR userland imports but that are
// not loaded as ELF: liblog, libnativewindow (AHardwareBuffer), libsync, libEGL (eglGetProcAddress), libutils
// (android::CallStack), MediaTek libgpud / libgpu_aux / libged / libgralloc_extra. Everything here is either a
// faithful small implementation (logging, sync_wait on our fence fds) or an explicit "not available" that the
// vendor code already handles (gpud disabled, no AUX conversion). Native AHardwareBuffer allocation and
// retained-surface imports are implemented separately in native_image.c.
#include <errno.h>
#include <sys/ioctl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "acompat.h"

// ---------------------------------------------------------------- liblog
static const char *prio_name(int p)
{
	static const char *n[] = { "?", "?", "V", "D", "I", "W", "E", "F", "S" };
	return p >= 0 && p <= 8 ? n[p] : "?";
}
int bionic_android_log_vprint_p(int prio, const char *tag, const char *fmt, aapcs_va_list *ap)
{
	static int min_prio = -1;
	if (min_prio < 0) {
		const char *e = getenv("ACOMPAT_LOG_PRIO");   // default: warnings and errors only
		min_prio = e ? atoi(e) : 5;
	}
	if (prio < min_prio)
		return 0;
	char buf[1024];
	aapcs_va_list c = *ap;
	bionic_vsnprintf_impl(buf, sizeof(buf), fmt, &c);
	fprintf(stderr, "[android %s/%s] %s\n", prio_name(prio), tag ? tag : "", buf);
	return 1;
}
int bionic_android_log_write(int prio, const char *tag, const char *msg)
{
	fprintf(stderr, "[android %s/%s] %s\n", prio_name(prio), tag ? tag : "", msg);
	return 1;
}
int bionic_android_log_is_loggable(int prio, const char *tag, int def) { (void)tag; (void)def; return prio >= 5; }

// Native AHardwareBuffer objects are implemented in native_image.c.

// ---------------------------------------------------------------- libsync
int bionic_sync_wait(int fd, int timeout_ms)
{
	if (fd < 0) { errno = EINVAL; return -1; }
	struct pollfd p = { fd, POLLIN, 0 };
	int result;
	do {
		result = poll(&p, 1, timeout_ms);
	} while (result < 0 && (errno == EINTR || errno == EAGAIN));
	if (result < 0) { set_bionic_errno_from_darwin(); return -1; }
	if (!result) { errno = 62; return -1; } /* Linux ETIME */
	if (p.revents & (POLLERR | POLLNVAL)) { errno = EINVAL; return -1; }
	return 0;
}

int bionic_sync_merge(const char *name, int fd1, int fd2)
{
	/* Android's current sync_file UAPI. Both input fences participate in a
	 * successful merge. A descriptor without that operation returns its error. */
	struct sync_merge_data {
		char name[32];
		int32_t fd2, fence;
		uint32_t flags, pad;
	} data = { .fd2 = fd2, .fence = -1 };
	if (!name || fd1 < 0 || fd2 < 0) { errno = EINVAL; return -1; }
	strlcpy(data.name, name, sizeof(data.name));
	_Static_assert(sizeof(data) == 48, "Android sync_file merge ABI");
	unsigned long cmd = _IOWR('>', 3, struct sync_merge_data);
	bool handled;
	int result = dev_ioctl(fd1, cmd, &data, &handled);
	if (!handled) {
		result = ioctl(fd1, cmd, &data);
		if (result < 0) set_bionic_errno_from_darwin();
	}
	return result < 0 ? -1 : data.fence;
}

// ---------------------------------------------------------------- libEGL
void *bionic_eglGetProcAddress(const char *name) { ADBG("eglGetProcAddress(%s) = NULL", name); return NULL; }

// ---------------------------------------------------------------- libutils: android::CallStack
void bionic_CallStack_ctor(void *self, const char *logtag, int ignoreDepth) { (void)self; (void)logtag; (void)ignoreDepth; }
void bionic_CallStack_dtor(void *self) { (void)self; }

// ---------------------------------------------------------------- MediaTek libgpud (GPU debug daemon: disabled)
long bionic_g_gpud_context[64];
// The GL entry points gate every gpud hook on g_gpud_context: byte 0 = enabled, int at +4 = initialized (else they
// call gpudInitialize() on every call). Mark it initialized and disabled.
int bionic_gpudInitialize(void) { ((int *)bionic_g_gpud_context)[1] = 1; return 0; }
int bionic_gpudIsEnabled(void) { return 0; }
long bionic_gpud_noop(void) { return 0; }

// ---------------------------------------------------------------- MediaTek libgpu_aux (AUX/AFBC conversion: off)
long bionic_gpuaux_noop(void) { return 0; }

// ---------------------------------------------------------------- libged / libgralloc_extra (EGL side only)
long bionic_mtk_noop(void) { return 0; }
long bionic_mtk_fail(void) { return -1; }

// ---------------------------------------------------------------- system properties
// libhybris's property cache (legacy_properties: $HYBRIS_BUILD_PROP, the vendor build.prop) answers first; a few
// runtime properties that only init would set are filled in here. PROP_VALUE_MAX is 92.
extern int my_property_get(const char *key, char *value, const char *default_value);
int bionic___system_property_get(const char *name, char *value)
{
	static const struct { const char *k, *v; } fallback[] = {
		{ "ro.hardware.vulkan", "mtk" }, { "ro.board.platform", "mt6855" }, { "ro.hardware", "mt6855" },
		{ "ro.build.version.sdk", "34" }, { "ro.vendor.build.version.sdk", "34" }, { "ro.product.cpu.abi", "arm64-v8a" },
	};
	value[0] = 0;
	int n = my_property_get(name, value, NULL);
	if (n <= 0) {
		for (unsigned i = 0; i < sizeof(fallback) / sizeof(fallback[0]); i++)
			if (!strcmp(fallback[i].k, name)) {
				snprintf(value, 92, "%s", fallback[i].v);
				n = (int)strlen(value);
			}
	}
	ATRACE("property %s = '%s'", name, n > 0 ? value : "");
	return n > 0 ? n : 0;
}

// ---------------------------------------------------------------- libPVRMtkutils (MediaTek glue in the PowerVR DDK)
// Served here instead of loading the ELF: its 16 KiB page 0x4000 holds both code and writable .data, which would
// need an RWX mapping (refused by macOS; on the phone a kernel policy question, see DESIGN.md). The five entry
// points the GPU closure uses are trivial.
int bionic_MTKLogPrintf_p(int level, const char *tag, const char *file, int line, const char *fmt, aapcs_va_list *ap)
{
	char buf[256];
	aapcs_va_list c = *ap;
	int n = bionic_vsnprintf_impl(buf, sizeof(buf), fmt, &c);
	if (level >= 3 || acompat_verbose > 0)   // stock maps level < 4 to ANDROID_LOG_(level + 2)
		fprintf(stderr, "[mtk %d/%s] %s:%d %s\n", level, tag ? tag : "", file ? file : "", line, buf);
	return n;
}
int bionic_MTK_IsLowRamDevice(void) { return 0; }
int bionic_MTK_Is512RamDevice(void) { return 0; }
int bionic_MTK_IsVKAUXEnabled(void) { return 0; }

// ---------------------------------------------------------------- GL closure (libIMGegl, libGLESv2_mtk, libGLESv1_CM_mtk)
#include <math.h>
#include <zlib.h>
const char *bionic_MTKGetProcessName(void) { return getprogname(); }
char *bionic___strchr_chk(const char *s, int c, size_t slen) { (void)slen; return strchr(s, c); }
void bionic_sincosf(float x, float *s, float *c) { *s = sinf(x); *c = cosf(x); }
void *bionic_sync_file_info(int fd) { (void)fd; errno = 38; return NULL; }
// zlib: identical ABI (uLong is 64-bit on both); libz is part of the iOS/macOS SDKs
unsigned long bionic_compressBound(unsigned long n) { return compressBound(n); }
int bionic_compress2(unsigned char *d, unsigned long *dl, const unsigned char *s, unsigned long sl, int lvl)
{
	return compress2(d, dl, s, sl, lvl);
}
int bionic_uncompress(unsigned char *d, unsigned long *dl, const unsigned char *s, unsigned long sl)
{
	return uncompress(d, dl, s, sl);
}
