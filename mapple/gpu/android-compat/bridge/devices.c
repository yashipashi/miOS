// SPDX-License-Identifier: GPL-3.0-or-later
// Android path namespace and the GPU device bridge.
//
// Paths: /vendor, /system, /odm, /apex, /data are looked up under $ACOMPAT_ROOT (a host directory laid out like
// an Android root). /proc/self/{cmdline,task/N/comm} are synthesized. Opens of the PowerVR nodes go to a device
// backend chosen by $ACOMPAT_DEVICE:
//   none (default)  ENOENT, as on a system without the pvrsrvkm driver
//   mock            answers the DRM handshake (DRM_IOCTL_VERSION / SET_VERSION) like the DDK 1.15 km and logs
//                   every PVR services bridge call (DRM_IOCTL_PVR_SRVKM_CMD) before failing it: the trace shows
//                   exactly what the userland asks of the kernel first
//   km              (host only) the pvrsrvkm port linked into the process (hwvk_probe_km: gpu/pvr/host objects, the
//                   hardware stubbed, connect-only): the same ioctls as xnu, to debug the userland<->km path on macOS
//   xnu             (M3) the real nodes published by the XNU port of pvrsrvkm: /dev/dri/renderD128, /dev/pvr_sync,
//                   ioctls passed through with the Linux->BSD request translation, mmap as MAPPLE_PVR_MMAP
//                   (DEVICE-INTERFACE.md; km: kernel/mediatek/common/gpu/pvr, mapple/gpu/powervr/KM-PORT.md)
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <unistd.h>

#include "acompat.h"

enum dev_kind { DEV_NONE, DEV_PVR_DRM, DEV_PVR_SYNC };

// the in-process km (backend "km"): resolved from the executable when hwvk_probe_km links it in
extern int PVRXnuDriverInit(int skip_fw_boot) __attribute__((weak_import));
extern int PVRXnuOpen(void **file_priv) __attribute__((weak_import));
extern void PVRXnuClose(void *file_priv) __attribute__((weak_import));
extern int PVRXnuIoctl(void *file_priv, unsigned long cmd, void *arg) __attribute__((weak_import));
extern int pvr_host_timeline_open(int *fd) __attribute__((weak_import));
extern int pvr_host_timeline_ioctl(int fd, unsigned long cmd, void *arg) __attribute__((weak_import));
extern int pvr_host_fence_ioctl(int fd, unsigned long cmd, void *arg) __attribute__((weak_import));
extern void PVRXnuSetTrace(int on) __attribute__((weak_import));
static void *g_km_priv[4096];
static int km_open(enum dev_kind kind)
{
	static int inited = -1;
	if (!PVRXnuDriverInit) {
		ALOG("kernel: backend km needs hwvk_probe_km (the km linked in)");
		errno = 19;
		return -1;
	}
	if (inited < 0 && getenv("ACOMPAT_KM_TRACE"))
		PVRXnuSetTrace(1);
	if (inited < 0)
		/* 0 fw, 1 connect-only, 2 init without fw (needs rgx.fw/rgx.sh: PVR_FW_DIR); default 2 when PVR_FW_DIR is set */
		inited = PVRXnuDriverInit(getenv("ACOMPAT_KM_MODE") ? atoi(getenv("ACOMPAT_KM_MODE")) : getenv("PVR_FW_DIR") ? 2 : 1);
	if (inited != 0) {
		errno = inited;
		return -1;
	}
	int fd;
	if (kind == DEV_PVR_SYNC) {
		int error = pvr_host_timeline_open ? pvr_host_timeline_open(&fd) : ENOTSUP;
		if (error) {
			errno = error;
			return -1;
		}
		return fd;
	}
	fd = open("/dev/null", O_RDWR | O_CLOEXEC);
	if (fd < 0) return -1;
	if (fd >= 4096) {
		close(fd);
		errno = EMFILE;
		return -1;
	}
	int e = PVRXnuOpen(&g_km_priv[fd]);
	if (e) {
		close(fd);
		errno = e;
		return -1;
	}
	return fd;
}
static enum dev_kind g_fds[4096];
static const char *g_backend;
static unsigned g_drm_opens, g_srvkm_calls, g_sync_opens;
static char g_first_kernel_need[256];

static const char *backend(void)
{
	if (!g_backend) {
		g_backend = getenv("ACOMPAT_DEVICE");
		if (!g_backend)
			g_backend = "none";
	}
	return g_backend;
}

