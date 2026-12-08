/* Host-only replay. The callback implementation and descriptor backend are
 * production sources. Only the GPU checkpoint words/interrupt are modeled. */
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include "osfunc.h"
#include "allocmem.h"
#include "pvr_xnu_os.h"
#include "pvr_xnu_uapi.h"
#include "pvr_sync.h"
#include "sync_checkpoint.h"
#include "pvr_notifier.h"
#define X_EPERM EPERM
#define X_ENODEV ENODEV
#define X_ENOTTY ENOTTY
#define X_EBUSY EBUSY
#define X_ENOMEM ENOMEM
#define X_EINVAL EINVAL

struct test_word { int refs, state, foreign; PSYNC_CHECKPOINT_CONTEXT owner; };
static int words_alive;
static PFN_SYNC_CHECKPOINT_STRUCT *registered_ops;
static PFN_CMDCOMP_NOTIFY notify;
static void *notify_arg;
extern int pvr_host_timeline_open(int *fd);
static PVRSRV_ERROR model_register(PFN_SYNC_CHECKPOINT_STRUCT *ops) { registered_ops = ops; return PVRSRV_OK; }
static PVRSRV_ERROR model_subscribe(IMG_HANDLE *out, PFN_CMDCOMP_NOTIFY fn, void *arg)
{ notify = fn; notify_arg = arg; *out = arg; return PVRSRV_OK; }
static PVRSRV_ERROR model_unsubscribe(IMG_HANDLE token) { assert(token == notify_arg); notify = NULL; return PVRSRV_OK; }
static PVRSRV_ERROR model_alloc(PSYNC_CHECKPOINT_CONTEXT ctx, PVRSRV_TIMELINE timeline, PVRSRV_FENCE fd,
    const IMG_CHAR *name, PSYNC_CHECKPOINT *out)
{
    assert(ctx && name && fd >= 0);
    struct test_word *w = calloc(1, sizeof(*w)); assert(w);
    w->refs = 1; w->foreign = timeline == PVRSRV_NO_TIMELINE; w->owner = ctx;
    __atomic_add_fetch(&words_alive, 1, __ATOMIC_RELAXED);
    *out = (PSYNC_CHECKPOINT)w; return PVRSRV_OK;
}
static void model_free(PSYNC_CHECKPOINT cp)
{
    struct test_word *w = (struct test_word *)cp;
    if (!__atomic_sub_fetch(&w->refs, 1, __ATOMIC_ACQ_REL)) { free(w); __atomic_sub_fetch(&words_alive, 1, __ATOMIC_RELAXED); }
}
static PVRSRV_ERROR model_hold(PSYNC_CHECKPOINT cp)
{ __atomic_add_fetch(&((struct test_word *)cp)->refs, 1, __ATOMIC_RELAXED); return PVRSRV_OK; }
static int read_word(PSYNC_CHECKPOINT cp) { return __atomic_load_n(&((struct test_word *)cp)->state, __ATOMIC_ACQUIRE); }
static void finish_word(PSYNC_CHECKPOINT cp, int state) { __atomic_store_n(&((struct test_word *)cp)->state, state, __ATOMIC_RELEASE); }
static void software_finish(PSYNC_CHECKPOINT cp, int state) { assert(((struct test_word *)cp)->foreign); finish_word(cp, state); }
#define PVRSRVCheckStatus(unused) (void)0
#define SyncCheckpointRegisterFunctions model_register
#define PVRSRVRegisterCmdCompleteNotify model_subscribe
#define PVRSRVUnregisterCmdCompleteNotify model_unsubscribe
#define SyncCheckpointAlloc model_alloc
#define SyncCheckpointFree model_free
#define SyncCheckpointTakeRef model_hold
#define SyncCheckpointDropRef(cp) (model_free(cp), PVRSRV_OK)
#define SyncCheckpointIsErrored(cp,flags) (read_word(cp) == -1)
#define SyncCheckpointIsSignalled(cp,flags) (read_word(cp) != 0)
#define SyncCheckpointSignal(cp,flags) software_finish(cp,1)
#define SyncCheckpointError(cp,flags) software_finish(cp,-1)
#include "pvr_native_sync.inc"

