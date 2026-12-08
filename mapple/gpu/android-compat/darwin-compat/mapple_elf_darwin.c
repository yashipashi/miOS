// SPDX-License-Identifier: GPL-3.0-or-later
// mapple android-compat: the Darwin-specific parts of loading an Android ELF image, called from the libhybris
// (bionic) linker in libhybris/hybris/common/q/linker_phdr.cpp where it is patched with "mapple:".
//
// 1. Segments are read into the reserved range instead of file-mapped: the vendor libraries are linked with
//    4 KiB segment alignment and Darwin arm64 uses 16 KiB pages, so file offsets and addresses are not
//    congruent modulo the page size. Everything stays RW until relocation is done.
// 2. TLS: bionic code reads TPIDR_EL0 inline (the stack-protector cookie at bionic TLS slot 5, [tp, #0x28]).
//    XNU loads the CPU number into TPIDR_EL0 on every return to user space and keeps the thread's TSD pointer in
//    TPIDRRO_EL0. Each "mrs Xt, TPIDR_EL0" in executable segments becomes "mrs Xt, TPIDRRO_EL0", so bionic slot
//    n reads Darwin TSD slot n; slot 5 (__TSD_RETURN_TO_KERNEL) is stable per thread, which is all the
//    stack-protector needs. (Inventory: every inline TPIDR_EL0 use in the GPU closure is a slot-5 load.)
// 3. Final protections per 16 KiB page: X if an executable segment touches the page, W if a writable byte
//    outside PT_GNU_RELRO does. An image needing both is reserved with MAP_JIT by the linker: ordinary
//    anonymous RWX pages remain non-executable on iOS even when mprotect succeeds. Mapping failure is a load
//    error; the loader does not change process-wide executable-memory policy.
#include <elf.h>
#include <errno.h>
#include <stdint.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include <libkern/OSCacheControl.h>
#include <pthread.h>

#define MAPPLE_PAGE 16384ul

// iOS permits one MAP_JIT reservation per process. Mixed-page ELF images share
// this bounded, initially inaccessible arena; ordinary ELF images use ordinary
// mappings. The linker's existing munmap releases an unloaded image's backing.
// Its address slot is not reused, so loading/unloading over 32 MiB of such code
// fails with ENOMEM rather than creating an unbounded executable reservation.
void *mapple_elf_reserve_jit(size_t size, size_t align)
{
	static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
	static uint8_t *arena;
	static size_t used;
	const size_t capacity = 32ul << 20;
	if (!size || (size & (MAPPLE_PAGE - 1)) || align < MAPPLE_PAGE ||
	    (align & (align - 1)) || size > capacity || align > capacity) {
		errno = EINVAL;
		return NULL;
	}
	pthread_mutex_lock(&lock);
	if (!arena) {
		void *mapped = mmap(NULL, capacity, PROT_NONE, MAP_PRIVATE | MAP_ANON | MAP_JIT, -1, 0);
		if (mapped == MAP_FAILED) {
			pthread_mutex_unlock(&lock);
			return NULL;
		}
		arena = mapped;
	}
	uintptr_t start = ((uintptr_t)arena + used + align - 1) & ~(uintptr_t)(align - 1);
	size_t offset = start - (uintptr_t)arena;
	void *result = NULL;
	if (offset <= capacity && size <= capacity - offset) {
		used = offset + size;
		result = (void *)start;
	} else {
		errno = ENOMEM;
	}
	pthread_mutex_unlock(&lock);
	return result;
}

static int g_verbose = -1;
__attribute__((format(printf, 1, 2))) static void say(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	fprintf(stderr, "[acompat] ");
	vfprintf(stderr, fmt, ap);
	fputc('\n', stderr);
	va_end(ap);
}

int mapple_load_segments(const char *name, int fd, off_t file_offset, const Elf64_Phdr *ph, size_t phnum,
			 uintptr_t load_start, size_t load_size, uintptr_t load_bias)
{
	if (mprotect((void *)load_start, load_size, PROT_READ | PROT_WRITE) != 0) {
		say("%s: mprotect RW of %#lx+%#zx failed", name, (unsigned long)load_start, load_size);
		return -1;
	}
	unsigned patched = 0;
	for (size_t i = 0; i < phnum; i++) {
		if (ph[i].p_type != PT_LOAD || ph[i].p_filesz == 0)
			continue;
		uint8_t *dst = (uint8_t *)(load_bias + ph[i].p_vaddr);
		size_t done = 0;
		while (done < ph[i].p_filesz) {
			ssize_t r = pread(fd, dst + done, ph[i].p_filesz - done, file_offset + (off_t)ph[i].p_offset + (off_t)done);
			if (r <= 0) {
				say("%s: reading segment at %#lx failed (errno %d)", name, (unsigned long)ph[i].p_vaddr, errno);
				return -1;
			}
			done += (size_t)r;
		}
		if (ph[i].p_flags & PF_X) {
			uint32_t *p = (uint32_t *)(((uintptr_t)dst + 3) & ~3ul), *e = (uint32_t *)(dst + ph[i].p_filesz);
			for (; p < e; p++)
				if ((*p & 0xffffffe0u) == 0xd53bd040u) {   // mrs Xt, TPIDR_EL0
					*p = 0xd53bd060u | (*p & 0x1fu);    // mrs Xt, TPIDRRO_EL0
					patched++;
				} else if ((*p & 0xffffffe0u) == 0xd53b0020u) {   // mrs Xt, CTR_EL0: traps at EL0 on Darwin
					// mapple: movz Xt, #4, lsl #16 = DminLine 4 (64-byte lines, the A55/A78 value), IminLine 0
					// (4 bytes: more loop iterations, never fewer), DIC/IDC 0 (maintenance done): always safe
					*p = 0xd2a00080u | (*p & 0x1fu);
					patched++;
				}
		}
	}
	if (g_verbose < 0) {
		const char *v = getenv("ACOMPAT_DEBUG");
		g_verbose = v ? atoi(v) : 0;
	}
	if (g_verbose > 0)
		say("%s: segments copied, %u TPIDR_EL0/CTR_EL0 reads rewritten", name, patched);
	return 0;
}

