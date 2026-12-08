/*
 * Host (macOS) implementation of the pxk_* primitives (xnu/pvr_xnu_os.h) for the pvrsrvkm harness:
 * pthreads, malloc, and a fake device: a 1 MiB register file whose RGX_CR_CORE_ID reads BVNC 35.3.408.101 and a
 * malloc'd "carve-out" whose physical address is its virtual address. User space is this process: copyin/out
 * are memcpy and a "user mapping" of carve-out pages is their identity address.
 */
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <fcntl.h>
#include <sched.h>
#include <execinfo.h>
#include <sys/event.h>
#include <sys/ioctl.h>
#include <sys/stat.h>

#include "pvr_xnu_entry.h"
#include "pvr_fence_ioctl.h"

#include "pvr_xnu_os.h"

#define HOST_REG_SIZE   (1u << 20)
#define HOST_CARVE_SIZE (64u << 20)

static void *g_regs;
static void *g_carve;
int g_host_verbose;

/* The hardware-free harness has no IOSurface kernel descriptors. */
void *pxk_surface_acquire(uint32_t id, uint64_t *size, void **kva, int *cached)
{ (void)id; (void)size; (void)kva; (void)cached; return NULL; }
void *pxk_user_memory_acquire(uint64_t address, uint64_t length, int read_only, void **kva)
{ (void)address; (void)length; (void)read_only; (void)kva; return NULL; }
int pxk_surface_read_only(void *p) { (void)p; abort(); }
void pxk_surface_retain(void *p) { (void)p; abort(); }
void pxk_surface_release(void *p) { (void)p; abort(); }
uint64_t pxk_surface_phys(void *p, size_t offset) { (void)p; (void)offset; abort(); }
void *pxk_surface_descriptor(void *p) { (void)p; abort(); }
void pxk_surface_before_read(void *p) { (void)p; abort(); }
void pxk_surface_wrote(void *p) { (void)p; abort(); }
int pxk_surface_seed_bump(uint32_t id) { (void)id; return ENOENT; }
enum pxk_zero_result pxk_surface_zero(void *p) { (void)p; return PXK_ZERO_UNSUPPORTED; }
int pxk_metal_publish(void) { return ENOTSUP; }
int pxk_surface_set_fence(void *p, void *f, void (*hold)(void *), void (*drop)(void *),
    int (*idle)(void *), int (*wait)(void *, uint32_t))
{ (void)p; (void)f; (void)hold; (void)drop; (void)idle; (void)wait; return ENOTSUP; }
int pxk_dmabuf_fd_create(void *p, void (*retain)(void *), void (*release)(void *), int *fd)
{ (void)p; (void)retain; (void)release; *fd = -1; return ENOTSUP; }
int pxk_dmabuf_fd_acquire(int fd, void **p) { (void)fd; (void)p; return EBADF; }

/* ---- heap: size header so pxk_free needs no size (as in the kernel implementation) ---- */
void *pxk_malloc(size_t size)
{
	size_t *p = malloc(size + 16);
	if (!p) {
		return NULL;
	}
	p[0] = size;
	return (char *)p + 16;
}
void *pxk_zalloc(size_t size)
{
	void *p = pxk_malloc(size);
	if (p) {
		memset(p, 0, size);
	}
	return p;
}
void pxk_free(void *p)
{
	if (p) {
		free((char *)p - 16);
	}
}

/* ---- memory ---- */
void *pxk_map_phys(uint64_t pa, size_t len, enum pxk_cache cache)
{
	(void)len;
	(void)cache;
	return (void *)(uintptr_t)pa;   /* identity: "physical" addresses are host pointers */
}
int pxk_unmap_phys(void *va, size_t len)
{
	(void)va;
	(void)len;
	return 0;
}
void *pxk_contig_alloc(size_t len, uint64_t *pa, void **cookie)
{
	void *p = NULL;
	if (posix_memalign(&p, 16384, len) != 0) {
		return NULL;
	}
	memset(p, 0, len);
	*pa = (uint64_t)(uintptr_t)p;
	*cookie = p;
	return p;
}
void pxk_contig_free(void *cookie)
{
	free(cookie);
}
/* The bridge test observes the cache policy at both ends of a real UMA PMR. */
static _Thread_local void *last_pages, *last_user_map;
static _Thread_local enum pxk_cache last_pages_cache, last_user_cache;

