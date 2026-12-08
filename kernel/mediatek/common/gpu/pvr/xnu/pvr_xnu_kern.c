/*
 * pvrsrvkm on XNU: the BSD side of the kernel primitives (pvr_xnu_os.h) and the character devices.
 *   - heap, locks, condition sleeps, time, threads, thread_call work, process info, copyin/copyout, log;
 *   - firmware files by vnode I/O from the root file system (as ICNL9922.cpp);
 *   - data cache maintenance by VA;
 *   - /dev/dri/renderD128 and /dev/pvr_sync as devfs clone nodes: each open() gets its own minor, which keys the
 *     per-open services connection (mapple/gpu/android-compat/DEVICE-INTERFACE.md §1).
 * The physical-memory, interrupt and power primitives are IOKit's: iokit/Kernel/arm/PVRKM.cpp.
 * Built only for MT6781 (devonn); started by PVRKM.cpp when the boot-arg mp_pvrkm is set.
 */
#include <pexpert/arm64/board_config.h>

#if defined(MT6781)

#include <stdint.h>
#include <kern/kalloc.h>
#include <kern/locks.h>
#include <kern/thread.h>
#include <kern/thread_call.h>
#include <kern/clock.h>
#include <mach/mach_time.h>
#include <machine/machine_routines.h>
#include <libkern/libkern.h>
#include <pexpert/pexpert.h>
#include <sys/systm.h>
#include <sys/conf.h>
#include <sys/errno.h>
#include <sys/proc.h>
#include <sys/vnode.h>
#include <sys/fcntl.h>
#include <sys/uio.h>
#include <miscfs/devfs/devfs.h>
#include <sys/time.h>
#include <sys/select.h>
#include <sys/pipe.h>
#include <sys/file_internal.h>
#include <sys/sysctl.h>

#include "pvr_xnu_os.h"
#include "pvr_xnu_entry.h"

extern vnode_t rootvnode;
extern wait_result_t thread_block(thread_continue_t continuation);
extern kern_return_t kernel_thread_start_priority(thread_continue_t continuation, void *parameter, integer_t priority,
    thread_t *new_thread);

static LCK_GRP_DECLARE(pvr_lck_grp, "pvrsrvkm");

static int pvr_guest_page_sysctl(__unused struct sysctl_oid *oidp, __unused void *arg1,
    __unused int arg2, struct sysctl_req *req)
{
	int shift = (int)pxk_client_page_shift();
	return SYSCTL_OUT(req, &shift, sizeof(shift));
}
SYSCTL_PROC(_kern, OID_AUTO, mapple_pvr_guest_page_shift,
    CTLTYPE_INT | CTLFLAG_RD | CTLFLAG_ANYBODY | CTLFLAG_LOCKED,
    0, 0, pvr_guest_page_sysctl, "I", "Android/DDK page shift; native VM pages remain unchanged");

extern int PVRXnuGpuUtil(uint64_t *active, uint64_t *blocked, uint64_t *idle);   /* pvr_xnu_module.c */
static LCK_MTX_DECLARE(pvr_util_lock, &pvr_lck_grp);

/* "active% blocked% idle% (ticks)" of the GPU since the previous read (firmware utilisation counters) */
static int pvr_util_sysctl(__unused struct sysctl_oid *oidp, __unused void *arg1,
    __unused int arg2, struct sysctl_req *req)
{
	uint64_t a = 0, b = 0, i = 0;
	char s[128];
	lck_mtx_lock(&pvr_util_lock);
	int err = PVRXnuGpuUtil(&a, &b, &i);
	lck_mtx_unlock(&pvr_util_lock);
	uint64_t t = a + b + i;
	if (err) {
		snprintf(s, sizeof(s), "unavailable (%d)", err);
	} else {
		snprintf(s, sizeof(s), "active %llu%% blocked %llu%% idle %llu%% (%llu %llu %llu)", t ? a * 100 / t : 0,
		    t ? b * 100 / t : 0, t ? i * 100 / t : 0, a, b, i);
	}
	return SYSCTL_OUT(req, s, strlen(s) + 1);
}
SYSCTL_PROC(_kern, OID_AUTO, mapple_pvr_util, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    0, 0, pvr_util_sysctl, "A", "GPU active/blocked/idle since the previous read");