static int create(PSYNC_CHECKPOINT_CONTEXT ctx, int timeline, void **reservation, PSYNC_CHECKPOINT *checkpoint)
{
    PVRSRV_FENCE out = -1; IMG_UINT64 uid = 0; IMG_HANDLE unused; IMG_UINT32 update;
    assert(registered_ops->pfnFenceCreate("test",timeline,ctx,&out,&uid,reservation,checkpoint,&unused,&update) == PVRSRV_OK);
    assert(out >= 0 && uid && *reservation && *checkpoint && !unused && !update); return out;
}
static int merge(int a, int b)
{
    void *first; int out = -1;
    assert(pvr_sync_fence_get(a,&first) == PVRSRV_OK);
    assert(PVRXnuFenceMerge(first,b,"test merge",&out) == 0);
    pvr_sync_fence_release(first); return out;
}
static void test_merge(PSYNC_CHECKPOINT_CONTEXT ctx)
{
    int timeline; assert(pvr_host_timeline_open(&timeline)==0);
    void *ra, *rb, *rc, *payload; PSYNC_CHECKPOINT a,b,c;
    int fa=create(ctx,timeline,&ra,&a), fb=create(ctx,timeline,&rb,&b), fc=create(ctx,timeline,&rc,&c);
    assert(registered_ops->pfnFenceFinalise(fa,ra)==PVRSRV_OK);
    assert(registered_ops->pfnFenceFinalise(fb,rb)==PVRSRV_OK);
    assert(registered_ops->pfnFenceFinalise(fc,rc)==PVRSRV_OK);
    int ma=merge(fa,fa), ab=merge(ma,fb), nested=merge(ab,fa), all=merge(nested,fc);
    IMG_UINT32 count; PSYNC_CHECKPOINT *list; IMG_UINT64 uid;
    assert(registered_ops->pfnFenceResolve(ctx,nested,&count,&list,&uid)==PVRSRV_OK && count==1);
    assert(list[0]!=a && list[0]!=b && !read_word(list[0]));
    for (unsigned i=0;i<count;++i) model_free(list[i]);
    registered_ops->pfnFreeCheckpointListMem(list);
    assert(pvr_sync_fence_get(all,&payload)==PVRSRV_OK);
    close(fa);close(fb);close(fc);close(ma);close(ab);close(nested);
    assert(pvr_sync_fence_wait(payload,3)==PVRSRV_ERROR_TIMEOUT);
    finish_word(b,1);notify(notify_arg); assert(pvr_sync_fence_wait(payload,3)==PVRSRV_ERROR_TIMEOUT);
    finish_word(a,-1);notify(notify_arg); assert(pvr_sync_fence_wait(payload,3)==PVRSRV_ERROR_TIMEOUT);
    finish_word(c,1);notify(notify_arg); assert(pvr_sync_fence_wait(payload,1000)==PVRSRV_ERROR_BAD_SYNC_STATE);
    pvr_sync_fence_release(payload);close(all);
    fa=create(ctx,timeline,&ra,&a);fb=create(ctx,timeline,&rb,&b);
    assert(registered_ops->pfnFenceFinalise(fa,ra)==PVRSRV_OK && registered_ops->pfnFenceFinalise(fb,rb)==PVRSRV_OK);
    ab=merge(fa,fb);assert(pvr_sync_fence_get(ab,&payload)==PVRSRV_OK);
    finish_word(a,1);notify(notify_arg);assert(pvr_sync_fence_wait(payload,3)==PVRSRV_ERROR_TIMEOUT);
    finish_word(b,1);notify(notify_arg);assert(pvr_sync_fence_wait(payload,1000)==PVRSRV_OK);
    assert(registered_ops->pfnFenceResolve(ctx,ab,&count,&list,&uid)==PVRSRV_OK && count==0 && !list);
    close(fa);close(fb);close(ab);pvr_sync_fence_release(payload);close(timeline);
}