int pvr_host_mapping_has_cache(void *address, enum pxk_cache expected)
{
	return address == last_pages && address == last_user_map &&
	    last_pages_cache == expected && last_user_cache == expected;
}

/* Allow the PMR bridge regression to model a known order of wired host pages.
 * Each reported address still belongs to the allocation. Only the test thread
 * changes the order, before a synchronous bridge call. */
static _Thread_local const unsigned *test_page_order;
static _Thread_local size_t test_page_count;
static _Thread_local void *test_page_cookie;

void pvr_host_set_page_order(const unsigned *order, size_t count)
{
	test_page_order = order;
	test_page_count = count;
	test_page_cookie = NULL;
}

/* Normal host pages are one contiguous allocation; "physical" = virtual. */
void *pxk_pages_alloc(size_t len, enum pxk_cache cache, void **kva)
{
	void *p = NULL;
	int test_layout = test_page_order && !test_page_cookie && len / 16384 == test_page_count;
	size_t alignment = test_layout ? 65536 : 16384;
	if ((cache != PXK_CACHE_WC && cache != PXK_CACHE_CACHED) || posix_memalign(&p, alignment, len) != 0) {
		return NULL;
	}
	memset(p, 0, len);
	*kva = p;
	if (test_layout) test_page_cookie = p;
	last_pages = p;
	last_pages_cache = cache;
	return p;
}
uint64_t pxk_pages_phys(void *cookie, size_t offset)
{
	if (cookie == test_page_cookie && test_page_order) {
		size_t page = offset / 16384;
		if (page >= test_page_count || test_page_order[page] >= test_page_count) return 0;
		offset = (size_t)test_page_order[page] * 16384 + offset % 16384;
	}
	return (uint64_t)(uintptr_t)cookie + offset;
}
void pxk_pages_free(void *cookie)
{
	free(cookie);
}
int pxk_user_map(void *backing, size_t length, const uint64_t *pa, uint32_t npages, uint32_t page_shift, enum pxk_cache cache, int writable,
    int fixed, uint64_t *uaddr, void **cookie)
{
	if (fixed) {
		return ENOTSUP;
	}
	(void)writable;
	/* Both host heaps provide contiguous memory. */
	if (!npages || !length || (backing && (uintptr_t)backing != pa[0])) {
		return EINVAL;
	}
	for (uint32_t i = 1; i < npages; i++) {
		if (pa[i] != pa[0] + ((uint64_t)i << page_shift)) {
			return EINVAL;
		}
	}
	*uaddr = pa[0];
	*cookie = (void *)(uintptr_t)pa[0];
	last_user_map = *cookie;
	last_user_cache = cache;
	return 0;
}
void pxk_user_unmap(void *cookie)
{
	(void)cookie;
}
void pxk_dcache_clean(const void *va, size_t len) { (void)va; (void)len; }
void pxk_dcache_flush(const void *va, size_t len) { (void)va; (void)len; }
void pxk_dcache_invalidate(const void *va, size_t len) { (void)va; (void)len; }
uint32_t pxk_dcache_line(void) { return 64; }
uint64_t pxk_ram_size(void) { return 6ull << 30; }

/* ---- locks: recursive-safe ownership check via owner field ---- */
struct hmutex {
	pthread_mutex_t m;
	int held;
};
/* Each native reader is an actual read-only pipe endpoint. The write-side
 * EV_EOF is delivered only after the last dup/hold of that reader is closed.
 * One kqueue handles final-close callbacks for the whole host process. */
