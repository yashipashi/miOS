/* Native software timelines and GPU checkpoint fences. The GPU alone changes
 * its output checkpoints. The host observes their state on command completion. */
#include "pvr_notifier.h"
#include "sync_checkpoint_external.h"

struct pvr_foreign_checkpoint {
	struct pvr_foreign_checkpoint *next;
	PSYNC_CHECKPOINT_CONTEXT context;
	PSYNC_CHECKPOINT checkpoint;
};
enum fence_state { FENCE_PENDING, FENCE_DONE, FENCE_FAILED };
struct pvr_native_fence {
	unsigned refs;
	void *lock, *changed, *reservation, *signal_cookie;
	int fd;
	enum fence_state state;
	PSYNC_CHECKPOINT hardware;
	PSYNC_CHECKPOINT_CONTEXT context;
	struct pvr_foreign_checkpoint *foreign;
	struct pvr_native_fence *next, *import_next, *merge_next;
	struct pvr_native_fence **sources; /* unique, sorted leaf fences */
	size_t source_count;
	int combined;
	int import_tracked;
	IMG_UINT64 index;
	int producer_pid;
};
struct pvr_xnu_sync_file {
	unsigned refs;
	char name[32];
	int sw_only, hardware_used, closed;
	void *lock;
	IMG_UINT64 issued, advanced;
	struct pvr_native_fence *first, *last;
};
static void *g_native_lock, *g_native_work;
static IMG_HANDLE g_native_notify;
static struct pvr_native_fence *g_native_active, *g_native_imports, *g_native_merges;
static int check_merges_locked(void);
static int g_native_online;

static void native_retain(void *arg)
{
	struct pvr_native_fence *f = arg;
	(void)__atomic_add_fetch(&f->refs, 1, __ATOMIC_RELAXED);
}
static void native_release(void *arg)
{
	struct pvr_native_fence *f = arg;
	if (__atomic_sub_fetch(&f->refs, 1, __ATOMIC_ACQ_REL)) return;
	PVR_ASSERT(!f->signal_cookie && !f->reservation && !f->foreign);
	if (f->hardware) SyncCheckpointFree(f->hardware);
	for (size_t i = 0; i < f->source_count; ++i) native_release(f->sources[i]);
	if (f->sources) OSFreeMem(f->sources);
	pxk_cond_free(f->changed);
	pxk_mutex_free(f->lock);
	OSFreeMem(f);
}
static int native_reserve(struct pvr_native_fence **out)
{
	struct pvr_native_fence *f = OSAllocZMem(sizeof(*f));
	if (!f) return X_ENOMEM;
	f->refs = 1;
	f->lock = pxk_mutex_alloc();
	f->changed = pxk_cond_alloc();
	if (!f->lock || !f->changed) {
		if (f->lock) pxk_mutex_free(f->lock);
		if (f->changed) pxk_cond_free(f->changed);
		OSFreeMem(f);
		return X_ENOMEM;
	}
	int error = pxk_native_fence_reserve(f, native_retain, native_release, &f->fd, &f->reservation, &f->signal_cookie);
	if (error) { native_release(f); return error; }
	*out = f;
	return 0;
}
static void native_cancel(struct pvr_native_fence *f)
{
	void *reservation = f->reservation;
	f->reservation = NULL;
	pxk_native_fence_cancel(reservation);
	pxk_native_fence_error(f->signal_cookie);
	f->signal_cookie = NULL;
	native_release(f);
}
static void native_publish(struct pvr_native_fence *f)
{
	void *reservation = f->reservation;
	f->reservation = NULL;
	pxk_native_fence_publish(reservation);
}
/* f->lock serializes the producer with imports into any device context. */
static void finish_imports(struct pvr_native_fence *f, enum fence_state state)
{
	struct pvr_foreign_checkpoint *foreign = f->foreign;
	f->foreign = NULL;
	while (foreign) {
		struct pvr_foreign_checkpoint *next = foreign->next;
		if (state == FENCE_DONE) SyncCheckpointSignal(foreign->checkpoint, PVRSRV_FENCE_FLAG_NONE);
		else SyncCheckpointError(foreign->checkpoint, PVRSRV_FENCE_FLAG_NONE);
		SyncCheckpointFree(foreign->checkpoint);
		OSFreeMem(foreign);
		foreign = next;
	}
}
static void native_finish(struct pvr_native_fence *f, enum fence_state state)
{
	pxk_mutex_lock(f->lock);
	PVR_ASSERT(f->state == FENCE_PENDING);
	f->state = state;
	finish_imports(f, state);
	if (f->hardware) { SyncCheckpointFree(f->hardware); f->hardware = NULL; }
	if (state == FENCE_DONE) pxk_sw_fence_signal(f->signal_cookie);
	else pxk_native_fence_error(f->signal_cookie);
	f->signal_cookie = NULL;
	pxk_cond_broadcast(f->changed);
	pxk_mutex_unlock(f->lock);
}
static void native_timeline_release(struct pvr_xnu_sync_file *s)
{
	if (__atomic_sub_fetch(&s->refs, 1, __ATOMIC_ACQ_REL)) return;
	pxk_mutex_free(s->lock);
	OSFreeMem(s);
}
int PVRXnuSyncOpen(void **file_priv)
{
	struct pvr_xnu_sync_file *s = OSAllocZMem(sizeof(*s));
	if (!s) return X_ENOMEM;
	s->refs = 1;
	s->lock = pxk_mutex_alloc();
	if (!s->lock) { OSFreeMem(s); return X_ENOMEM; }
	OSStringLCopy(s->name, "pvr_sync", sizeof(s->name));
	*file_priv = s;
	return 0;
}
/* Caller holds g_native_lock. The caller drops the registry reference after it
 * finishes signalling the fence, retaining its timeline/merge reference meanwhile. */
