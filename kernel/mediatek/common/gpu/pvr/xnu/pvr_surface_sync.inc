/* IOSurface producer promises. The promise is visible before a Metal commit
 * returns; scheduling replaces its pending state with retained GPU checkpoints.
 * A userspace completion notification is never treated as GPU completion. */
#define PVR_SURFACE_FENCE_MAX 1024
struct pvr_surface_producer {
	unsigned refs;
	void *lock, *changed;
	int pid, sealed;
	size_t count;
	struct pvr_native_fence **fences;
};

static void surface_producer_retain(void *arg)
{
	struct pvr_surface_producer *p = arg;
	(void)__atomic_add_fetch(&p->refs, 1, __ATOMIC_RELAXED);
}

static void surface_producer_release(void *arg)
{
	struct pvr_surface_producer *p = arg;
	if (__atomic_sub_fetch(&p->refs, 1, __ATOMIC_ACQ_REL)) return;
	for (size_t i = 0; i < p->count; ++i) native_release(p->fences[i]);
	if (p->fences) OSFreeMem(p->fences);
	pxk_cond_free(p->changed);
	pxk_mutex_free(p->lock);
	OSFreeMem(p);
}

static int surface_producer_idle(void *arg)
{
	struct pvr_surface_producer *p = arg;
	pxk_mutex_lock(p->lock);
	int idle = p->sealed;
	for (size_t i = 0; idle && i < p->count; ++i) {
		struct pvr_native_fence *f = p->fences[i];
		pxk_mutex_lock(f->lock);
		idle = f->state != FENCE_PENDING;
		pxk_mutex_unlock(f->lock);
	}
	pxk_mutex_unlock(p->lock);
	return idle;
}

static int surface_producer_wait(void *arg, uint32_t timeout_ms)
{
	struct pvr_surface_producer *p = arg;
	uint64_t deadline = pxk_time_ns() + (uint64_t)timeout_ms * 1000000;
	pxk_mutex_lock(p->lock);
	while (!p->sealed) {
		uint64_t now = pxk_time_ns();
		if (now >= deadline) { pxk_mutex_unlock(p->lock); return X_ETIMEDOUT; }
		(void)pxk_cond_wait(p->changed, p->lock, (deadline - now + 999) / 1000);
	}
	/* Sealing is one-way; the retained array is immutable for this promise's life. */
	pxk_mutex_unlock(p->lock);
	for (size_t i = 0; i < p->count; ++i) {
		uint64_t now = pxk_time_ns();
		uint32_t left = now >= deadline ? 0 : (uint32_t)((deadline - now + 999999) / 1000000);
		PVRSRV_ERROR result = pvr_sync_fence_wait(p->fences[i], left);
		if (result == PVRSRV_ERROR_TIMEOUT) return X_ETIMEDOUT;
		/* An errored hardware checkpoint is also terminal: the GPU no longer
		 * writes it. Metal reports the command error to its own client. */
		if (result != PVRSRV_OK && result != PVRSRV_ERROR_BAD_SYNC_STATE) return X_EFAULT;
	}
	return 0;
}

static int surface_producer_seal(void *arg)
{
	struct pvr_surface_producer *p = arg;
	if (!p) return X_EINVAL;
	pxk_mutex_lock(p->lock);
	if (p->sealed) { pxk_mutex_unlock(p->lock); return 0; }
	/* No other operation takes the promise lock while holding g_native_lock. */
	pxk_mutex_lock(g_native_lock);
	size_t count = 0;
	for (struct pvr_native_fence *f = g_native_active; f; f = f->next)
		if (f->producer_pid == p->pid) ++count;
	if (count > PVR_SURFACE_FENCE_MAX) {
		pxk_mutex_unlock(g_native_lock); pxk_mutex_unlock(p->lock); return X_EBUSY;
	}
	struct pvr_native_fence **fences = count ? OSAllocZMem(count * sizeof(*fences)) : NULL;
	if (count && !fences) {
		pxk_mutex_unlock(g_native_lock); pxk_mutex_unlock(p->lock); return X_ENOMEM;
	}
	size_t at = 0;
	for (struct pvr_native_fence *f = g_native_active; f; f = f->next) {
		if (f->producer_pid != p->pid) continue;
		native_retain(f);
		fences[at++] = f;
	}
	pxk_mutex_unlock(g_native_lock);
	p->fences = fences; p->count = count; p->sealed = 1;
	pxk_cond_broadcast(p->changed);
	pxk_mutex_unlock(p->lock);
	return 0;
}

static void surface_producer_close(void *arg)
{
	if (!arg) return;
	int error = surface_producer_seal(arg);
	/* On allocation failure the surface remains unavailable, rather than
	 * becoming writable while the GPU might still access it. Waits are bounded. */
	if (error) PVRXnuLogf("PVRKM: surface producer close could not capture checkpoints: %d", error);
	surface_producer_release(arg);
}

static int surface_producer_begin(void **out, struct mapple_pvr_surface_begin *request)
{
	if (*out) return X_EBUSY;
	if (request->flags || !request->count || request->count > MAPPLE_PVR_SURFACE_MAX) return X_EINVAL;
	void *surfaces[MAPPLE_PVR_SURFACE_MAX] = {0};
	int error = 0;
	for (unsigned i = 0; i < request->count; ++i) {
		for (unsigned j = 0; j < i; ++j)
			if (request->ids[i] == request->ids[j]) { error = X_EINVAL; goto release_surfaces; }
		uint64_t size; void *address; int cached;
		surfaces[i] = pxk_surface_acquire(request->ids[i], &size, &address, &cached);
		if (!surfaces[i]) { error = X_ENOENT; goto release_surfaces; }
	}
	struct pvr_surface_producer *p = OSAllocZMem(sizeof(*p));
	if (!p) { error = X_ENOMEM; goto release_surfaces; }
	p->refs = 1; p->pid = pxk_pid();
	p->lock = pxk_mutex_alloc(); p->changed = pxk_cond_alloc();
	if (!p->lock || !p->changed) {
		if (p->lock) pxk_mutex_free(p->lock);
		if (p->changed) pxk_cond_free(p->changed);
		OSFreeMem(p); error = X_ENOMEM; goto release_surfaces;
	}
	for (unsigned i = 0; i < request->count; ++i) {
		error = pxk_surface_set_fence(surfaces[i], p, surface_producer_retain,
		    surface_producer_release, surface_producer_idle, surface_producer_wait);
		if (error) { surface_producer_close(p); goto release_surfaces; }
		pxk_surface_before_read(surfaces[i]);
		pxk_surface_wrote(surfaces[i]);
	}
	*out = p;
release_surfaces:
	for (unsigned i = 0; i < request->count; ++i)
		if (surfaces[i]) pxk_surface_release(surfaces[i]);
	return error;
}