struct host_descriptor {
	struct host_descriptor *next;
	dev_t dev;
	ino_t ino;
	int reader, writer;
	int published, timeline;
	void *payload;
	void (*retain)(void *);
	void (*release)(void *);
};

struct host_signal {
	int writer;
	int native;
};

static pthread_mutex_t descriptor_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_once_t descriptor_once = PTHREAD_ONCE_INIT;
static struct host_descriptor *descriptors;
static int descriptor_queue = -1;
static int descriptor_init_error;

static void *descriptor_reaper(void *unused)
{
	(void)unused;
	for (;;) {
		struct kevent event;
		int n = kevent(descriptor_queue, NULL, 0, &event, 1, NULL);
		if (n < 0 && errno == EINTR) continue;
		if (n != 1) abort();
		if (!(event.flags & EV_EOF)) continue;

		struct host_descriptor *d = event.udata;
		pthread_mutex_lock(&descriptor_lock);
		struct host_descriptor **link = &descriptors;
		while (*link != d) link = &(*link)->next;
		*link = d->next;
		void *payload = d->payload;
		pthread_mutex_unlock(&descriptor_lock);
		close(d->writer);
		if (payload) d->release(payload);
		free(d);
	}
}

static void descriptor_init(void)
{
	descriptor_queue = kqueue();
	if (descriptor_queue < 0) {
		descriptor_init_error = errno;
		return;
	}
	if (fcntl(descriptor_queue, F_SETFD, FD_CLOEXEC) < 0) {
		descriptor_init_error = errno;
	} else {
		pthread_t thread;
		descriptor_init_error = pthread_create(&thread, NULL, descriptor_reaper, NULL);
		if (!descriptor_init_error) {
			pthread_detach(thread);
			return;
		}
	}
	close(descriptor_queue);
}

static int host_pipe(int ends[2])
{
	if (pipe(ends) < 0) return errno;
	if (fcntl(ends[0], F_SETFD, FD_CLOEXEC) < 0 ||
	    fcntl(ends[1], F_SETFD, FD_CLOEXEC) < 0 ||
	    fcntl(ends[1], F_SETNOSIGPIPE, 1) < 0) {
		int error = errno;
		close(ends[0]);
		close(ends[1]);
		return error;
	}
	return 0;
}

int pxk_sw_fence_create(int *fd, void **signal_cookie)
{
	if (!fd || !signal_cookie) return EINVAL;
	struct host_signal *s = calloc(1, sizeof(*s));
	if (!s) return ENOMEM;
	int ends[2];
	int error = host_pipe(ends);
	if (error) {
		free(s);
		return error;
	}
	s->writer = ends[1];
	*fd = ends[0];
	*signal_cookie = s;
	return 0;
}

void pxk_sw_fence_signal(void *signal_cookie)
{
	struct host_signal *s = signal_cookie;
	if (s->native) {
		/* Fence consumers wait for readiness; the byte stays there across
		 * repeated poll/select calls. The monitor needs its own writer
		 * until all reader aliases close. */
		ssize_t n;
		do { n = write(s->writer, "1", 1); } while (n < 0 && errno == EINTR);
		if (n != 1 && errno != EPIPE) abort();
	}
	close(s->writer);
	free(s);
}

void pxk_native_fence_error(void *signal_cookie)
{
	struct host_signal *s = signal_cookie;
	/* Stock host pipes cannot return our handset's EV_ERROR. Leave the
	 * reader unready; the driver's checkpoint wait returns BAD_SYNC_STATE. */
	close(s->writer);
	free(s);
}

