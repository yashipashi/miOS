/* Exercise the actual PowerVR software timeline. Define MAPPLE_FENCE_HOST to call
 * the same DDK implementation in a host test process. */
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <unistd.h>
#include "pvr_xnu_uapi.h"

#ifdef MAPPLE_FENCE_HOST
extern int PVRXnuSyncOpen(void **);
extern void PVRXnuSyncClose(void *);
extern int PVRXnuSyncIoctl(void *, unsigned long, void *);
typedef void *timeline;
static timeline open_timeline(void) { timeline t = NULL; assert(PVRXnuSyncOpen(&t) == 0); return t; }
static int command(timeline t, unsigned long op, void *data) { return PVRXnuSyncIoctl(t, op, data); }
static void close_timeline(timeline t) { PVRXnuSyncClose(t); }
#else
typedef int timeline;
static timeline open_timeline(void) { int fd = open("/dev/pvr_sync", O_RDWR); assert(fd >= 0); return fd; }
static int command(timeline t, unsigned long op, void *data) { return ioctl(t, op, data) == 0 ? 0 : errno; }
static void close_timeline(timeline t) { assert(close(t) == 0); }
#endif

static int create_point(timeline t, uint64_t expected)
{
    struct pvr_xnu_sw_create_fence point = {.fence = -1};
    assert(command(t, PVR_XNU_SW_SYNC_IOC_CREATE_FENCE, &point) == 0);
    assert(point.sync_pt_idx == expected && point.fence >= 0);
    assert((fcntl(point.fence, F_GETFD) & FD_CLOEXEC) != 0);
    assert((fcntl(point.fence, F_GETFL) & O_ACCMODE) == O_RDONLY);
    return point.fence;
}

static int ready(int fd, int timeout)
{
    struct pollfd p = {.fd = fd, .events = POLLIN};
    int n = poll(&p, 1, timeout);
    assert(n >= 0 && !(p.revents & (POLLERR | POLLNVAL)));
    return n == 1 && (p.revents & (POLLIN | POLLHUP));
}

static void *waiting_thread(void *arg)
{
    assert(ready(*(int *)arg, 3000));
    return NULL;
}

int main(void)
{
    timeline a = open_timeline(), b = open_timeline();
    struct pvr_xnu_sw_create_fence wrong_mode = {0};
    struct pvr_xnu_sw_timeline_advance progress = {0};
    assert(command(a, PVR_XNU_SW_SYNC_IOC_CREATE_FENCE, &wrong_mode) == ENOTTY);
    assert(command(a, PVR_XNU_SYNC_IOC_FORCE_SW_ONLY, NULL) == 0);
    assert(command(b, PVR_XNU_SYNC_IOC_FORCE_SW_ONLY, NULL) == 0);
    assert(command(a, PVR_XNU_SW_SYNC_IOC_INC, &progress) == EPERM);
    int first = create_point(a, 1), second = create_point(a, 2), third = create_point(a, 3);
    int other = create_point(b, 1), shared = dup(first);
    assert(shared >= 0 && !ready(first, 5) && !ready(second, 0) && !ready(other, 0));
    pthread_t thread;
    assert(pthread_create(&thread, NULL, waiting_thread, &shared) == 0);
    assert(command(a, PVR_XNU_SW_SYNC_IOC_INC, &progress) == 0 && progress.sync_pt_idx == 1);
    assert(pthread_join(thread, NULL) == 0);
    assert(ready(first, 0) && ready(shared, 0) && !ready(second, 0) && !ready(other, 0));
    fd_set readers; FD_ZERO(&readers); FD_SET(first, &readers);
    struct timeval zero = {0}; assert(select(first + 1, &readers, NULL, NULL, &zero) == 1);
    assert(close(second) == 0);
    assert(command(a, PVR_XNU_SW_SYNC_IOC_INC, &progress) == 0 && progress.sync_pt_idx == 2);
    assert(!ready(third, 0));
    close_timeline(a);
    assert(ready(third, 0) && !ready(other, 0));
    assert(command(b, PVR_XNU_SW_SYNC_IOC_INC, &progress) == 0 && progress.sync_pt_idx == 1);
    assert(ready(other, 0) && command(b, PVR_XNU_SW_SYNC_IOC_INC, &progress) == EPERM);
    close_timeline(b);
    assert(close(first) == 0 && close(shared) == 0 && close(third) == 0 && close(other) == 0);
    puts("Two real independent timelines: pending, ordered signal, poll/select, duplicate, early close, and final release passed");
    return 0;
}