static int untrack_import_locked(struct pvr_native_fence *f)
{
	if (!f->import_tracked) return 0;
	struct pvr_native_fence **link = &g_native_imports;
	while (*link != f) link = &(*link)->import_next;
	*link = f->import_next;
	f->import_next = NULL;
	f->import_tracked = 0;
	return 1;
}
static IMG_UINT64 sw_signal_first(struct pvr_xnu_sync_file *s)
{
	struct pvr_native_fence *f = s->first;
	IMG_UINT64 index = f->index;
	s->first = f->next;
	if (!s->first) s->last = NULL;
	/* Foreign checkpoints are tracked for device removal. The lock order for
	 * the registry and a fence is always registry first, then fence. */
	if (g_native_lock) pxk_mutex_lock(g_native_lock);
	int imported = untrack_import_locked(f), wake = imported;
	native_finish(f, FENCE_DONE);
	if (g_native_lock) { wake |= check_merges_locked(); pxk_mutex_unlock(g_native_lock); }
	if (imported) native_release(f); /* device-import registry */
	if (wake && __atomic_load_n(&g_native_online, __ATOMIC_ACQUIRE)) PVRSRVCheckStatus(NULL);
	native_release(f); /* timeline */
	return index;
}
void PVRXnuSyncClose(void *file_priv)
{
	struct pvr_xnu_sync_file *s = file_priv;
	if (!s) return;
	pxk_mutex_lock(s->lock);
	s->closed = 1;
	while (s->first) (void)sw_signal_first(s);
	pxk_mutex_unlock(s->lock);
	native_timeline_release(s);
}
static int sw_create_point(struct pvr_xnu_sync_file *s, struct pvr_xnu_sw_create_fence *a)
{
	struct pvr_native_fence *f;
	if (s->issued == ~(IMG_UINT64)0) return X_EINVAL;
	/* Close-only clients need no pipe for a point nobody can observe. Keep
	 * numbering independently so later SW_INC calls still advance in order. */
	if ((s->issued & 31U) == 0) {
		struct pvr_native_fence **link = &s->first;
		s->last = NULL;
		while (*link) {
			struct pvr_native_fence *point = *link;
			if (__atomic_load_n(&point->refs, __ATOMIC_ACQUIRE) == 1) {
				*link = point->next;
				native_finish(point, FENCE_FAILED);
				native_release(point);
			} else {
				s->last = point;
				link = &point->next;
			}
		}
	}
	int error = native_reserve(&f);
	if (error) return error;
	f->index = ++s->issued;
	if (s->last) s->last->next = f;
	else s->first = f;
	s->last = f;
	a->fence = f->fd;
	a->sync_pt_idx = f->index;
	native_publish(f);
	return 0;
}
int PVRXnuSyncIoctl(void *file_priv, unsigned long cmd, void *arg)
{
	struct pvr_xnu_sync_file *s = file_priv;
	int error = X_ENOTTY;
	pxk_mutex_lock(s->lock);
	if (s->closed) error = X_ENODEV;
	else if (s->sw_only) {
		switch (cmd) {
		case PVR_XNU_SW_SYNC_IOC_CREATE_FENCE:
			error = sw_create_point(s, arg);
			break;
		case PVR_XNU_SW_SYNC_IOC_INC:
			if (s->advanced < s->issued) {
				++s->advanced;
				if (s->first && s->first->index == s->advanced)
					(void)sw_signal_first(s);
				((struct pvr_xnu_sw_timeline_advance *)arg)->sync_pt_idx = s->advanced;
				error = 0;
			} else error = X_EPERM;
			break;
		}
	} else {
		switch (cmd) {
		case PVR_XNU_SYNC_IOC_RENAME: {
			struct pvr_xnu_sync_rename *r = arg;
			r->name[sizeof(r->name) - 1] = 0;
			OSStringLCopy(s->name, r->name, sizeof(s->name));
			error = 0;
			break;
		}
		case PVR_XNU_SYNC_IOC_FORCE_SW_ONLY:
		case PVR_XNU_SYNC_IOC_FORCE_SW_ONLY_LINUX:
			if (s->hardware_used) { error = X_EBUSY; break; }
			s->sw_only = 1;
			error = 0;
			break;
		}
	}
	pxk_mutex_unlock(s->lock);
	return error;
}