static int register_descriptor(void *payload, void (*retain)(void *), void (*release)(void *),
    int *fd, struct host_descriptor **reservation, struct host_signal **signal)
{
	pthread_once(&descriptor_once, descriptor_init);
	if (descriptor_init_error) return descriptor_init_error;
	struct host_descriptor *d = calloc(1, sizeof(*d));
	if (!d) return ENOMEM;
	struct host_signal *s = NULL;
	int ends[2];
	int error = host_pipe(ends);
	if (error) goto out;
	struct stat st;
	if (fstat(ends[0], &st) < 0) {
		error = errno;
		goto close_ends;
	}
	d->dev = st.st_dev;
	d->ino = st.st_ino;
	d->reader = ends[0];
	d->writer = ends[1];
	d->timeline = retain == NULL;
	d->published = d->timeline;
	d->payload = payload;
	d->retain = retain;
	d->release = release;
	if (signal) {
		s = malloc(sizeof(*s));
		if (!s) {
			error = ENOMEM;
			goto close_ends;
		}
		s->writer = fcntl(ends[1], F_DUPFD_CLOEXEC, 0);
		if (s->writer < 0) {
			error = errno;
			goto close_ends;
		}
		s->native = 1;
	}
	struct kevent change;
	EV_SET(&change, ends[1], EVFILT_WRITE, EV_ADD | EV_CLEAR, 0, 0, d);
	if (kevent(descriptor_queue, &change, 1, NULL, 0, NULL) < 0) {
		error = errno;
		if (s) close(s->writer);
		goto close_ends;
	}
	if (retain) retain(payload);
	pthread_mutex_lock(&descriptor_lock);
	d->next = descriptors;
	descriptors = d;
	pthread_mutex_unlock(&descriptor_lock);
	if (signal) *signal = s;
	if (reservation) *reservation = d;
	*fd = ends[0];
	return 0;

close_ends:
	close(ends[0]);
	close(ends[1]);
out:
	free(s);
	free(d);
	return error;
}

int pxk_native_fence_reserve(void *payload, void (*retain)(void *), void (*release)(void *),
    int *fd, void **reservation, void **signal_cookie)
{
	if (!payload || !retain || !release || !fd || !reservation || !signal_cookie) return EINVAL;
	struct host_descriptor *d;
	struct host_signal *s;
	int error = register_descriptor(payload, retain, release, fd, &d, &s);
	if (!error) {
		*reservation = d;
		*signal_cookie = s;
	}
	return error;
}

void pxk_native_fence_publish(void *reservation)
{
	struct host_descriptor *d = reservation;
	pthread_mutex_lock(&descriptor_lock);
	d->published = 1;
	pthread_mutex_unlock(&descriptor_lock);
}

void pxk_native_fence_cancel(void *reservation)
{
	struct host_descriptor *d = reservation;
	pthread_mutex_lock(&descriptor_lock);
	int fd = d->reader;
	void *payload = d->payload;
	void (*release)(void *) = d->release;
	d->payload = NULL;
	pthread_mutex_unlock(&descriptor_lock);
	close(fd);
	release(payload);
}

/* Pin the exact open reader across lookup and payload retain, including if
 * the caller closes its descriptor on another thread. Darwin's pipe endpoints
 * have distinct inode numbers, and duplicates preserve the original identity. */
static int acquire_descriptor(int fd, void **out, int timeline, int *held)
{
	int copy = fcntl(fd, F_DUPFD_CLOEXEC, 0);
	if (copy < 0) return errno;
	struct stat st;
	int error = EBADF;
	if (fstat(copy, &st) == 0 && S_ISFIFO(st.st_mode)) {
		pthread_mutex_lock(&descriptor_lock);
		struct host_descriptor *d = descriptors;
		while (d && (d->dev != st.st_dev || d->ino != st.st_ino ||
		    d->timeline != timeline || !d->published)) d = d->next;
		pthread_mutex_unlock(&descriptor_lock);
		if (d) {
			if (!held) d->retain(d->payload);
			*out = d->payload;
			error = 0;
		}
	}
	if (error || !held) close(copy);
	else *held = copy;
	return error;
}