static void test_dependency_limit(PSYNC_CHECKPOINT_CONTEXT ctx)
{
    enum { capacity = MAX_SYNC_CHECKPOINTS_PER_FENCE + 1 };
    int timeline, combined = -1;
    PSYNC_CHECKPOINT checkpoint[capacity];
    assert(pvr_host_timeline_open(&timeline) == 0);
    for (unsigned i = 0; i < capacity; ++i) {
        void *reservation;
        int fd = create(ctx, timeline, &reservation, &checkpoint[i]);
        assert(registered_ops->pfnFenceFinalise(fd, reservation) == PVRSRV_OK);
        if (combined < 0) combined = fd;
        else {
            int next = merge(combined, fd);
            close(combined);
            close(fd);
            combined = next;
        }
    }
    PSYNC_CHECKPOINT *list;
    IMG_UINT32 count;
    IMG_UINT64 uid;
    assert(registered_ops->pfnFenceResolve(ctx, combined, &count, &list, &uid) == PVRSRV_OK);
    assert(count == 1 && list && !read_word(list[0]));
    PSYNC_CHECKPOINT joined = list[0];
    registered_ops->pfnFreeCheckpointListMem(list);
    close(combined); // the imported GPU dependency survives its last descriptor
    finish_word(checkpoint[0], 1); native_check(NULL);
    assert(!read_word(joined)); // completing one leaf must not release the consumer
    for (unsigned i = 1; i < capacity; ++i) finish_word(checkpoint[i], 1);
    native_check(NULL); assert(read_word(joined) == 1);
    model_free(joined);
    close(timeline);
}

/* A native fence exported by one Vulkan device/process must become a checkpoint in
 * the importing context, staying pending until the producing GPU actually finishes. */
static void test_cross_context_hardware(PSYNC_CHECKPOINT_CONTEXT producer)
{
    PSYNC_CHECKPOINT_CONTEXT consumer = (PSYNC_CHECKPOINT_CONTEXT)&notify;
    PSYNC_CHECKPOINT_CONTEXT other = (PSYNC_CHECKPOINT_CONTEXT)&notify_arg;
    for (int result = -1; result <= 1; result += 2) {
        int timeline; assert(pvr_host_timeline_open(&timeline) == 0);
        void *reservation, *payload; PSYNC_CHECKPOINT hw;
        int fd = create(producer, timeline, &reservation, &hw);
        assert(registered_ops->pfnFenceFinalise(fd, reservation) == PVRSRV_OK);
        int copy = dup(fd); assert(copy >= 0);
        IMG_UINT32 count; IMG_UINT64 uid; PSYNC_CHECKPOINT *list;
        assert(registered_ops->pfnFenceResolve(consumer, copy, &count, &list, &uid) == PVRSRV_OK);
        assert(count == 1 && list[0] != hw && !read_word(list[0]));
        PSYNC_CHECKPOINT imported = list[0];
        assert(((struct test_word *)imported)->owner == consumer);
        registered_ops->pfnFreeCheckpointListMem(list);
        assert(registered_ops->pfnFenceResolve(consumer, fd, &count, &list, &uid) == PVRSRV_OK);
        assert(count == 1 && list[0] == imported); // one mirror per importing context
        model_free(list[0]); registered_ops->pfnFreeCheckpointListMem(list);
        assert(registered_ops->pfnFenceResolve(other, fd, &count, &list, &uid) == PVRSRV_OK);
        assert(count == 1 && list[0] != imported && list[0] != hw);
        PSYNC_CHECKPOINT second = list[0];
        assert(((struct test_word *)second)->owner == other);
        registered_ops->pfnFreeCheckpointListMem(list);
        assert(pvr_sync_fence_get(copy, &payload) == PVRSRV_OK);
        close(copy); close(fd); close(timeline);
        assert(pvr_sync_fence_wait(payload, 2) == PVRSRV_ERROR_TIMEOUT);
        assert(!read_word(imported) && !read_word(second));
        finish_word(hw, result); notify(notify_arg);
        assert(pvr_sync_fence_wait(payload, 1000) == (result == 1 ? PVRSRV_OK : PVRSRV_ERROR_BAD_SYNC_STATE));
        assert(read_word(imported) == result && read_word(second) == result);
        model_free(imported); model_free(second); pvr_sync_fence_release(payload);
        assert(words_alive == 0);
    }
}
/* Completed predecessors are neutral in an AND fence. A long-lived queue must
 * not retain and recopy every historical submission when making its next fence. */