/* ------------------------------------------------------------------ heap */

#define PXK_HDR 16

void *
pxk_malloc(size_t size)
{
	uint8_t *p = kalloc_data(size + PXK_HDR, Z_WAITOK);
	if (p == NULL) {
		return NULL;
	}
	*(size_t *)(void *)p = size;
	return p + PXK_HDR;
}

void *
pxk_zalloc(size_t size)
{
	uint8_t *p = kalloc_data(size + PXK_HDR, Z_WAITOK | Z_ZERO);
	if (p == NULL) {
		return NULL;
	}
	*(size_t *)(void *)p = size;
	return p + PXK_HDR;
}

void
pxk_free(void *v)
{
	uint8_t *p;
	if (v == NULL) {
		return;
	}
	p = (uint8_t *)v - PXK_HDR;
	kfree_data(p, *(size_t *)(void *)p + PXK_HDR);
}

/* ------------------------------------------------------------------ locks */

struct pxk_mtx {
	lck_mtx_t mtx;
	volatile int held;
};

int
pxk_sw_fence_create(int *fd, void **signal_cookie)
{
	struct pipe *write_end;
	int error = pipe_oneshot_create(fd, &write_end);
	if (!error) {
		*signal_cookie = write_end;
	}
	return error;
}

static const char pvr_fence_owner;
static const char pvr_dmabuf_owner;

int
pxk_dmabuf_fd_create(void *payload, void (*retain)(void *), void (*release)(void *), int *fd)
{
	struct pipe_oneshot_reservation *r;
	struct pipe *writer;
	int error = pipe_oneshot_reserve(&pvr_dmabuf_owner, payload, retain, release, NULL, fd, &r, &writer);
	if (error) return error;
	pipe_oneshot_publish(r);
	/* This fd owns memory, not a pending fence. Synchronization is separate. */
	pipe_oneshot_signal(writer);
	return 0;
}

int pxk_dmabuf_fd_acquire(int fd, void **payload)
{
	return pipe_oneshot_acquire(&pvr_dmabuf_owner, fd, payload);
}

#include "pvr_fence_ioctl.h"

int
pxk_native_fence_reserve(void *payload, void (*retain)(void *), void (*release)(void *),
    int *fd, void **reservation, void **signal_cookie)
{
	struct pipe_oneshot_reservation *r;
	struct pipe *writer;
	if (!reservation || !signal_cookie) return EINVAL;
	int error = pipe_oneshot_reserve(&pvr_fence_owner, payload, retain, release, pvr_fence_ioctl, fd, &r, &writer);
	if (!error) {
		*reservation = r;
		*signal_cookie = writer;
	}
	return error;
}

void pxk_native_fence_publish(void *r) { pipe_oneshot_publish(r); }
void pxk_native_fence_cancel(void *r) { pipe_oneshot_cancel(r); }
int pxk_native_fence_acquire(int fd, void **payload) { return pipe_oneshot_acquire(&pvr_fence_owner, fd, payload); }
void pxk_native_fence_error(void *writer) { pipe_oneshot_fail(writer); }

void
pxk_sw_fence_signal(void *signal_cookie)
{
	pipe_oneshot_signal(signal_cookie);
}

void *
pxk_mutex_alloc(void)
{
	struct pxk_mtx *m = kalloc_type(struct pxk_mtx, Z_WAITOK | Z_ZERO);
	if (m) {
		lck_mtx_init(&m->mtx, &pvr_lck_grp, LCK_ATTR_NULL);
	}
	return m;
}

void
pxk_mutex_free(void *v)
{
	struct pxk_mtx *m = v;
	lck_mtx_destroy(&m->mtx, &pvr_lck_grp);
	kfree_type(struct pxk_mtx, m);
}

void
pxk_mutex_lock(void *v)
{
	struct pxk_mtx *m = v;
	lck_mtx_lock(&m->mtx);
	m->held = 1;
}

int
pxk_mutex_trylock(void *v)
{
	struct pxk_mtx *m = v;
	if (lck_mtx_try_lock(&m->mtx)) {
		m->held = 1;
		return 1;
	}
	return 0;
}

void
pxk_mutex_unlock(void *v)
{
	struct pxk_mtx *m = v;
	m->held = 0;
	lck_mtx_unlock(&m->mtx);
}