int pvr_host_fence_ioctl(int fd, unsigned long cmd, void *arg)
{
	if (!arg) return EFAULT;
	void *payload;
	int held;
	int error = acquire_descriptor(fd, &payload, 0, &held);
	if (!error) {
		error = pvr_fence_ioctl(payload, cmd, arg);
		close(held);
	}
	return error;
}

int pvr_host_timeline_ioctl(int fd, unsigned long cmd, void *arg)
{
	void *timeline, *hold;
	int error = pxk_native_timeline_acquire(fd, &timeline, &hold);
	if (!error) {
		error = PVRXnuSyncIoctl(timeline, cmd, arg);
		pxk_native_timeline_release(fd, hold);
	}
	return error;
}

int pxk_native_fence_acquire(int fd, void **payload)
{
	if (!payload) return EINVAL;
	return acquire_descriptor(fd, payload, 0, NULL);
}

int pvr_host_timeline_open(int *fd)
{
	if (!fd) return EINVAL;
	void *timeline;
	int error = PVRXnuSyncOpen(&timeline);
	if (!error) {
		error = register_descriptor(timeline, NULL, PVRXnuSyncClose, fd, NULL, NULL);
		if (error) PVRXnuSyncClose(timeline);
	}
	return error;
}

int pxk_native_timeline_acquire(int fd, void **timeline, void **hold)
{
	if (!timeline || !hold) return EINVAL;
	int held;
	int error = acquire_descriptor(fd, timeline, 1, &held);
	if (!error) *hold = (void *)((intptr_t)held + 1);
	return error;
}

void pxk_native_timeline_release(int fd, void *hold)
{
	(void)fd;
	close((int)((intptr_t)hold - 1));
}

void *pxk_mutex_alloc(void)
{
	struct hmutex *m = calloc(1, sizeof(*m));
	if (m) {
		pthread_mutex_init(&m->m, NULL);
	}
	return m;
}
void pxk_mutex_free(void *m)
{
	pthread_mutex_destroy(&((struct hmutex *)m)->m);
	free(m);
}
void pxk_mutex_lock(void *m)
{
	pthread_mutex_lock(&((struct hmutex *)m)->m);
	((struct hmutex *)m)->held = 1;
}
int pxk_mutex_trylock(void *m)
{
	if (pthread_mutex_trylock(&((struct hmutex *)m)->m) == 0) {
		((struct hmutex *)m)->held = 1;
		return 1;
	}
	return 0;
}
void pxk_mutex_unlock(void *m)
{
	((struct hmutex *)m)->held = 0;
	pthread_mutex_unlock(&((struct hmutex *)m)->m);
}
int pxk_mutex_owned(void *m)
{
	return ((struct hmutex *)m)->held;
}
void *pxk_spin_alloc(void) { return pxk_mutex_alloc(); }
void pxk_spin_free(void *s) { pxk_mutex_free(s); }
void pxk_spin_lock(void *s, unsigned long *flags) { *flags = 0; pxk_mutex_lock(s); }
void pxk_spin_unlock(void *s, unsigned long flags) { (void)flags; pxk_mutex_unlock(s); }
void *pxk_rw_alloc(void)
{
	pthread_rwlock_t *rw = calloc(1, sizeof(*rw));
	if (rw) {
		pthread_rwlock_init(rw, NULL);
	}
	return rw;
}
void pxk_rw_free(void *rw) { pthread_rwlock_destroy(rw); free(rw); }
void pxk_rw_lock_shared(void *rw) { pthread_rwlock_rdlock(rw); }
void pxk_rw_unlock_shared(void *rw) { pthread_rwlock_unlock(rw); }
void pxk_rw_lock_excl(void *rw) { pthread_rwlock_wrlock(rw); }
void pxk_rw_unlock_excl(void *rw) { pthread_rwlock_unlock(rw); }