const char *vfs_translate(const char *path, char *buf, size_t len)
{
	static const char *prefixes[] = { "/vendor/", "/system/", "/odm/", "/apex/", "/data/", "/product/" };
	const char *root = getenv("ACOMPAT_ROOT");
	if (!root || !path)
		return path;
	if (!strncmp(path, "/system/vendor/", 15)) {   // Android: /system/vendor -> /vendor
		snprintf(buf, len, "%s%s", root, path + 7);
		return buf;
	}
	for (unsigned i = 0; i < sizeof(prefixes) / sizeof(prefixes[0]); i++)
		if (!strncmp(path, prefixes[i], strlen(prefixes[i])) || !strcmp(path, "/vendor") || !strcmp(path, "/system")) {
			snprintf(buf, len, "%s%s", root, path);
			return buf;
		}
	return path;
}

static int synth_fd(const char *content, size_t n)
{
	int p[2];
	if (pipe(p) != 0)
		return -1;
	if (write(p[1], content, n) < 0) { /* best effort */ }
	close(p[1]);
	return p[0];
}

static void note_kernel_need(const char *what)
{
	if (!g_first_kernel_need[0])
		snprintf(g_first_kernel_need, sizeof(g_first_kernel_need), "%s", what);
}

int vfs_open(const char *path, int lflags, int mode)
{
	if (!strcmp(path, "/proc/self/cmdline")) {
		const char *n = getprogname();
		return synth_fd(n, strlen(n) + 1);
	}
	if (!strncmp(path, "/proc/self/task/", 16) || !strncmp(path, "/proc/self/comm", 15)) {
		char n[64];
		snprintf(n, sizeof(n), "%.15s\n", getprogname());
		return synth_fd(n, strlen(n));
	}
	enum dev_kind kind = DEV_NONE;
	if (!strncmp(path, "/dev/dri/renderD", 16) || !strncmp(path, "/dev/dri/card", 13))
		kind = DEV_PVR_DRM;
	else if (!strcmp(path, "/dev/pvr_sync"))
		kind = DEV_PVR_SYNC;
	if (kind != DEV_NONE) {
		char what[128];
		snprintf(what, sizeof(what), "open(%s)", path);
		note_kernel_need(what);
		if (kind == DEV_PVR_DRM) g_drm_opens++; else g_sync_opens++;
		const char *b = backend();
		if (g_drm_opens + g_sync_opens <= 2 || acompat_verbose > 0)
			ALOG("kernel: %s [backend %s]", what, b);
		int fd = -1;
		if (!strcmp(b, "mock"))
			fd = open("/dev/null", O_RDWR | O_CLOEXEC);
		else if (!strcmp(b, "xnu"))
			fd = open(path, xlat_oflags_l2d(lflags));
		else if (!strcmp(b, "km"))
			fd = km_open(kind);
		else {
			errno = 2;  // ENOENT: no such device node
			return -1;
		}
		if (fd < 0) {
			errno = xlat_errno_d2l(errno);
			return -1;
		}
		if (fd < 4096)
			g_fds[fd] = kind;
		return fd;
	}
	if (!strncmp(path, "/dev/", 5) || !strncmp(path, "/sys/", 5) || !strncmp(path, "/proc/", 6)) {
		ADBG("open(%s): not provided, ENOENT", path);
		errno = 2;
		return -1;
	}
	char buf[1024];
	int fd = open(vfs_translate(path, buf, sizeof(buf)), xlat_oflags_l2d(lflags), mode);
	if (fd < 0)
		set_bionic_errno_from_darwin();
	return fd;
}

static int g_render_fd = -1;

void dev_close(int fd)
{
	if (fd >= 0 && fd < 4096 && g_km_priv[fd]) {
		PVRXnuClose(g_km_priv[fd]);
		g_km_priv[fd] = NULL;
	}
	if (fd >= 0 && fd < 4096)
		g_fds[fd] = DEV_NONE;
	if (fd == g_render_fd)
		g_render_fd = -1;
}

// ---------------------------------------------------------------- PVR DRM device (DDK 1.15 pvr_drm.h)
#define DRM_IOCTL_VERSION 0xc0406400u
#define DRM_IOCTL_SET_VERSION 0xc0106407u
#define DRM_IOCTL_PVR_SRVKM_CMD 0xc0206440u
struct drm_version {
	int version_major, version_minor, version_patchlevel;
	size_t name_len; char *name;
	size_t date_len; char *date;
	size_t desc_len; char *desc;
};
struct drm_pvr_srvkm_cmd {
	uint32_t bridge_id, bridge_func_id;
	uint64_t in_data_ptr, out_data_ptr;
	uint32_t in_data_size, out_data_size;
};