int
pxk_mutex_owned(void *v)
{
	return ((struct pxk_mtx *)v)->held;
}

struct pxk_spin {
	lck_spin_t spin;
};

void *
pxk_spin_alloc(void)
{
	struct pxk_spin *s = kalloc_type(struct pxk_spin, Z_WAITOK | Z_ZERO);
	if (s) {
		lck_spin_init(&s->spin, &pvr_lck_grp, LCK_ATTR_NULL);
	}
	return s;
}

void
pxk_spin_free(void *v)
{
	struct pxk_spin *s = v;
	lck_spin_destroy(&s->spin, &pvr_lck_grp);
	kfree_type(struct pxk_spin, s);
}

void
pxk_spin_lock(void *v, unsigned long *flags)
{
	*flags = ml_set_interrupts_enabled(FALSE) ? 1 : 0;
	lck_spin_lock(&((struct pxk_spin *)v)->spin);
}

void
pxk_spin_unlock(void *v, unsigned long flags)
{
	lck_spin_unlock(&((struct pxk_spin *)v)->spin);
	(void)ml_set_interrupts_enabled(flags ? TRUE : FALSE);
}

struct pxk_rw {
	lck_rw_t rw;
};

void *
pxk_rw_alloc(void)
{
	struct pxk_rw *r = kalloc_type(struct pxk_rw, Z_WAITOK | Z_ZERO);
	if (r) {
		lck_rw_init(&r->rw, &pvr_lck_grp, LCK_ATTR_NULL);
	}
	return r;
}

void
pxk_rw_free(void *v)
{
	struct pxk_rw *r = v;
	lck_rw_destroy(&r->rw, &pvr_lck_grp);
	kfree_type(struct pxk_rw, r);
}

void
pxk_rw_lock_shared(void *v)
{
	lck_rw_lock_shared(&((struct pxk_rw *)v)->rw);
}

void
pxk_rw_unlock_shared(void *v)
{
	lck_rw_unlock_shared(&((struct pxk_rw *)v)->rw);
}

void
pxk_rw_lock_excl(void *v)
{
	lck_rw_lock_exclusive(&((struct pxk_rw *)v)->rw);
}

void
pxk_rw_unlock_excl(void *v)
{
	lck_rw_unlock_exclusive(&((struct pxk_rw *)v)->rw);
}

/* ------------------------------------------------------------------ condition sleeps */

struct pxk_cond {
	uint64_t event;         /* its address is the wait event */
};

void *
pxk_cond_alloc(void)
{
	return kalloc_type(struct pxk_cond, Z_WAITOK | Z_ZERO);
}

void
pxk_cond_free(void *v)
{
	struct pxk_cond *c = v;
	kfree_type(struct pxk_cond, c);
}

int
pxk_cond_wait(void *c, void *mv, uint64_t timeout_us)
{
	struct pxk_mtx *m = mv;
	wait_result_t wr;
	m->held = 0;
	if (timeout_us == 0) {
		wr = lck_mtx_sleep(&m->mtx, LCK_SLEEP_DEFAULT, (event_t)c, THREAD_UNINT);
	} else {
		uint64_t deadline;
		clock_interval_to_deadline((uint32_t)(timeout_us > 0xffffffffull ? 0xffffffffu : timeout_us),
		    NSEC_PER_USEC, &deadline);
		wr = lck_mtx_sleep_deadline(&m->mtx, LCK_SLEEP_DEFAULT, (event_t)c, THREAD_UNINT, deadline);
	}
	m->held = 1;
	return wr == THREAD_TIMED_OUT ? 1 : 0;
}

void
pxk_cond_broadcast(void *c)
{
	wakeup(c);             /* = thread_wakeup((event_t)c), what lck_mtx_sleep waits on */
}

/* ------------------------------------------------------------------ time */

uint64_t
pxk_time_ns(void)
{
	uint64_t ns;
	absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
	return ns;
}

void
pxk_delay_us(uint32_t us)
{
	delay(us);
}

void
pxk_sleep_ms(uint32_t ms)
{
	delay_for_interval(ms, NSEC_PER_MSEC);
}

void
pxk_yield(void)
{
	(void)thread_block(THREAD_CONTINUE_NULL);
}

/* ------------------------------------------------------------------ threads and work */