static void test_merge_history(PSYNC_CHECKPOINT_CONTEXT ctx)
{
    int timeline, prior = -1; assert(pvr_host_timeline_open(&timeline) == 0);
    for (unsigned n = 0; n < 200; ++n) {
        void *reservation, *payload; PSYNC_CHECKPOINT hw;
        int fd = create(ctx, timeline, &reservation, &hw);
        assert(registered_ops->pfnFenceFinalise(fd, reservation) == PVRSRV_OK);
        int next = prior < 0 ? merge(fd, fd) : merge(prior, fd);
        if (prior >= 0) close(prior);
        close(fd);
        assert(pvr_sync_fence_get(next, &payload) == PVRSRV_OK);
        assert(((struct pvr_native_fence *)payload)->source_count == 1);
        assert(pvr_sync_fence_wait(payload, 1) == PVRSRV_ERROR_TIMEOUT);
        finish_word(hw, 1); native_check(NULL);
        assert(pvr_sync_fence_wait(payload, 1) == PVRSRV_OK);
        pvr_sync_fence_release(payload); prior = next;
    }
    int empty = merge(prior, prior), empty_again = merge(empty, empty);
    void *payload; assert(pvr_sync_fence_get(empty_again, &payload) == PVRSRV_OK);
    assert(((struct pvr_native_fence *)payload)->source_count == 0);
    assert(pvr_sync_fence_wait(payload, 0) == PVRSRV_OK);
    pvr_sync_fence_release(payload);
    IMG_UINT32 count; PSYNC_CHECKPOINT *list; IMG_UINT64 uid;
    assert(registered_ops->pfnFenceResolve(ctx, empty_again, &count, &list, &uid) == PVRSRV_OK);
    assert(count == 0 && !list);
    close(empty_again); close(empty); close(prior); close(timeline); native_check(NULL);
    assert(words_alive == 0);
}
static void test_teardown(PSYNC_CHECKPOINT_CONTEXT ctx)
{
    int fd;
    void *timeline, *hold, *payload;
    struct pvr_xnu_sw_create_fence point = {0};
    struct pvr_xnu_sw_timeline_advance advanced;
    assert(pvr_host_timeline_open(&fd) == 0);
    assert(pxk_native_timeline_acquire(fd, &timeline, &hold) == 0);
    assert(PVRXnuSyncIoctl(timeline, PVR_XNU_SYNC_IOC_FORCE_SW_ONLY, NULL) == 0);
    for (unsigned i = 1; i <= 65; ++i) {
        assert(PVRXnuSyncIoctl(timeline, PVR_XNU_SW_SYNC_IOC_CREATE_FENCE, &point) == 0);
        assert(point.sync_pt_idx == i);
        if (i < 65) close(point.fence);
    }
    assert(pvr_sync_fence_get(point.fence, &payload) == PVRSRV_OK);
    IMG_UINT32 count;
    IMG_UINT64 uid;
    PSYNC_CHECKPOINT *list;
    assert(registered_ops->pfnFenceResolve(ctx, point.fence, &count, &list, &uid) == PVRSRV_OK);
    assert(count == 1 && read_word(list[0]) == 0);
    pvr_sync_device_deinit(NULL);
    assert(read_word(list[0]) == -1);
    model_free(list[0]);
    registered_ops->pfnFreeCheckpointListMem(list);
    for (unsigned i = 1; i <= 65; ++i) {
        assert(pvr_sync_fence_wait(payload, 0) == PVRSRV_ERROR_TIMEOUT);
        assert(PVRXnuSyncIoctl(timeline, PVR_XNU_SW_SYNC_IOC_INC, &advanced) == 0);
        assert(advanced.sync_pt_idx == i);
    }
    assert(pvr_sync_fence_wait(payload, 0) == PVRSRV_OK);
    pvr_sync_fence_release(payload);
    pxk_native_timeline_release(fd, hold);
    close(point.fence);
    close(fd);
}
int main(void)
{
    assert(pvr_sync_register_functions() == PVRSRV_OK && pvr_sync_init() == 0 && pvr_sync_device_init(NULL) == PVRSRV_OK);
    PSYNC_CHECKPOINT_CONTEXT ctx = (PSYNC_CHECKPOINT_CONTEXT)&registered_ops;
    IMG_UINT32 count; PSYNC_CHECKPOINT *list, hw; IMG_UINT64 uid; void *reservation, *payload;
    int t; assert(pvr_host_timeline_open(&t) == 0);
    assert(registered_ops->pfnFenceResolve(ctx,-1,&count,&list,&uid) == PVRSRV_OK && !count && !list);
    int unrelated[2]; assert(pipe(unrelated) == 0);
    assert(registered_ops->pfnFenceResolve(ctx,unrelated[0],&count,&list,&uid) == PVRSRV_ERROR_HANDLE_NOT_FOUND);
    close(unrelated[0]); close(unrelated[1]);
    int fd = create(ctx,t,&reservation,&hw);
    assert(registered_ops->pfnFenceDataRollback(fd,reservation) == PVRSRV_OK && fcntl(fd,F_GETFD) < 0);
    fd = create(ctx,t,&reservation,&hw);
    assert(registered_ops->pfnFenceFinalise(fd,reservation) == PVRSRV_OK);
    int copy = dup(fd); assert(copy >= 0);
    assert(registered_ops->pfnFenceResolve(ctx,copy,&count,&list,&uid) == PVRSRV_OK && count == 1 && list[0] == hw);
    model_free(list[0]); registered_ops->pfnFreeCheckpointListMem(list);
    assert(pvr_sync_fence_get(copy,&payload) == PVRSRV_OK && pvr_sync_fence_wait(payload,2) == PVRSRV_ERROR_TIMEOUT);
    close(fd); notify(notify_arg); assert(pvr_sync_fence_wait(payload,2) == PVRSRV_ERROR_TIMEOUT);
    finish_word(hw,1); notify(notify_arg);
    assert(pvr_sync_fence_wait(payload,1000) == PVRSRV_OK);
    assert(registered_ops->pfnFenceResolve(ctx,copy,&count,&list,&uid) == PVRSRV_OK && !count && !list);
    pvr_sync_fence_release(payload); close(copy);
    fd = create(ctx,t,&reservation,&hw); assert(registered_ops->pfnFenceFinalise(fd,reservation) == PVRSRV_OK);
    assert(pvr_sync_fence_get(fd,&payload) == PVRSRV_OK); finish_word(hw,-1); notify(notify_arg);
    assert(pvr_sync_fence_wait(payload,1000) == PVRSRV_ERROR_BAD_SYNC_STATE);
    assert(registered_ops->pfnFenceResolve(ctx,fd,&count,&list,&uid) == PVRSRV_ERROR_BAD_SYNC_STATE);
    pvr_sync_fence_release(payload);close(fd); close(t);
    int st; assert(pvr_host_timeline_open(&st) == 0); void *s, *hold;
    assert(pxk_native_timeline_acquire(st,&s,&hold)==0);
    assert(PVRXnuSyncIoctl(s,PVR_XNU_SYNC_IOC_FORCE_SW_ONLY,NULL)==0);
    struct pvr_xnu_sw_create_fence sw = {0}; assert(PVRXnuSyncIoctl(s,PVR_XNU_SW_SYNC_IOC_CREATE_FENCE,&sw)==0);
    assert(registered_ops->pfnFenceResolve(ctx,sw.fence,&count,&list,&uid)==PVRSRV_OK && count==1 && !read_word(list[0]));
    struct pvr_xnu_sw_timeline_advance advanced; assert(PVRXnuSyncIoctl(s,PVR_XNU_SW_SYNC_IOC_INC,&advanced)==0 && read_word(list[0])==1);
    model_free(list[0]); registered_ops->pfnFreeCheckpointListMem(list);
    pxk_native_timeline_release(st,hold);close(sw.fence);close(st);
    test_merge(ctx);
    test_dependency_limit(ctx);
    test_cross_context_hardware(ctx);
    test_merge_history(ctx);
    test_teardown(ctx);
    pvr_sync_deinit();
    assert(words_alive == 0);
    puts("DDK callback replay passed GPU/SW completion, error, rollback, nested AND merge, 33-leaf merged GPU dependency, cross-context GPU fences, 200 bounded-history merges and device teardown");
    return 0;
}