static const char *bridge_group(unsigned id)
{
	static const char *n[] = { "DEFAULT", "SRVCORE", "SYNC", "RESERVED1", "RESERVED2", "PDUMPCTRL", "MM", "MMPLAT",
				   "CMM", "PDUMPMM", "PDUMP", "DMABUF", "DC", "CACHE", "SMM", "PVRTL", "RI",
				   "VALIDATION", "TUTILS", "DEVICEMEMHISTORY", "HTBUFFER", "DCPLAT", "MMEXTMEM",
				   "SYNCTRACKING", "SYNCFALLBACK", "DI", "DMA" };
	return id < sizeof(n) / sizeof(n[0]) ? n[id] : id >= 128 ? "RGX(device)" : "?";
}
static const char *srvcore_func(unsigned f)
{
	static const char *n[] = { "CONNECT", "DISCONNECT", "ACQUIREGLOBALEVENTOBJECT", "RELEASEGLOBALEVENTOBJECT",
				   "EVENTOBJECTOPEN", "EVENTOBJECTWAIT", "EVENTOBJECTCLOSE", "DUMPDEBUGINFO",
				   "GETDEVCLOCKSPEED", "HWOPTIMEOUT", "ALIGNMENTCHECK", "GETDEVICESTATUS",
				   "GETMULTICOREINFO", "EVENTOBJECTWAITTIMEOUT", "FINDPROCESSMEMSTATS",
				   "ACQUIREINFOPAGE", "RELEASEINFOPAGE" };
	return f < sizeof(n) / sizeof(n[0]) ? n[f] : "?";
}

static void copy_str(char *dst, size_t dlen, size_t *outlen, const char *s)
{
	*outlen = strlen(s);
	if (dst && dlen)
		memcpy(dst, s, dlen < *outlen ? dlen : *outlen);
}

static int mock_drm_ioctl(unsigned long req, void *arg)
{
	switch (req) {
	case DRM_IOCTL_VERSION: {
		struct drm_version *v = arg;
		v->version_major = 1;           // PVRVERSION_MAJ
		v->version_minor = 15;          // PVRVERSION_MIN
		v->version_patchlevel = 6133110; // PVRVERSION_BUILD (matches the vendor userland, see INVENTORY.md)
		copy_str(v->name, v->name_len, &v->name_len, "pvr");
		copy_str(v->date, v->date_len, &v->date_len, "20170530");
		copy_str(v->desc, v->desc_len, &v->desc_len, "PowerVR (mapple mock)");
		ADBG("kernel: DRM_IOCTL_VERSION -> pvr 1.15.6133110");
		return 0;
	}
	case DRM_IOCTL_SET_VERSION:
		ADBG("kernel: DRM_IOCTL_SET_VERSION");
		return 0;
	case DRM_IOCTL_PVR_SRVKM_CMD: {
		struct drm_pvr_srvkm_cmd *c = arg;
		char what[256];
		g_srvkm_calls++;
		if (c->bridge_id == 1)
			snprintf(what, sizeof(what), "PVR_SRVKM_CMD %s/%s (in %u, out %u bytes)", bridge_group(c->bridge_id),
				 srvcore_func(c->bridge_func_id), c->in_data_size, c->out_data_size);
		else
			snprintf(what, sizeof(what), "PVR_SRVKM_CMD %s/func %u (in %u, out %u bytes)",
				 bridge_group(c->bridge_id), c->bridge_func_id, c->in_data_size, c->out_data_size);
		note_kernel_need(what);
		if (g_srvkm_calls <= 16)
			ALOG("kernel: %s", what);
		if (c->bridge_id == 1 && c->bridge_func_id == 0 && c->in_data_size >= 16) {
			const uint32_t *in = (const uint32_t *)(uintptr_t)c->in_data_ptr;
			ALOG("kernel:   CONNECT in: ClientBuildOptions 0x%08x DDKBuild %u DDKVersion 0x%08x (%u.%u) Flags 0x%x",
			     in[0], in[1], in[2], in[2] >> 16, in[2] & 0xffff, in[3]);
		}
		errno = 25;  // ENOTTY: no services server behind the mock
		return -1;
	}
	default:
		ALOG("kernel: unknown DRM ioctl 0x%lx", req);
		errno = 25;
		return -1;
	}
}