struct pxk_thread_arg {
	void (*fn)(void *);
	void *arg;
};

static void
pxk_thread_main(void *p, wait_result_t wr __unused)
{
	struct pxk_thread_arg *ap = p;
	struct pxk_thread_arg a = *ap;
	kfree_type(struct pxk_thread_arg, ap);
	a.fn(a.arg);
	/* returning from the continuation terminates the kernel thread */
}

int
pxk_thread_start(void (*fn)(void *), void *arg, enum pxk_prio prio)
{
	struct pxk_thread_arg *a = kalloc_type(struct pxk_thread_arg, Z_WAITOK | Z_ZERO);
	thread_t t;
	integer_t pri = prio == PXK_PRIO_HIGH ? 90 : prio == PXK_PRIO_LOW ? 60 : 81;   /* BASEPRI_KERNEL 81 */
	if (a == NULL) {
		return ENOMEM;
	}
	a->fn = fn;
	a->arg = arg;
	if (kernel_thread_start_priority(pxk_thread_main, a, pri, &t) != KERN_SUCCESS) {
		kfree_type(struct pxk_thread_arg, a);
		return EAGAIN;
	}
	thread_deallocate(t);
	return 0;
}

struct pxk_work {
	thread_call_t call;
	void (*fn)(void *);
	void *arg;
};

static void
pxk_work_main(thread_call_param_t p0, thread_call_param_t p1 __unused)
{
	struct pxk_work *w = p0;
	w->fn(w->arg);
}

void *
pxk_work_alloc(void (*fn)(void *), void *arg)
{
	struct pxk_work *w = kalloc_type(struct pxk_work, Z_WAITOK | Z_ZERO);
	if (w == NULL) {
		return NULL;
	}
	w->fn = fn;
	w->arg = arg;
	w->call = thread_call_allocate_with_options(pxk_work_main, w, THREAD_CALL_PRIORITY_KERNEL_HIGH,
	    THREAD_CALL_OPTIONS_ONCE);
	if (w->call == NULL) {
		kfree_type(struct pxk_work, w);
		return NULL;
	}
	return w;
}

void
pxk_work_schedule(void *v)
{
	(void)thread_call_enter(((struct pxk_work *)v)->call);
}

void
pxk_work_free(void *v)
{
	struct pxk_work *w = v;
	(void)thread_call_cancel_wait(w->call);
	(void)thread_call_free(w->call);
	kfree_type(struct pxk_work, w);
}

/* ------------------------------------------------------------------ process, user memory, log */

int
pxk_pid(void)
{
	return proc_selfpid();
}

uint64_t
pxk_tid(void)
{
	return thread_tid(current_thread());
}

void
pxk_proc_name(char *buf, size_t len)
{
	proc_selfname(buf, (int)len);
}

uint64_t
pxk_task_va_size(void)
{
	return 0xfc0000000ull;          /* arm64 iOS user VA limit (MACH_VM_MAX_ADDRESS) */
}

int
pxk_in_interrupt(void)
{
	return ml_at_interrupt_context() ? 1 : 0;
}

int
pxk_copyin(const void *uaddr, void *kaddr, size_t len)
{
	return copyin((user_addr_t)(uintptr_t)uaddr, kaddr, len);
}

int
pxk_copyout(const void *kaddr, void *uaddr, size_t len)
{
	return copyout(kaddr, (user_addr_t)(uintptr_t)uaddr, len);
}

void
pxk_log(const char *line)
{
	printf("%s\n", line);
}

void
pxk_backtrace(void)
{
	printf("PVRKM: (no backtrace)\n");
}

void
pxk_panic(const char *why)
{
	panic("%s", why);
}

/* ------------------------------------------------------------------ data cache by VA */

uint32_t
pxk_dcache_line(void)
{
	uint64_t ctr;
	__asm__ volatile ("mrs %0, ctr_el0" : "=r"(ctr));
	return 4u << ((ctr >> 16) & 0xf);
}

#define PXK_DC_LOOP(op, va, len) do { \
	uintptr_t _l = pxk_dcache_line(), _e = (uintptr_t)(va) + (len); \
	for (uintptr_t _a = (uintptr_t)(va) & ~(_l - 1); _a < _e; _a += _l) { \
	        __asm__ volatile ("dc " op ", %0" : : "r"(_a) : "memory"); \
	} \
	__asm__ volatile ("dsb sy" : : : "memory"); \
} while (0)

