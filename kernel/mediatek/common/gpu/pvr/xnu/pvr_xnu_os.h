/*
 * pvrsrvkm on XNU: the primitive layer under the DDK's OS functions.
 *
 * The DDK-facing OS layer (xnu/osfunc_xnu.c, event_xnu.c, ...) is plain C over the DDK headers and this file
 * only. These pxk_* primitives are implemented twice:
 *   - in the kernel: pvr_xnu_kern.c (BSD side: locks, threads, thread_call, copyin, vnode firmware load, the
 *     character devices) and iokit/Kernel/arm/PVRKM.cpp (IOKit side: physical memory, mappings, interrupt,
 *     the PVRGPU power interface);
 *   - on the host: host/pvr_xnu_host.c (pthreads, malloc, a fake register file), for the harness.
 * So the OS layer above runs unchanged in both, and the host harness tests it.
 */
#ifndef PVR_XNU_OS_H
#define PVR_XNU_OS_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- heap ---- */
void *pxk_malloc(size_t size);          /* size remembered internally; not zeroed */
void *pxk_zalloc(size_t size);
void pxk_free(void *p);

/* ---- physical memory ---- */
enum pxk_cache {
	PXK_CACHE_CACHED   = 0,
	PXK_CACHE_WC       = 1,             /* normal non-cacheable (write-combine) */
	PXK_CACHE_UNCACHED = 2,             /* device nGnRE: registers */
};
/* Map a physical range into the kernel. Returns NULL on failure. */
void *pxk_map_phys(uint64_t pa, size_t len, enum pxk_cache cache);
int pxk_unmap_phys(void *va, size_t len);
/* Physically contiguous, wired, zeroed, cacheable memory below 1 << 40. */
void *pxk_contig_alloc(size_t len, uint64_t *pa, void **cookie);
void pxk_contig_free(void *cookie);
/* Wired, zeroed pages below 1 << 40. The backing pages and kva use the requested
 * normal-memory cache mode for the allocation's lifetime. */
void *pxk_pages_alloc(size_t len, enum pxk_cache cache, void **kva);
uint64_t pxk_pages_phys(void *cookie, size_t offset);
void pxk_pages_free(void *cookie);
/* A retained, prepared IOSurface allocation. The descriptor and kernel address
 * remain valid until the last reference is dropped. No pixel copy is made. */
void *pxk_surface_acquire(uint32_t id, uint64_t *size, void **kva, int *cached);
/* Same retained descriptor contract over wired pages belonging to current_task(). */
void *pxk_user_memory_acquire(uint64_t address, uint64_t length, int read_only, void **kva);
int pxk_surface_read_only(void *cookie);
void pxk_surface_retain(void *cookie);
void pxk_surface_release(void *cookie);
uint64_t pxk_surface_phys(void *cookie, size_t offset);
void *pxk_surface_descriptor(void *cookie);
void pxk_surface_before_read(void *cookie);
void pxk_surface_wrote(void *cookie);
/* The surface `id`'s seed moves (completed GPU writes); 0, or ENOENT for no such surface. */
int pxk_surface_seed_bump(uint32_t id);
enum pxk_zero_result { PXK_ZERO_OK, PXK_ZERO_READ_ONLY, PXK_ZERO_TIMEOUT, PXK_ZERO_UNSUPPORTED, PXK_ZERO_FAILED };
enum pxk_zero_result pxk_surface_zero(void *cookie);
int pxk_surface_set_fence(void *cookie, void *fence,
    void (*retain)(void *), void (*release)(void *),
    int (*idle)(void *), int (*wait)(void *, uint32_t));
/* Explicit registration after firmware and owner-local userspace qualification. */
int pxk_metal_publish(void);
/* Owned descriptor payloads, authenticated separately from native fences. */
int pxk_dmabuf_fd_create(void *payload, void (*retain)(void *), void (*release)(void *), int *fd);
int pxk_dmabuf_fd_acquire(int fd, void **payload);
/* Map pages (each 1 << page_shift bytes at pa[i]) into the calling task. */
/* *uaddr: in = address hint (0 = anywhere) or, with fixed, the exact address; out = the mapping. */
int pxk_user_map(void *backing, size_t length, const uint64_t *pa, uint32_t npages, uint32_t page_shift, enum pxk_cache cache, int writable,
    int fixed, uint64_t *uaddr, void **cookie);
void pxk_user_unmap(void *cookie);
/* Data cache maintenance by kernel VA, to the point of coherency. */
void pxk_dcache_clean(const void *va, size_t len);
void pxk_dcache_flush(const void *va, size_t len);         /* clean + invalidate */
void pxk_dcache_invalidate(const void *va, size_t len);
uint32_t pxk_dcache_line(void);
uint64_t pxk_ram_size(void);