/* A pending fence imported into another GPU context receives a checkpoint owned
 * by that context. The source's real completion/error advances all its mirrors. */
static PVRSRV_ERROR foreign_checkpoint(struct pvr_native_fence *f, PSYNC_CHECKPOINT_CONTEXT ctx, PSYNC_CHECKPOINT *out)
{
	struct pvr_foreign_checkpoint *p = f->foreign;
	while (p && p->context != ctx) p = p->next;
	if (!p) {
		p = OSAllocZMem(sizeof(*p));
		if (!p) return PVRSRV_ERROR_OUT_OF_MEMORY;
		PVRSRV_ERROR e = SyncCheckpointAlloc(ctx, PVRSRV_NO_TIMELINE, f->fd, "SW timeline", &p->checkpoint);
		if (e != PVRSRV_OK) { OSFreeMem(p); return e; }
		p->context = ctx;
		p->next = f->foreign;
		f->foreign = p;
	}
	*out = p->checkpoint;
	return PVRSRV_OK;
}
/* Caller holds the device registry lock. Each returned reference is transferred
 * to the DDK and released by the usual submit/rollback code. */
static PVRSRV_ERROR resolve_leaf(PSYNC_CHECKPOINT_CONTEXT ctx, struct pvr_native_fence *f, PSYNC_CHECKPOINT *out)
{
	PVRSRV_ERROR e = PVRSRV_OK;
	*out = NULL;
	pxk_mutex_lock(f->lock);
	if (f->state == FENCE_FAILED) e = PVRSRV_ERROR_BAD_SYNC_STATE;
	else if (f->state == FENCE_PENDING) {
		PSYNC_CHECKPOINT cp = f->hardware;
		if (cp && ctx != f->context) cp = NULL;
		if (!cp && !__atomic_load_n(&g_native_online, __ATOMIC_ACQUIRE)) e = PVRSRV_ERROR_BAD_SYNC_STATE;
		else if (!cp) {
			e = foreign_checkpoint(f, ctx, &cp);
			/* Hardware fences already stay alive in g_native_active. Only software
			 * timelines need the extra device-import registry reference. */
			if (e == PVRSRV_OK && !f->hardware && !f->import_tracked) {
				f->import_tracked = 1;
				native_retain(f);
				f->import_next = g_native_imports;
				g_native_imports = f;
			}
		}
		if (e == PVRSRV_OK && (e = SyncCheckpointTakeRef(cp)) == PVRSRV_OK) *out = cp;
	}
	pxk_mutex_unlock(f->lock);
	return e;
}
static PVRSRV_ERROR native_resolve(PSYNC_CHECKPOINT_CONTEXT ctx, PVRSRV_FENCE fd,
    IMG_UINT32 *count, PSYNC_CHECKPOINT **list, IMG_UINT64 *uid)
{
	if (!count || !list || !uid) return PVRSRV_ERROR_INVALID_PARAMS;
	*count = 0; *list = NULL; *uid = 0;
	if (fd == PVRSRV_NO_FENCE) return PVRSRV_OK;
	void *ptr = NULL;
	if (pxk_native_fence_acquire(fd, &ptr)) return PVRSRV_ERROR_HANDLE_NOT_FOUND;
	struct pvr_native_fence *f = ptr;
	pxk_mutex_lock(g_native_lock);
	PSYNC_CHECKPOINT cp = NULL;
	/* A merged sync_file is one conjunction. Exposing every leaf to the DDK
	 * overflows its 32-checkpoint submit limit for otherwise valid fence merges.
	 * Its mirror is signalled only once all producer leaves really complete. */
	PVRSRV_ERROR e = resolve_leaf(ctx, f, &cp);
	if (e == PVRSRV_OK && cp) {
		*list = OSAllocMem(sizeof(**list));
		if (!*list) { (void)SyncCheckpointDropRef(cp); e = PVRSRV_ERROR_OUT_OF_MEMORY; }
		else { **list = cp; *count = 1; }
	}
	pxk_mutex_unlock(g_native_lock);
	if (e == PVRSRV_OK) *uid = ((IMG_UINT64)(IMG_UINT32)pxk_pid() << 32) | (IMG_UINT32)fd;
	native_release(f);
	return e;
}