void
pxk_dcache_clean(const void *va, size_t len)
{
	PXK_DC_LOOP("cvac", va, len);
}

void
pxk_dcache_flush(const void *va, size_t len)
{
	PXK_DC_LOOP("civac", va, len);
}

void
pxk_dcache_invalidate(const void *va, size_t len)
{
	/* civac, not ivac: ivac would drop dirty lines that share a cache line with the range's ends */
	PXK_DC_LOOP("civac", va, len);
}

/* ------------------------------------------------------------------ firmware files */

#include <libkern/crypto/sha2.h>

static int factory_matches(const void *data, size_t size, size_t expected_size, const uint8_t expected[32])
{
	if (!data || size != expected_size) return 0;
	uint8_t digest[SHA256_DIGEST_LENGTH];
	SHA256_CTX ctx;
	SHA256_Init(&ctx);
	SHA256_Update(&ctx, data, size);
	SHA256_Final(digest, &ctx);
	return memcmp(digest, expected, sizeof(digest)) == 0;
}

int pxk_factory_rgx_firmware(const void *data, size_t size)
{
	static const uint8_t digest[32] = {0x8f, 0xe7, 0xab, 0xee, 0xe0, 0x23, 0x27, 0xce, 0x1c, 0xe1, 0x0a, 0xfb, 0x65, 0x51, 0x52, 0xd7, 0x77, 0x9d, 0xe7, 0xfe, 0xfa, 0xa8, 0x4c, 0xfa, 0x69, 0xf7, 0x57, 0xed, 0xf4, 0xa9, 0x79, 0x81};
	return factory_matches(data, size, 118784, digest);
}

static int factory_shader(const void *data, size_t size)
{
	static const uint8_t digest[32] = {0x93, 0xe4, 0xd2, 0x22, 0xba, 0x2e, 0xe0, 0x84, 0xbd, 0xd4, 0xaa, 0x58, 0x49, 0x98, 0xb0, 0xd1, 0x16, 0x93, 0x10, 0x04, 0x9b, 0x78, 0x86, 0x3e, 0x05, 0x8c, 0xe0, 0x42, 0xe5, 0x1d, 0xfb, 0x7a};
	return factory_matches(data, size, 707444, digest);
}

#define PVR_FW_MAX (4u << 20)

int
pxk_firmware_load(const char *name, void **data, size_t *size)
{
	static const char *const dirs[] = { "/usr/share/firmware/pvr/", "/System/Library/Firmware/pvr/" };
	vfs_context_t ctx = vfs_context_kernel();
	char path[256];
	int err = ENOENT;

	bool firmware = !strcmp(name, "rgx.fw") || !strcmp(name, "rgx.fw.35.3.408.101") ||
	    !strcmp(name, "rgx.fw.35.3p.408.101");
	bool shader = !strcmp(name, "rgx.sh") || !strcmp(name, "rgx.sh.35.3.408.101") ||
	    !strcmp(name, "rgx.sh.35.3p.408.101");
	if (!firmware && !shader) return ENOENT;
	if (__atomic_load_n(&rootvnode, __ATOMIC_ACQUIRE) == NULLVP) {
		return EAGAIN;
	}
	for (unsigned i = 0; i < sizeof(dirs) / sizeof(dirs[0]); i++) {
		vnode_t vp = NULLVP;
		off_t fsize = 0;
		int resid = 0;
		snprintf(path, sizeof(path), "%s%s", dirs[i], name);
		err = vnode_open(path, FREAD, 0, 0, &vp, ctx);
		if (err != 0) {
			continue;
		}
		{
			struct vnode_attr va;
			VATTR_INIT(&va);
			VATTR_WANTED(&va, va_data_size);
			err = vnode_getattr(vp, &va, ctx);
			fsize = (off_t)va.va_data_size;
		}
		if (err == 0 && (fsize <= 0 || fsize > PVR_FW_MAX)) {
			err = EFBIG;
		}
		if (err == 0) {
			*data = pxk_malloc((size_t)fsize);
			err = *data ? 0 : ENOMEM;
		}
		if (err == 0) {
			err = vn_rdwr(UIO_READ, vp, (caddr_t)*data, (int)fsize, 0, UIO_SYSSPACE, IO_NODELOCKED,
			    vfs_context_ucred(ctx), &resid, vfs_context_proc(ctx));
			if (err != 0 || resid != 0) {
				pxk_free(*data);
				*data = NULL;
				err = err ? err : EIO;
			}
		}
		vnode_close(vp, FREAD, ctx);
		if (err == 0 && !(firmware ? pxk_factory_rgx_firmware(*data,(size_t)fsize) : factory_shader(*data,(size_t)fsize))) {
			printf("PVRKM: factory digest rejected %s\n", name);
			pxk_free(*data);
			*data = NULL;
			return EAUTH;
		}
		if (err == 0) {
			*size = (size_t)fsize;
			printf("PVRKM: firmware %s: %lld bytes\n", path, (long long)fsize);
			return 0;
		}
	}
	printf("PVRKM: firmware %s not loaded (%d)\n", name, err);
	return err;
}