void *pxk_cond_alloc(void)
{
	pthread_cond_t *c = calloc(1, sizeof(*c));
	if (c) {
		pthread_cond_init(c, NULL);
	}
	return c;
}
void pxk_cond_free(void *c) { pthread_cond_destroy(c); free(c); }
int pxk_cond_wait(void *c, void *m, uint64_t timeout_us)
{
	struct hmutex *hm = m;
	int r;
	hm->held = 0;
	if (timeout_us == 0) {
		r = pthread_cond_wait(c, &hm->m);
	} else {
		struct timespec ts;
		clock_gettime(CLOCK_REALTIME, &ts);
		uint64_t ns = (uint64_t)ts.tv_nsec + (timeout_us % 1000000) * 1000;
		ts.tv_sec += (time_t)(timeout_us / 1000000 + ns / 1000000000);
		ts.tv_nsec = (long)(ns % 1000000000);
		r = pthread_cond_timedwait(c, &hm->m, &ts);
	}
	hm->held = 1;
	return r == ETIMEDOUT;
}
void pxk_cond_broadcast(void *c) { pthread_cond_broadcast(c); }

/* ---- time ---- */
uint64_t pxk_time_ns(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}
void pxk_delay_us(uint32_t us) { usleep(us); }
void pxk_sleep_ms(uint32_t ms) { usleep(ms * 1000); }
void pxk_yield(void) { sched_yield(); }

/* ---- threads, work ---- */
struct hthread {
	void (*fn)(void *);
	void *arg;
};
static void *hthread_main(void *a)
{
	struct hthread t = *(struct hthread *)a;
	free(a);
	t.fn(t.arg);
	return NULL;
}
int pxk_thread_start(void (*fn)(void *), void *arg, enum pxk_prio prio)
{
	pthread_t th;
	struct hthread *t = malloc(sizeof(*t));
	(void)prio;
	t->fn = fn;
	t->arg = arg;
	if (pthread_create(&th, NULL, hthread_main, t) != 0) {
		free(t);
		return EAGAIN;
	}
	pthread_detach(th);
	return 0;
}
struct hwork {
	void (*fn)(void *);
	void *arg;
	pthread_mutex_t m;
	pthread_cond_t c;
	int pending, quit, running;
	pthread_t th;
};
static void *hwork_main(void *a)
{
	struct hwork *w = a;
	pthread_mutex_lock(&w->m);
	for (;;) {
		while (!w->pending && !w->quit) {
			pthread_cond_wait(&w->c, &w->m);
		}
		if (w->quit) {
			break;
		}
		w->pending = 0;
		w->running = 1;
		pthread_mutex_unlock(&w->m);
		w->fn(w->arg);
		pthread_mutex_lock(&w->m);
		w->running = 0;
	}
	pthread_mutex_unlock(&w->m);
	return NULL;
}
void *pxk_work_alloc(void (*fn)(void *), void *arg)
{
	struct hwork *w = calloc(1, sizeof(*w));
	w->fn = fn;
	w->arg = arg;
	pthread_mutex_init(&w->m, NULL);
	pthread_cond_init(&w->c, NULL);
	pthread_create(&w->th, NULL, hwork_main, w);
	return w;
}
void pxk_work_schedule(void *p)
{
	struct hwork *w = p;
	pthread_mutex_lock(&w->m);
	w->pending = 1;
	pthread_cond_signal(&w->c);
	pthread_mutex_unlock(&w->m);
}
void pxk_work_free(void *p)
{
	struct hwork *w = p;
	pthread_mutex_lock(&w->m);
	w->quit = 1;
	pthread_cond_signal(&w->c);
	pthread_mutex_unlock(&w->m);
	pthread_join(w->th, NULL);
	free(w);
}

/* ---- process ---- */
int pxk_pid(void) { return getpid(); }
uint64_t pxk_tid(void) { uint64_t t; pthread_threadid_np(NULL, &t); return t; }
void pxk_proc_name(char *buf, size_t len) { snprintf(buf, len, "pvrkm_host"); }
uint64_t pxk_task_va_size(void) { return 1ull << 47; }
int pxk_in_interrupt(void) { return 0; }