/* ---- locks ---- */
void *pxk_mutex_alloc(void);
void pxk_mutex_free(void *m);
void pxk_mutex_lock(void *m);
int pxk_mutex_trylock(void *m);         /* 1 = acquired */
void pxk_mutex_unlock(void *m);
int pxk_mutex_owned(void *m);           /* 1 if held (by anyone) */
void *pxk_spin_alloc(void);
void pxk_spin_free(void *s);
void pxk_spin_lock(void *s, unsigned long *flags);  /* disables interrupts */
void pxk_spin_unlock(void *s, unsigned long flags);
void *pxk_rw_alloc(void);
void pxk_rw_free(void *rw);
void pxk_rw_lock_shared(void *rw);
void pxk_rw_unlock_shared(void *rw);
void pxk_rw_lock_excl(void *rw);
void pxk_rw_unlock_excl(void *rw);

/* ---- condition: waiters sleep on a mutex (pxk_mutex) ---- */
void *pxk_cond_alloc(void);
void pxk_cond_free(void *c);
/* Called with m held; returns 0 when woken, 1 on timeout (timeout_us 0 = forever). m is held again on return. */
int pxk_cond_wait(void *c, void *m, uint64_t timeout_us);
void pxk_cond_broadcast(void *c);

/* ---- time ---- */
uint64_t pxk_time_ns(void);             /* monotonic */
void pxk_delay_us(uint32_t us);         /* busy wait */
void pxk_sleep_ms(uint32_t ms);
void pxk_yield(void);

/* ---- threads and deferred work ---- */
enum pxk_prio { PXK_PRIO_LOW, PXK_PRIO_NORMAL, PXK_PRIO_HIGH };
int pxk_thread_start(void (*fn)(void *), void *arg, enum pxk_prio prio);   /* detached; 0 = ok */
void *pxk_work_alloc(void (*fn)(void *), void *arg);
void pxk_work_schedule(void *w);
void pxk_work_free(void *w);            /* cancels and waits for a running instance */

/* A one-shot readable fence. Only the publisher owns the signal cookie. */
int pxk_sw_fence_create(int *fd, void **signal_cookie);
void pxk_sw_fence_signal(void *signal_cookie);
int pxk_native_fence_reserve(void *payload, void (*retain)(void *), void (*release)(void *),
    int *fd, void **reservation, void **signal_cookie);
void pxk_native_fence_publish(void *reservation);
void pxk_native_fence_cancel(void *reservation);
int pxk_native_fence_acquire(int fd, void **payload);
void pxk_native_fence_error(void *signal_cookie);
int pxk_native_timeline_acquire(int fd, void **timeline, void **hold);
void pxk_native_timeline_release(int fd, void *hold);

/* ---- current process ---- */
int pxk_pid(void);
uint64_t pxk_tid(void);
void pxk_proc_name(char *buf, size_t len);
uint64_t pxk_task_va_size(void);
int pxk_in_interrupt(void);

/* ---- user memory ---- */
int pxk_copyin(const void *uaddr, void *kaddr, size_t len);      /* 0 = ok */
int pxk_copyout(const void *kaddr, void *uaddr, size_t len);

/* ---- log and failure ---- */
void pxk_log(const char *line);         /* one line, without the newline */
void pxk_backtrace(void);
void pxk_panic(const char *why) __attribute__((noreturn));

/* ---- firmware files ---- */
/* Reads /usr/share/firmware/pvr/<name> (then /System/Library/Firmware/pvr/<name>) into a pxk_malloc buffer. */
int pxk_factory_rgx_firmware(const void *data, size_t size);
int pxk_firmware_load(const char *name, void **data, size_t *size);

/* ---- the device: PVRKM.cpp in the kernel ---- */
struct pxk_platform {
	uint64_t reg_pa;                /* RGX register bank (ADT rgx reg[0]) */
	uint64_t reg_size;
	volatile void *reg_va;
	uint32_t irq;                   /* GIC SPI, informational */
	uint32_t core_clock_hz;         /* RGX core clock, for the FW timer correlation */
	uint32_t active_pm_latency_ms;  /* zero uses the factory default */
	uint32_t client_page_shift;    /* Android/DDK page model, independently of native VM pages */
	uint64_t carve_pa;              /* GPU local memory (LMA) carve-out */
	uint64_t carve_size;
	uint64_t trusted_pa, trusted_size; /* firmware-returned, never CPU mapped */
	void *os_device;                /* the PVRKM IOService, opaque */
};
int pxk_platform_get(struct pxk_platform *p);
unsigned pxk_client_page_shift(void);
/* The LISR is called in interrupt context (primary filter); returns nonzero if the GPU raised it. */
int pxk_irq_install(int (*lisr)(void *), void *arg);
void pxk_irq_uninstall(void);
/* interrupt handler invocations, and how many the LISR claimed */
void pxk_irq_stats(uint32_t *calls, uint32_t *handled);
/* GPU power through PVRGPU's interface (see PVRKM.cpp): 1 = on, 0 = off. Returns 0 if done or already so. */
int pxk_gpu_power(int on);

#ifdef __cplusplus
}
#endif

#endif /* PVR_XNU_OS_H */