/* ------------------------------------------------------------------ character devices */

#define PVR_MAX_OPEN 256
#define PVR_SLOT_RESERVED ((void *)1)
/*
 * devfs asks the clone function for a minor on every lookup of the node, a stat(2) or access(2) included, and never
 * says when such a vnode goes away unopened: its slot stayed reserved for good. They added up (runningboardd stats
 * the node) until the 64 minors were gone and every later open failed (and hung, before devfs_dntovn's fix). A slot
 * reserved more than PVR_RESERVE_SECS ago that no open took is free again; an open on a reused minor shares it as a
 * dup does, as before.
 */
#define PVR_RESERVE_SECS 10

static LCK_MTX_DECLARE(pvr_dev_lock, &pvr_lck_grp);
static void *pvr_render_files[PVR_MAX_OPEN];
static void *pvr_sync_files[PVR_MAX_OPEN];
static uint64_t pvr_render_reserved[PVR_MAX_OPEN], pvr_sync_reserved[PVR_MAX_OPEN];   /* mach time of the reservation */
static uint64_t pvr_slots_reclaimed;
static int pvr_render_major = -1, pvr_sync_major = -1;

static int
pvr_clone(void **table, uint64_t *reserved, int action)
{
	int r = -1;
	if (action != DEVFS_CLONE_ALLOC) {
		return -1;
	}
	uint64_t now = mach_absolute_time(), stale;
	nanoseconds_to_absolutetime((uint64_t)PVR_RESERVE_SECS * NSEC_PER_SEC, &stale);
	lck_mtx_lock(&pvr_dev_lock);
	for (int pass = 0; pass < 2 && r < 0; pass++) {
		for (int i = 0; i < PVR_MAX_OPEN; i++) {
			bool old = pass == 1 && table[i] == PVR_SLOT_RESERVED && now - reserved[i] > stale;
			if (table[i] == NULL || old) {
				pvr_slots_reclaimed += old;
				table[i] = PVR_SLOT_RESERVED;
				reserved[i] = now;
				r = i;
				break;
			}
		}
	}
	lck_mtx_unlock(&pvr_dev_lock);
	if (r < 0) {
		printf("PVRKM: all %d minors of a node in use (%llu stale reservations reclaimed so far)\n", PVR_MAX_OPEN,
		    pvr_slots_reclaimed);
	}
	return r;
}

static int
pvr_render_clone(dev_t dev __unused, int action)
{
	return pvr_clone(pvr_render_files, pvr_render_reserved, action);
}

static int
pvr_sync_clone(dev_t dev __unused, int action)
{
	return pvr_clone(pvr_sync_files, pvr_sync_reserved, action);
}

static void *
pvr_slot(void **table, dev_t dev)
{
	int m = minor(dev);
	void *p = NULL;
	if (m < 0 || m >= PVR_MAX_OPEN) {
		return NULL;
	}
	lck_mtx_lock(&pvr_dev_lock);
	p = table[m];
	lck_mtx_unlock(&pvr_dev_lock);
	return p == PVR_SLOT_RESERVED ? NULL : p;
}

/* A held fileproc keeps this exact devfs clone open through fence creation. */
struct pvr_timeline_hold {
	proc_t proc;
	struct fileproc *fp;
	int fd;
};