int pxk_copyin(const void *uaddr, void *kaddr, size_t len)
{
	if (uaddr == NULL) {
		return EFAULT;
	}
	memcpy(kaddr, uaddr, len);
	return 0;
}
int pxk_copyout(const void *kaddr, void *uaddr, size_t len)
{
	if (uaddr == NULL) {
		return EFAULT;
	}
	memcpy(uaddr, kaddr, len);
	return 0;
}

void pxk_log(const char *line)
{
	fprintf(stderr, "[km] %s\n", line);
}
void pxk_backtrace(void)
{
	void *bt[32];
	int n = backtrace(bt, 32);
	backtrace_symbols_fd(bt, n, 2);
}
void pxk_panic(const char *why)
{
	fprintf(stderr, "PANIC: %s\n", why);
	abort();
}

int pxk_firmware_load(const char *name, void **data, size_t *size)
{
	const char *dir = getenv("PVR_FW_DIR");
	char path[512], vdir[480];
	if (!dir && getenv("ACOMPAT_ROOT")) {        /* the android-compat root's vendor/firmware (stock rgx.fw, rgx.sh) */
		snprintf(vdir, sizeof(vdir), "%s/vendor/firmware", getenv("ACOMPAT_ROOT"));
		dir = vdir;
	}
	FILE *f;
	long n;
	snprintf(path, sizeof(path), "%s/%s", dir ? dir : ".", name);
	f = fopen(path, "rb");
	if (!f) {
		return ENOENT;
	}
	fseek(f, 0, SEEK_END);
	n = ftell(f);
	fseek(f, 0, SEEK_SET);
	*data = pxk_malloc((size_t)n);
	*size = fread(*data, 1, (size_t)n, f);
	fclose(f);
	return 0;
}

/* ---- the fake device ---- */
unsigned pxk_client_page_shift(void)
{
	const char *shift = getenv("PVR_HOST_PAGE_SHIFT");
	return shift && !strcmp(shift, "12") ? 12 : PAGE_SHIFT;
}
int pxk_platform_get(struct pxk_platform *p)
{
	if (g_regs == NULL) {
		g_regs = calloc(1, HOST_REG_SIZE);
		/* RGX_CR_CORE_ID (0x20, 64-bit): B 35, V 3, N 408, C 101, as read on the phone */
		*(volatile uint32_t *)((char *)g_regs + 0x20) = 0x01980065;
		*(volatile uint32_t *)((char *)g_regs + 0x24) = 0x00230003;
		posix_memalign(&g_carve, 1 << 21, HOST_CARVE_SIZE);
		memset(g_carve, 0, HOST_CARVE_SIZE);
	}
	memset(p, 0, sizeof(*p));
	p->reg_pa = (uint64_t)(uintptr_t)g_regs;
	p->reg_size = HOST_REG_SIZE;
	p->reg_va = g_regs;
	p->irq = 269;
	p->core_clock_hz = 200000000;
	p->client_page_shift = pxk_client_page_shift();
	if (getenv("PVR_HOST_LMA")) {   /* default UMA, as the phone's default */
		p->carve_pa = (uint64_t)(uintptr_t)g_carve;
		p->carve_size = HOST_CARVE_SIZE;
	}
	p->os_device = (void *)0x1;
	return 0;
}
int pxk_irq_install(int (*lisr)(void *), void *arg)
{
	(void)lisr;
	(void)arg;
	return 0;
}
void pxk_irq_uninstall(void)
{
}
void pxk_irq_stats(uint32_t *calls, uint32_t *handled)
{
	*calls = 0;
	*handled = 0;
}
int pxk_gpu_power(int on)
{
	if (g_host_verbose) {
		fprintf(stderr, "[host] GPU power %s\n", on ? "on" : "off");
	}
	return 0;
}