static int page_protection(const Elf64_Phdr *ph, size_t phnum, uintptr_t load_bias,
                          uintptr_t pg, uintptr_t relro_lo, uintptr_t relro_hi)
{
	int r = 0, w = 0, x = 0;
	for (size_t i = 0; i < phnum; i++) {
		if (ph[i].p_type != PT_LOAD) continue;
		uintptr_t s = load_bias + ph[i].p_vaddr, e = s + ph[i].p_memsz;
		uintptr_t os = s > pg ? s : pg, oe = e < pg + MAPPLE_PAGE ? e : pg + MAPPLE_PAGE;
		if (os >= oe) continue;
		r = 1;
		if (ph[i].p_flags & PF_X) x = 1;
		if ((ph[i].p_flags & PF_W) && !(os >= relro_lo && oe <= relro_hi)) w = 1;
	}
	return (r ? PROT_READ : 0) | (w ? PROT_WRITE : 0) | (x ? PROT_EXEC : 0);
}

static void image_bounds(const Elf64_Phdr *ph, size_t phnum, uintptr_t load_bias,
                         uintptr_t *lo, uintptr_t *hi, uintptr_t *relro_lo, uintptr_t *relro_hi)
{
	*lo = UINTPTR_MAX; *hi = 0; *relro_lo = 0; *relro_hi = 0;
	for (size_t i = 0; i < phnum; i++) {
		if (ph[i].p_type == PT_LOAD) {
			uintptr_t s = load_bias + ph[i].p_vaddr, e = s + ph[i].p_memsz;
			if (s < *lo) *lo = s;
			if (e > *hi) *hi = e;
		} else if (ph[i].p_type == PT_GNU_RELRO) {
			*relro_lo = load_bias + ph[i].p_vaddr;
			*relro_hi = *relro_lo + ph[i].p_memsz;
		}
	}
	*lo &= ~(MAPPLE_PAGE - 1);
	*hi = (*hi + MAPPLE_PAGE - 1) & ~(MAPPLE_PAGE - 1);
}

int mapple_elf_needs_jit(const Elf64_Phdr *ph, size_t phnum)
{
	uintptr_t lo, hi, relro_lo, relro_hi;
	image_bounds(ph, phnum, 0, &lo, &hi, &relro_lo, &relro_hi);
	for (uintptr_t pg = lo; pg < hi; pg += MAPPLE_PAGE) {
		int prot = page_protection(ph, phnum, 0, pg, relro_lo, relro_hi);
		if ((prot & (PROT_WRITE | PROT_EXEC)) == (PROT_WRITE | PROT_EXEC)) return 1;
	}
	return 0;
}

int mapple_protect_final(const char *name, const Elf64_Phdr *ph, size_t phnum, uintptr_t load_bias)
{
	uintptr_t lo, hi, relro_lo, relro_hi;
	image_bounds(ph, phnum, load_bias, &lo, &hi, &relro_lo, &relro_hi);
	int rc = 0;
	for (uintptr_t pg = lo; pg < hi; pg += MAPPLE_PAGE) {
		int prot = page_protection(ph, phnum, load_bias, pg, relro_lo, relro_hi);
		if ((prot & (PROT_WRITE | PROT_EXEC)) == (PROT_WRITE | PROT_EXEC))
			say("%s: page +%#lx holds code and writable data: mapping it RWX", name, (unsigned long)(pg - lo));
		if (mprotect((void *)pg, MAPPLE_PAGE, prot) != 0) {
			say("%s: mprotect page +%#lx failed (errno %d)", name, (unsigned long)(pg - lo), errno);
			rc = -1;
		} else if (prot & PROT_EXEC) {
			sys_icache_invalidate((void *)pg, MAPPLE_PAGE);
		}
	}
	return rc;
}

// ELF TLS (TLSDESC) resolvers. The bionic linker's are AArch64 assembly in Linux syntax (q/tlsdesc_resolver.S) and
// read TPIDR_EL0. None of the vendor GPU libraries has a PT_TLS segment, so these only fail loudly if a future
// library needs dynamic TLS (DESIGN.md: ELF TLS block on the bionic TLS page).
static size_t tlsdesc_missing(const char *which)
{
	say("FATAL: ELF TLS access (%s) is not supported yet", which);
	abort();
}
size_t tlsdesc_resolver_static(size_t a) { (void)a; return tlsdesc_missing("static"); }
size_t tlsdesc_resolver_dynamic(size_t a) { (void)a; return tlsdesc_missing("dynamic"); }
size_t tlsdesc_resolver_unresolved_weak(size_t a) { (void)a; return tlsdesc_missing("unresolved weak"); }