int
pxk_native_timeline_acquire(int fd, void **timeline, void **hold)
{
	if (!timeline || !hold) return EINVAL;
	proc_t p = proc_self();
	if (!p) return ESRCH;
	struct fileproc *fp;
	int error = fp_get_ftype(p, fd, DTYPE_VNODE, EBADF, &fp);
	if (error == 0) {
		vnode_t vp = fp_get_data(fp);
		error = vnode_getwithref(vp);
		if (error == 0) {
			void *s = NULL;
			if (vnode_vtype(vp) == VCHR) {
				dev_t dev = vnode_specrdev(vp);
				if (major(dev) == pvr_sync_major) s = pvr_slot(pvr_sync_files, dev);
			}
			vnode_put(vp);
			if (s) {
				struct pvr_timeline_hold *h = kalloc_type(struct pvr_timeline_hold, Z_WAITOK);
				if (h) {
					h->proc = p;
					h->fd = fd;
					h->fp = fp;
					*timeline = s;
					*hold = h;
					return 0;
				}
				error = ENOMEM;
			} else {
				error = EBADF;
			}
		}
		fp_drop(p, fd, fp, 0);
	}
	proc_rele(p);
	return error;
}

void
pxk_native_timeline_release(int fd __unused, void *hold)
{
	struct pvr_timeline_hold *h = hold;
	fp_drop(h->proc, h->fd, h->fp, 0);
	proc_rele(h->proc);
	kfree_type(struct pvr_timeline_hold, h);
}

static void
pvr_slot_set(void **table, dev_t dev, void *p)
{
	int m = minor(dev);
	if (m >= 0 && m < PVR_MAX_OPEN) {
		lck_mtx_lock(&pvr_dev_lock);
		table[m] = p;
		lck_mtx_unlock(&pvr_dev_lock);
	}
}

static int
pvr_render_open(dev_t dev, int flags __unused, int devtype __unused, struct proc *p __unused)
{
	void *f = NULL;
	int err;
	if (minor(dev) < 0 || minor(dev) >= PVR_MAX_OPEN) {
		return ENXIO;
	}
	if (pvr_slot(pvr_render_files, dev) != NULL) {
		return 0;               /* already open on this minor (dup/fork share the connection) */
	}
	err = PVRXnuOpen(&f);
	pvr_slot_set(pvr_render_files, dev, err == 0 ? f : NULL);
	return err;
}

static int
pvr_render_close(dev_t dev, int flags __unused, int devtype __unused, struct proc *p __unused)
{
	void *f = pvr_slot(pvr_render_files, dev);
	pvr_slot_set(pvr_render_files, dev, NULL);
	if (f) {
		PVRXnuClose(f);
	}
	return 0;
}

static int
pvr_render_ioctl(dev_t dev, u_long cmd, caddr_t data, int fflag __unused, struct proc *p __unused)
{
	void *f = pvr_slot(pvr_render_files, dev);
	if (f == NULL) {
		return ENXIO;
	}
	return PVRXnuIoctl(f, cmd, data);
}

static int
pvr_sync_open(dev_t dev, int flags __unused, int devtype __unused, struct proc *p __unused)
{
	void *s = NULL;
	int err;
	if (minor(dev) < 0 || minor(dev) >= PVR_MAX_OPEN) {
		return ENXIO;
	}
	if (pvr_slot(pvr_sync_files, dev) != NULL) {
		return 0;
	}
	err = PVRXnuSyncOpen(&s);
	pvr_slot_set(pvr_sync_files, dev, err == 0 ? s : NULL);
	return err;
}

static int
pvr_sync_close(dev_t dev, int flags __unused, int devtype __unused, struct proc *p __unused)
{
	void *s = pvr_slot(pvr_sync_files, dev);
	pvr_slot_set(pvr_sync_files, dev, NULL);
	if (s) {
		PVRXnuSyncClose(s);
	}
	return 0;
}

static int
pvr_sync_ioctl(dev_t dev, u_long cmd, caddr_t data, int fflag __unused, struct proc *p __unused)
{
	void *s = pvr_slot(pvr_sync_files, dev);
	if (s == NULL) {
		return ENXIO;
	}
	return PVRXnuSyncIoctl(s, cmd, data);
}