/* Flattening nested conjunctions prevents cycles. An imported conjunction has
 * one checkpoint per importing context, advanced after all its leaves retire. */
static int check_merges_locked(void)
{
	int wake = 0;
	struct pvr_native_fence **link = &g_native_merges;
	while (*link) {
		struct pvr_native_fence *f = *link;
		int pending = 0, failed = 0;
		/* If every reader is gone, the registry is the sole remaining
		 * owner. Nested merges already hold their own exact leaf set. */
		if (__atomic_load_n(&f->refs, __ATOMIC_ACQUIRE) == 1) {
			failed = 1;
		} else {
			for (size_t i = 0; i < f->source_count; ++i) {
				enum fence_state state = f->sources[i]->state;
				pending |= state == FENCE_PENDING;
				failed |= state == FENCE_FAILED;
			}
		}
		if (!__atomic_load_n(&g_native_online, __ATOMIC_ACQUIRE)) { pending = 0; failed = 1; }
		if (pending) { link = &f->merge_next; continue; }
		*link = f->merge_next;
		f->merge_next = NULL;
		int imported = untrack_import_locked(f);
		wake |= f->foreign != NULL;
		native_finish(f, failed ? FENCE_FAILED : FENCE_DONE);
		if (imported) native_release(f);
		native_release(f);
	}
	return wake;
}
int PVRXnuFenceMerge(void *first, int second_fd, const char *name, int *out_fd)
{
	(void)name;
	void *second = NULL;
	if (!first || !out_fd || !g_native_lock) return X_EINVAL;
	if (pxk_native_fence_acquire(second_fd, &second)) return X_EINVAL;
	struct pvr_native_fence *a = first, *b = second, *merged;
	int error = native_reserve(&merged);
	if (error) { native_release(b); return error; }
	struct pvr_native_fence **av = a->combined ? a->sources : &a;
	struct pvr_native_fence **bv = b->combined ? b->sources : &b;
	size_t na = a->combined ? a->source_count : 1, nb = b->combined ? b->source_count : 1;
	if (nb > SIZE_MAX / sizeof(*av) || na > SIZE_MAX / sizeof(*av) - nb) error = X_ENOMEM;
	else if (na + nb && !(merged->sources = OSAllocMem((na + nb) * sizeof(*av)))) error = X_ENOMEM;
	if (error) { native_cancel(merged); native_release(b); return error; }
	pxk_mutex_lock(g_native_lock);
	for (size_t i = 0, j = 0; i < na || j < nb;) {
		struct pvr_native_fence *leaf;
		if (j == nb || (i < na && (uintptr_t)av[i] < (uintptr_t)bv[j])) leaf = av[i++];
		else if (i == na || (uintptr_t)bv[j] < (uintptr_t)av[i]) leaf = bv[j++];
		else { leaf = av[i++]; ++j; }
		/* Completed inputs are the identity of this conjunction. Keeping them
		 * made successive merges recopy and retain an entire queue's history. */
		if (leaf->state == FENCE_DONE) continue;
		native_retain(leaf);
		merged->sources[merged->source_count++] = leaf;
	}
	merged->combined = 1;
	*out_fd = merged->fd;
	native_publish(merged);
	merged->merge_next = g_native_merges;
	g_native_merges = merged;
	check_merges_locked();
	pxk_mutex_unlock(g_native_lock);
	native_release(b);
	return 0;
}
static PVRSRV_ERROR native_create(const IMG_CHAR *name, PVRSRV_TIMELINE timeline, PSYNC_CHECKPOINT_CONTEXT ctx,
    PVRSRV_FENCE *new_fd, IMG_UINT64 *uid, void **finalise_data, PSYNC_CHECKPOINT *checkpoint,
    IMG_HANDLE *timeline_sync, IMG_UINT32 *timeline_value)
{
	if (!ctx || !new_fd || !uid || !finalise_data || !checkpoint || !timeline_sync || !timeline_value)
		return PVRSRV_ERROR_INVALID_PARAMS;
	*new_fd = PVRSRV_NO_FENCE; *uid = 0; *finalise_data = NULL; *checkpoint = NULL; *timeline_sync = NULL; *timeline_value = 0;
	void *ptr, *hold;
	if (pxk_native_timeline_acquire(timeline, &ptr, &hold)) return PVRSRV_ERROR_HANDLE_NOT_FOUND;
	struct pvr_xnu_sync_file *s = ptr;
	struct pvr_native_fence *f = NULL;
	PVRSRV_ERROR e = PVRSRV_ERROR_INVALID_PARAMS;
	pxk_mutex_lock(s->lock);
	if (!s->closed && !s->sw_only && __atomic_load_n(&g_native_online, __ATOMIC_ACQUIRE)) {
		int err = native_reserve(&f);
		if (err) {
			PVR_DPF((PVR_DBG_ERROR, "XNU native fence reserve pid %d failed with errno %d", pxk_pid(), err));
			e = err == X_ENOMEM ? PVRSRV_ERROR_OUT_OF_MEMORY : PVRSRV_ERROR_UNABLE_TO_INSERT_FENCE_ID;
		}
		else {
			f->context = ctx;
			f->producer_pid = pxk_pid();
			e = SyncCheckpointAlloc(ctx, timeline, f->fd, name ? name : s->name, &f->hardware);
			if (e != PVRSRV_OK) native_cancel(f);
			else {
				s->hardware_used = 1;
				*new_fd = f->fd; *uid = ((IMG_UINT64)(IMG_UINT32)pxk_pid() << 32) | (IMG_UINT32)f->fd;
				*finalise_data = f; *checkpoint = f->hardware;
			}
		}
	}
	pxk_mutex_unlock(s->lock);
	pxk_native_timeline_release(timeline, hold);
	return e;
}
static PVRSRV_ERROR native_rollback(PVRSRV_FENCE fd, void *data)
{
	struct pvr_native_fence *f = data;
	if (!f || f->fd != fd || !f->reservation) return PVRSRV_ERROR_INVALID_PARAMS;
	native_cancel(f);
	return PVRSRV_OK;
}
static void native_check(void *unused)
{
	(void)unused;
	pxk_mutex_lock(g_native_lock);
	struct pvr_native_fence **link = &g_native_active;
	int wake = 0;
	while (*link) {
		struct pvr_native_fence *f = *link;
		IMG_BOOL failed = !__atomic_load_n(&g_native_online, __ATOMIC_ACQUIRE) || SyncCheckpointIsErrored(f->hardware, PVRSRV_FENCE_FLAG_SUPPRESS_HWP_PKT);
		if (!failed && !SyncCheckpointIsSignalled(f->hardware, PVRSRV_FENCE_FLAG_SUPPRESS_HWP_PKT)) {
			link = &f->next;
			continue;
		}
		*link = f->next;
		f->next = NULL;
		wake |= f->foreign != NULL;
		native_finish(f, failed ? FENCE_FAILED : FENCE_DONE);
		native_release(f);
	}
	wake |= check_merges_locked();
	pxk_mutex_unlock(g_native_lock);
	/* A mirror changed on the host after the producer's interrupt. Wake work
	 * blocked on that importing context, outside the fence-registry lock. */
	if (wake && __atomic_load_n(&g_native_online, __ATOMIC_ACQUIRE)) PVRSRVCheckStatus(NULL);
}
static void native_notify(PVRSRV_CMDCOMP_HANDLE unused)
{
	(void)unused;
	pxk_work_schedule(g_native_work);
}
static PVRSRV_ERROR native_finalise(PVRSRV_FENCE fd, void *data)
{
	struct pvr_native_fence *f = data;
	if (!f || f->fd != fd || !f->reservation) return PVRSRV_ERROR_INVALID_PARAMS;
	pxk_mutex_lock(g_native_lock);
	native_publish(f);
	if (__atomic_load_n(&g_native_online, __ATOMIC_ACQUIRE)) {
		f->next = g_native_active;
		g_native_active = f; /* transfers the creation reference to the pending list */
		pxk_work_schedule(g_native_work);
	} else {
		native_finish(f, FENCE_FAILED);
		native_release(f);
	}
	pxk_mutex_unlock(g_native_lock);
	return PVRSRV_OK;
}
static void native_free_list(void *list) { if (list) OSFreeMem(list); }
PVRSRV_ERROR pvr_sync_register_functions(void)
{
	static PFN_SYNC_CHECKPOINT_STRUCT ops = {
		.pfnFenceResolve = native_resolve, .pfnFenceCreate = native_create,
		.pfnFenceDataRollback = native_rollback, .pfnFenceFinalise = native_finalise,
		.pfnFreeCheckpointListMem = native_free_list, .pszImplName = "XNU PowerVR fences",
	};
	static int registered; /* The DDK retains this static table across device lifetimes. */
	if (registered) return PVRSRV_OK;
	PVRSRV_ERROR e = SyncCheckpointRegisterFunctions(&ops);
	if (e == PVRSRV_OK) registered = 1;
	return e;
}
int pvr_sync_init(void)
{
	g_native_lock = pxk_mutex_alloc();
	if (!g_native_lock) return X_ENOMEM;
	g_native_work = pxk_work_alloc(native_check, NULL);
	if (!g_native_work) { pxk_mutex_free(g_native_lock); g_native_lock = NULL; return X_ENOMEM; }
	return 0;
}
PVRSRV_ERROR pvr_sync_device_init(void *dev)
{
	(void)dev;
	PVRSRV_ERROR e = PVRSRVRegisterCmdCompleteNotify(&g_native_notify, native_notify, &g_native_active);
	if (e == PVRSRV_OK) __atomic_store_n(&g_native_online, 1, __ATOMIC_RELEASE);
	return e;
}
void pvr_sync_device_deinit(void *dev)
{
	(void)dev;
	if (g_native_notify) { (void)PVRSRVUnregisterCmdCompleteNotify(g_native_notify); g_native_notify = NULL; }
	pxk_mutex_lock(g_native_lock);
	__atomic_store_n(&g_native_online, 0, __ATOMIC_RELEASE);
	while (g_native_imports) {
		struct pvr_native_fence *f = g_native_imports;
		g_native_imports = f->import_next;
		f->import_tracked = 0;
		pxk_mutex_lock(f->lock);
		finish_imports(f, FENCE_FAILED); /* the software timeline itself stays pending */
		pxk_mutex_unlock(f->lock);
		native_release(f);
	}
	pxk_mutex_unlock(g_native_lock);
	if (g_native_work) { pxk_work_free(g_native_work); g_native_work = NULL; }
	native_check(NULL);
}
void pvr_sync_deinit(void)
{
	if (g_native_work) { pxk_work_free(g_native_work); g_native_work = NULL; }
	if (g_native_lock) { pxk_mutex_free(g_native_lock); g_native_lock = NULL; }
}
PVRSRV_ERROR pvr_sync_fence_get(int fd, void **out)
{
	return out && !pxk_native_fence_acquire(fd, out) ? PVRSRV_OK : PVRSRV_ERROR_HANDLE_NOT_FOUND;
}
PVRSRV_ERROR pvr_sync_fence_release(void *f)
{
	if (!f) return PVRSRV_ERROR_INVALID_PARAMS;
	native_release(f); return PVRSRV_OK;
}
PVRSRV_ERROR pvr_sync_fence_wait(void *value, IMG_UINT32 timeout_ms)
{
	struct pvr_native_fence *f = value;
	if (!f) return PVRSRV_ERROR_INVALID_PARAMS;
	uint64_t deadline = pxk_time_ns() + (uint64_t)timeout_ms * 1000000;
	pxk_mutex_lock(f->lock);
	while (f->state == FENCE_PENDING) {
		uint64_t now = pxk_time_ns();
		if (now >= deadline) break;
		(void)pxk_cond_wait(f->changed, f->lock, (deadline - now + 999) / 1000);
	}
	enum fence_state state = f->state;
	pxk_mutex_unlock(f->lock);
	if (state == FENCE_DONE) return PVRSRV_OK;
	return state == FENCE_FAILED ? PVRSRV_ERROR_BAD_SYNC_STATE : PVRSRV_ERROR_TIMEOUT;
}
PVRSRV_ERROR pvr_sync_sw_timeline_get(int fd, void **out)
{
	void *ptr, *hold;
	if (!out || pxk_native_timeline_acquire(fd, &ptr, &hold)) return PVRSRV_ERROR_HANDLE_NOT_FOUND;
	struct pvr_xnu_sync_file *s = ptr;
	pxk_mutex_lock(s->lock);
	int ok = s->sw_only && !s->closed;
	if (ok) { (void)__atomic_add_fetch(&s->refs, 1, __ATOMIC_RELAXED); *out = s; }
	pxk_mutex_unlock(s->lock);
	pxk_native_timeline_release(fd, hold);
	return ok ? PVRSRV_OK : PVRSRV_ERROR_INVALID_PARAMS;
}
PVRSRV_ERROR pvr_sync_sw_timeline_release(void *timeline)
{
	if (!timeline) return PVRSRV_ERROR_INVALID_PARAMS;
	native_timeline_release(timeline); return PVRSRV_OK;
}
PVRSRV_ERROR pvr_sync_sw_timeline_fence_create(int timeline, const char *name, int *out, IMG_UINT64 *index)
{
	(void)name;
	if (!out || !index) return PVRSRV_ERROR_INVALID_PARAMS;
	void *ptr;
	PVRSRV_ERROR e = pvr_sync_sw_timeline_get(timeline, &ptr);
	if (e != PVRSRV_OK) return e;
	struct pvr_xnu_sw_create_fence args = {0};
	int error = PVRXnuSyncIoctl(ptr, PVR_XNU_SW_SYNC_IOC_CREATE_FENCE, &args);
	native_timeline_release(ptr);
	if (error) return error == X_ENOMEM ? PVRSRV_ERROR_OUT_OF_MEMORY : PVRSRV_ERROR_INVALID_PARAMS;
	*out = args.fence; *index = args.sync_pt_idx; return PVRSRV_OK;
}
PVRSRV_ERROR pvr_sync_sw_timeline_advance(void *timeline, IMG_UINT64 *index)
{
	if (!timeline || !index) return PVRSRV_ERROR_INVALID_PARAMS;
	struct pvr_xnu_sw_timeline_advance args = {0};
	if (PVRXnuSyncIoctl(timeline, PVR_XNU_SW_SYNC_IOC_INC, &args)) return PVRSRV_ERROR_BAD_SYNC_STATE;
	*index = args.sync_pt_idx; return PVRSRV_OK;
}