static int mock_sync_ioctl(unsigned long req, void *arg)
{
	(void)arg;
	ADBG("kernel: pvr_sync ioctl 0x%lx", req);
	return 0;
}

// Linux ioctl encoding -> BSD (DEVICE-INTERFACE.md §2): _IOWR identical, _IOW/_IOR swap bits 30/31, _IO -> IOC_VOID.
unsigned long xlat_ioctl_l2d(unsigned long req)
{
	unsigned dir = (req >> 30) & 3;   // Linux: 1 write (user->kernel), 2 read
	unsigned long rest = req & 0x3fffffffUL;
	switch (dir) {
	case 0: return rest | 0x20000000UL;      // IOC_VOID
	case 1: return rest | 0x80000000UL;      // IOC_IN
	case 2: return rest | 0x40000000UL;      // IOC_OUT
	default: return rest | 0xc0000000UL;     // IOC_INOUT
	}
}
static bool is_gpu_ioctl_type(unsigned long req)
{
	unsigned type = (req >> 8) & 0xff;
	return type == 'd' || type == 'W' || type == '>';
}

int dev_ioctl(int fd, unsigned long req, void *arg, bool *handled)
{
	*handled = false;
	bool known = fd >= 0 && fd < 4096 && g_fds[fd] != DEV_NONE;
	if (!strcmp(backend(), "km")) {
		unsigned type = (req >> 8) & 0xff;
		unsigned long cmd = xlat_ioctl_l2d(req);
		int e;
		if (type == '>') {
			e = pvr_host_fence_ioctl ? pvr_host_fence_ioctl(fd, cmd, arg) : ENOTSUP;
		} else if (type == 'W') {
			e = pvr_host_timeline_ioctl ? pvr_host_timeline_ioctl(fd, cmd, arg) : ENOTSUP;
		} else if (known && g_fds[fd] == DEV_PVR_DRM) {
			e = PVRXnuIoctl(g_km_priv[fd], cmd, arg);
		} else {
			return 0;
		}
		*handled = true;
		if (e) {
			errno = xlat_errno_d2l(e);
			return -1;
		}
		return 0;
	}
	if (!strcmp(backend(), "xnu")) {
		// km-created fds (sync_file, dma-buf) are not opened through vfs_open: route by request type
		if (!known && !is_gpu_ioctl_type(req))
			return 0;
		*handled = true;
		int r = ioctl(fd, xlat_ioctl_l2d(req), arg);
		// Optional MM bridge diagnostics retain the actual kernel result. These
		// four extended-memory replies all end with the packed 32-bit eError.
		if (acompat_verbose >= 2 && req == DRM_IOCTL_PVR_SRVKM_CMD && arg) {
			const struct drm_pvr_srvkm_cmd *c = arg;
			if (c->bridge_id == 6 && c->bridge_func_id >= 38 && c->bridge_func_id <= 41) {
				uint32_t status = UINT32_MAX;
				if (r == 0 && c->out_data_ptr && c->out_data_size >= 4)
					memcpy(&status, (const char *)(uintptr_t)c->out_data_ptr + c->out_data_size - 4, 4);
				ADBG("MM/%u in=%u out=%u syscall=%d status=%u", c->bridge_func_id,
				     c->in_data_size, c->out_data_size, r, status);
			}
		}
		if (r < 0)
			set_bionic_errno_from_darwin();
		return r;
	}
	if (!known)
		return 0;
	*handled = true;
	return g_fds[fd] == DEV_PVR_DRM ? mock_drm_ioctl(req, arg) : mock_sync_ioctl(req, arg);
}

// ---------------------------------------------------------------- mmap through the km (DEVICE-INTERFACE.md §3)
struct mapple_pvr_mmap {
	int32_t fd;
	uint32_t prot, flags, pad;
	uint64_t offset, length, addr;
};
struct mapple_pvr_munmap { uint64_t addr, length; };
#define MAPPLE_PVR_MMAP   0xC0286441UL  /* BSD _IOWR('d', 0x41, struct mapple_pvr_mmap) */
#define MAPPLE_PVR_MUNMAP 0x80106442UL  /* BSD _IOW('d', 0x42, struct mapple_pvr_munmap) */
_Static_assert(sizeof(struct mapple_pvr_mmap) == 0x28, "mapple_pvr_mmap layout");

static struct { uint64_t addr, len; int fd; } g_maps[1024];   /* fd: the render fd (connection) that mapped it */
static pthread_mutex_t g_map_lock = PTHREAD_MUTEX_INITIALIZER;