static const struct cdevsw pvr_render_cdevsw = {
	.d_open = pvr_render_open, .d_close = pvr_render_close, .d_read = eno_rdwrt, .d_write = eno_rdwrt,
	.d_ioctl = pvr_render_ioctl, .d_stop = eno_stop, .d_reset = eno_reset, .d_select = eno_select,
	.d_mmap = eno_mmap, .d_strategy = eno_strat, .d_type = 0
};

static const struct cdevsw pvr_sync_cdevsw = {
	.d_open = pvr_sync_open, .d_close = pvr_sync_close, .d_read = eno_rdwrt, .d_write = eno_rdwrt,
	.d_ioctl = pvr_sync_ioctl, .d_stop = eno_stop, .d_reset = eno_reset, .d_select = eno_select,
	.d_mmap = eno_mmap, .d_strategy = eno_strat, .d_type = 0
};

static int pvr_skip_fw_boot;

static void
pvr_start_thread(void *arg __unused)
{
	char ah[128];
	uint32_t dbg = 0;
	int err;

	/* devfs and the root file system (firmware) come with bsd_init; wait for the root as ICNL9922.cpp does */
	for (int s = 0; s < 120 && __atomic_load_n(&rootvnode, __ATOMIC_ACQUIRE) == NULLVP; s++) {
		delay_for_interval(1000, NSEC_PER_MSEC);
	}
	if (PE_parse_boot_argn("mp_pvrkm_dbg", &dbg, sizeof(dbg)) && dbg) {
		PVRXnuSetVerbose(dbg & 1);
		PVRXnuSetTrace((dbg & 2) != 0);         /* mp_pvrkm_dbg=2: bridge trace */
	}
	if (PE_parse_boot_argn("mp_pvrkm_ah", ah, sizeof(ah))) {
		printf("PVRKM: AppHint %s %s\n", ah, PVRXnuAppHintParse(ah) == 0 ? "set" : "not recognised");
	}
	err = PVRXnuDriverInit(pvr_skip_fw_boot);
	if (err != 0) {
		printf("PVRKM: driver init failed (%d): no device nodes\n", err);
		return;
	}
	pvr_render_major = cdevsw_add(-1, &pvr_render_cdevsw);
	pvr_sync_major = cdevsw_add(-1, &pvr_sync_cdevsw);
	if (pvr_render_major < 0 || pvr_sync_major < 0) {
		printf("PVRKM: cdevsw_add failed (%d, %d)\n", pvr_render_major, pvr_sync_major);
		return;
	}
	void *n1 = devfs_make_node_clone(makedev(pvr_render_major, 0), DEVFS_CHAR, UID_ROOT, GID_WHEEL, 0666,
	    pvr_render_clone, "dri/renderD128");
	void *n2 = devfs_make_node_clone(makedev(pvr_sync_major, 0), DEVFS_CHAR, UID_ROOT, GID_WHEEL, 0666,
	    pvr_sync_clone, "pvr_sync");
	printf("PVRKM: /dev/dri/renderD128 (major %d) %s, /dev/pvr_sync (major %d) %s%s\n", pvr_render_major,
	    n1 ? "made" : "NOT MADE", pvr_sync_major, n2 ? "made" : "NOT MADE",
	    pvr_skip_fw_boot == 1 ? " [connect-only]" : pvr_skip_fw_boot == 2 ? " [init without firmware]" : "");
    uint32_t metal = 0;
    if (PE_parse_boot_argn("mp_pvrmetal", &metal, sizeof(metal)) && metal && n1 && n2) {
        /* The IOKit start method only schedules this thread: the device and its locks do not
         * exist until DriverInit above finishes. Publish after real firmware initialization,
         * here at the end of native driver startup, before graphics clients discover Metal. */
        void *connection = NULL;
        int result = PVRXnuOpen(&connection);
        if (!result) { result = pxk_metal_publish(); PVRXnuClose(connection); }
        printf("PVRKM: boot Metal registration %s (%d)\n", result ? "failed" : "ready", result);
    }

}

void
pvr_xnu_kern_start(int skip_fw_boot)
{
	if (skip_fw_boot) return;
	pvr_skip_fw_boot = 0;
	if (pxk_thread_start(pvr_start_thread, NULL, PXK_PRIO_NORMAL) != 0) {
		printf("PVRKM: no start thread\n");
	}
}

#endif /* MT6781 */
