/* Exercise the vendor library's actual Android libsync hooks against the
 * in-process PowerVR DDK. No GPU work or firmware is involved in SW timelines. */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include "acompat.h"
#include "pvr_xnu_uapi.h"

extern int bionic_close(int fd);
extern int bionic_sync_merge(const char *name, int fd1, int fd2);
extern int bionic_sync_wait(int fd, int timeout_ms);

#define REQUIRE(expr) do { if (!(expr)) { fprintf(stderr, "line %d: %s (errno %d)\n", __LINE__, #expr, errno); return 1; } } while (0)

static int submit(int fd, unsigned long request, void *arg)
{
	bool handled = false;
	int result = dev_ioctl(fd, request, arg, &handled);
	return handled ? result : -1;
}

int main(int argc, char **argv)
{
	if (argc == 2 && !strcmp(argv[1], "--unsupported")) {
		setenv("ACOMPAT_DEVICE", "none", 1);
		int p[2];
		REQUIRE(pipe(p) == 0);
		REQUIRE(bionic_sync_merge("ordinary pipe", p[0], p[1]) == -1 && errno == ENOTTY);
		close(p[0]);
		close(p[1]);
		puts("ordinary host pipes reject sync_merge");
		return 0;
	}
	setenv("ACOMPAT_DEVICE", "km", 1);
	setenv("ACOMPAT_KM_MODE", "1", 1);
	int timelines[2], points[2];
	for (int i = 0; i < 2; ++i) {
		int fd = vfs_open("/dev/pvr_sync", 2, 0);
		REQUIRE(fd >= 0);
		timelines[i] = dup(fd);
		REQUIRE(timelines[i] >= 0 && bionic_close(fd) == 0);
		REQUIRE(submit(timelines[i], PVR_XNU_SYNC_IOC_FORCE_SW_ONLY_LINUX, NULL) == 0);
		struct pvr_xnu_sw_create_fence point = { 0 };
		REQUIRE(submit(timelines[i], PVR_XNU_SW_SYNC_IOC_CREATE_FENCE, &point) == 0);
		points[i] = point.fence;
	}
	int ordinary[2];
	REQUIRE(pipe(ordinary) == 0);
	REQUIRE(bionic_sync_merge("invalid second", points[0], ordinary[0]) == -1);
	REQUIRE(bionic_sync_merge("invalid first", ordinary[0], points[0]) == -1);
	close(ordinary[0]);
	close(ordinary[1]);
	int merged = bionic_sync_merge("A and B", points[0], points[1]);
	REQUIRE(merged >= 0 && (fcntl(merged, F_GETFD) & FD_CLOEXEC));
	int nested = bionic_sync_merge("(A and B) and A", merged, points[0]);
	REQUIRE(nested >= 0);

	/* Some libsync versions use the older 40-byte request instead. */
	struct legacy_merge { int32_t fd2; char name[32]; int32_t fence; };
	struct legacy_merge legacy = { .fd2 = points[1], .name = "legacy", .fence = -1 };
	REQUIRE(submit(points[0], _IOWR('>', 1, struct legacy_merge), &legacy) == 0);
	close(points[0]);
	close(points[1]);
	struct pvr_xnu_sw_timeline_advance advanced = { 0 };
	/* Linux _IOR('W', 1, ...) -- the bridge translates it to Darwin _IOR. */
	unsigned long advance = 0x80085701u;
	REQUIRE(submit(timelines[1], advance, &advanced) == 0 && advanced.sync_pt_idx == 1);
	REQUIRE(bionic_sync_wait(merged, 0) == -1 && errno == 62);
	REQUIRE(bionic_sync_wait(nested, 0) == -1 && errno == 62);
	REQUIRE(bionic_sync_wait(legacy.fence, 0) == -1 && errno == 62);
	REQUIRE(submit(timelines[0], advance, &advanced) == 0 && advanced.sync_pt_idx == 1);
	REQUIRE(bionic_sync_wait(merged, 2000) == 0);
	REQUIRE(bionic_sync_wait(nested, 2000) == 0);
	REQUIRE(bionic_sync_wait(legacy.fence, 2000) == 0);
	REQUIRE(bionic_sync_wait(merged, 0) == 0);
	close(legacy.fence);
	close(merged);
	close(nested);
	bionic_close(timelines[0]);
	bionic_close(timelines[1]);
	puts("distinct, duplicate and nested sync_file dependencies pass through the Android hooks");
	return 0;
}