static int render_fd(void)
{
	if (g_render_fd < 0)
		for (int i = 0; i < 4096; i++)
			if (g_fds[i] == DEV_PVR_DRM) { g_render_fd = i; break; }
	return g_render_fd;
}

extern int bionic_getpagesize(void);

void *dev_mmap(void *addr, size_t len, int prot, int lflags, int fd, int64_t off, bool *handled)
{
	*handled = false;
	if (fd < 0 || (lflags & 0x20 /* MAP_ANONYMOUS */))
		return NULL;
	bool render = fd < 4096 && g_fds[fd] == DEV_PVR_DRM;
	if (!render) {
		// a km-created dma-buf fd: not a regular file
		struct stat st;
		if (strcmp(backend(), "xnu") || fstat(fd, &st) != 0 || S_ISREG(st.st_mode))
			return NULL;
	}
	*handled = true;
	if (!strcmp(backend(), "km") && render) {
		struct mapple_pvr_mmap m = { -1, (uint32_t)prot, (uint32_t)lflags,
		    bionic_getpagesize() == 4096 ? 12 : 14, (uint64_t)off, len, 0 };
		int e = PVRXnuIoctl(g_km_priv[fd], MAPPLE_PVR_MMAP, &m);
		if (e) {
			errno = xlat_errno_d2l(e);
			return (void *)-1;
		}
		pthread_mutex_lock(&g_map_lock);
		for (int i = 0; i < 1024; i++)
			if (!g_maps[i].len) { g_maps[i].addr = m.addr; g_maps[i].len = len; g_maps[i].fd = fd; break; }
		pthread_mutex_unlock(&g_map_lock);
		return (void *)(uintptr_t)m.addr;
	}
	if (strcmp(backend(), "xnu")) {
		note_kernel_need("mmap of a PMR through the render node");
		ALOG("kernel: mmap(render node, len 0x%zx, PMR offset 0x%llx): needs the km PMR mmap", len, (long long)off);
		errno = 19;  // ENODEV
		return (void *)-1;
	}
	/* a PMR belongs to the connection of the fd it is mapped through; a dma-buf goes through any render fd */
	int rfd = render ? fd : render_fd();
	struct mapple_pvr_mmap m = { render ? -1 : fd, (uint32_t)prot, (uint32_t)lflags,
				     bionic_getpagesize() == 4096 ? 12 : 14, (uint64_t)off, len,
				     (uint64_t)(uintptr_t)addr };
	if (rfd < 0 || ioctl(rfd, MAPPLE_PVR_MMAP, &m) != 0) {
		set_bionic_errno_from_darwin();
		return (void *)-1;
	}
	pthread_mutex_lock(&g_map_lock);
	for (int i = 0; i < 1024; i++)
		if (!g_maps[i].len) { g_maps[i].addr = m.addr; g_maps[i].len = len; g_maps[i].fd = rfd; break; }
	pthread_mutex_unlock(&g_map_lock);
	return (void *)(uintptr_t)m.addr;
}

bool dev_munmap(void *addr, size_t len, int *result)
{
	pthread_mutex_lock(&g_map_lock);
	int hit = -1, mfd = -1;
	for (int i = 0; i < 1024; i++)
		if (g_maps[i].len && g_maps[i].addr == (uint64_t)(uintptr_t)addr) { hit = i; break; }
	if (hit >= 0) {
		mfd = g_maps[hit].fd;
		g_maps[hit].len = 0;
	}
	pthread_mutex_unlock(&g_map_lock);
	if (hit < 0)
		return false;
	struct mapple_pvr_munmap u = { (uint64_t)(uintptr_t)addr, len };
	if (!strcmp(backend(), "km")) {
		int e = PVRXnuIoctl(g_km_priv[mfd], MAPPLE_PVR_MUNMAP, &u);
		*result = e ? -1 : 0;
		if (e)
			errno = xlat_errno_d2l(e);
		return true;
	}
	*result = ioctl(mfd >= 0 ? mfd : render_fd(), MAPPLE_PVR_MUNMAP, &u);
	if (*result < 0)
		set_bionic_errno_from_darwin();
	return true;
}

void dev_report(void)
{
	ALOG("device summary: backend %s, %u render-node opens, %u pvr_sync opens, %u services bridge calls",
	     backend(), g_drm_opens, g_sync_opens, g_srvkm_calls);
	ALOG("first kernel dependency: %s", g_first_kernel_need[0] ? g_first_kernel_need : "(none reached)");
}
