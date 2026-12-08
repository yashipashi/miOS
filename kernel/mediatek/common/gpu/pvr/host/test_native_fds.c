/* Host-only tests for fd lifetime. Use real dup, poll and close calls so file
 * number reuse and the last close of a duplicated reader take the usual path. */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdbool.h>
#include <stdio.h>
#include <sys/resource.h>
#include <unistd.h>

#include "pvr_xnu_entry.h"
#include "pvr_xnu_os.h"
#include "pvr_xnu_uapi.h"

extern int pvr_host_timeline_open(int *fd);

static void retain_ref(void *p) { (void)__atomic_add_fetch((int *)p, 1, __ATOMIC_RELAXED); }
static void release_ref(void *p) { (void)__atomic_sub_fetch((int *)p, 1, __ATOMIC_RELEASE); }

static bool wait_refs(int *refs, int expected)
{
	for (int i = 0; i < 1000; ++i) {
		if (__atomic_load_n(refs, __ATOMIC_ACQUIRE) == expected) return true;
		usleep(1000);
	}
	return false;
}

/* Leave just enough fds for the reader/monitor pair, then fail while the
 * publisher handle is being allocated. The same two slots must be immediately
 * available afterwards, and no payload ownership or outputs may escape. */
static bool reserve_under_pressure(int *refs)
{
	struct rlimit saved;
	if (getrlimit(RLIMIT_NOFILE, &saved)) return false;
	struct rlimit limit = saved;
	int fill[64];
	if (limit.rlim_cur > 64) limit.rlim_cur = 64;
	if (setrlimit(RLIMIT_NOFILE, &limit)) return false;
	int used = 0;
	while (used < 64) {
		int fd = open("/dev/null", O_RDONLY | O_CLOEXEC);
		if (fd < 0) break;
		fill[used++] = fd;
	}
	bool ok = used >= 2 && used < 64 && errno == EMFILE;
	if (ok) {
		close(fill[--used]);
		close(fill[--used]);
		int fd = -1;
		void *reservation = NULL, *signal = NULL;
		int error = pxk_native_fence_reserve(refs, retain_ref, release_ref, &fd, &reservation, &signal);
		if (!error) {
			pxk_native_fence_cancel(reservation);
			pxk_native_fence_error(signal);
		}
		ok = error == EMFILE && fd == -1 && reservation == NULL && signal == NULL;
		int pair[2];
		if (pipe(pair) == 0) {
			close(pair[0]);
			close(pair[1]);
		} else {
			ok = false;
		}
	}
	while (used) close(fill[--used]);
	return setrlimit(RLIMIT_NOFILE, &saved) == 0 && ok && wait_refs(refs, 1);
}

static int readable(int fd, int timeout_ms)
{
	struct pollfd p = { .fd = fd, .events = POLLIN };
	return poll(&p, 1, timeout_ms) == 1 && (p.revents & POLLIN);
}

#define REQUIRE(expr) do { if (!(expr)) { fprintf(stderr, "host fd test failed at %d: %s\n", __LINE__, #expr); return 1; } } while (0)

int pvr_host_test_descriptors(void)
{
	/* A static counter also makes a broken late callback detectable without
	 * pointing it into an expired test stack frame. */
	static int refs = 1;
	int fd;
	void *reservation, *signal, *payload = NULL, *timeline = NULL, *hold = NULL;
	REQUIRE(pxk_native_fence_reserve(&refs, retain_ref, NULL, &fd, &reservation, &signal) == EINVAL);
	REQUIRE(pxk_native_fence_acquire(-1, &payload) == EBADF);
	REQUIRE(pxk_native_timeline_acquire(-1, &timeline, &hold) == EBADF);
	REQUIRE(pxk_native_fence_reserve(&refs, retain_ref, release_ref, &fd, &reservation, &signal) == 0);
	REQUIRE(wait_refs(&refs, 2));
	REQUIRE(pxk_native_fence_acquire(fd, &payload) == EBADF);
	REQUIRE((fcntl(fd, F_GETFD) & FD_CLOEXEC) && !readable(fd, 0));
	pxk_native_fence_publish(reservation);
	REQUIRE(pxk_native_timeline_acquire(fd, &timeline, &hold) == EBADF);
	int alias = dup(fd);
	REQUIRE(alias >= 0);
	int foreign[2];
	REQUIRE(pipe(foreign) == 0);
	/* dup2 closes the original fd and reuses precisely the same number. */
	REQUIRE(dup2(foreign[0], fd) == fd);
	REQUIRE(pxk_native_fence_acquire(fd, &payload) == EBADF);
	REQUIRE(pxk_native_fence_acquire(foreign[1], &payload) == EBADF);
	REQUIRE(pxk_native_fence_acquire(alias, &payload) == 0 && payload == &refs);
	REQUIRE(wait_refs(&refs, 3));
	release_ref(payload);
	pxk_sw_fence_signal(signal);
	REQUIRE(readable(alias, 1000) && readable(alias, 0));
	close(fd);
	close(foreign[0]);
	close(foreign[1]);
	close(alias);
	REQUIRE(wait_refs(&refs, 1));
	REQUIRE(reserve_under_pressure(&refs));

	REQUIRE(pxk_native_fence_reserve(&refs, retain_ref, release_ref, &fd, &reservation, &signal) == 0);
	pxk_native_fence_publish(reservation);
	pxk_native_fence_error(signal);
	REQUIRE(!readable(fd, 20));
	REQUIRE(pxk_native_fence_acquire(fd, &payload) == 0 && payload == &refs);
	release_ref(payload);
	close(fd);
	REQUIRE(wait_refs(&refs, 1));

	REQUIRE(pxk_native_fence_reserve(&refs, retain_ref, release_ref, &fd, &reservation, &signal) == 0);
	pxk_native_fence_cancel(reservation);
	REQUIRE(fcntl(fd, F_GETFD) == -1 && errno == EBADF);
	REQUIRE(wait_refs(&refs, 1));
	pxk_native_fence_error(signal);

	/* Final close releases the payload even with a still-live publisher. */
	REQUIRE(pxk_native_fence_reserve(&refs, retain_ref, release_ref, &fd, &reservation, &signal) == 0);
	pxk_native_fence_publish(reservation);
	close(fd);
	REQUIRE(wait_refs(&refs, 1));
	pxk_sw_fence_signal(signal);

	REQUIRE(pvr_host_timeline_open(&fd) == 0);
	REQUIRE(pxk_native_fence_acquire(fd, &payload) == EBADF);
	alias = dup(fd);
	REQUIRE(alias >= 0 && pxk_native_timeline_acquire(alias, &timeline, &hold) == 0);
	close(alias);
	close(fd);
	REQUIRE(PVRXnuSyncIoctl(timeline, PVR_XNU_SYNC_IOC_FORCE_SW_ONLY, NULL) == 0);
	struct pvr_xnu_sw_create_fence point = { 0 };
	REQUIRE(PVRXnuSyncIoctl(timeline, PVR_XNU_SW_SYNC_IOC_CREATE_FENCE, &point) == 0);
	REQUIRE(!readable(point.fence, 0));
	pxk_native_timeline_release(fd, hold);
	/* Last real handle closes the timeline, signalling its outstanding SW point. */
	REQUIRE(readable(point.fence, 2000));
	close(point.fence);
	return 0;
}
