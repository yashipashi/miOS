// SPDX-License-Identifier: GPL-3.0-or-later
// Native-page permissions, including writable bytes that RELRO does not cover.
#include <assert.h>
#include <elf.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <errno.h>
#include <sys/mman.h>
#include <libkern/OSCacheControl.h>

extern int mapple_elf_needs_jit(const Elf64_Phdr *, size_t);
extern void *mapple_elf_reserve_jit(size_t, size_t);

int main(int argc, char **argv)
{
	Elf64_Phdr ph[] = {
		{ .p_type = PT_LOAD, .p_flags = PF_R | PF_X, .p_vaddr = 0x1000, .p_memsz = 0x2000 },
		{ .p_type = PT_LOAD, .p_flags = PF_R | PF_W, .p_vaddr = 0x4000, .p_memsz = 0x1000 },
		{ .p_type = PT_GNU_RELRO, .p_vaddr = 0x3000, .p_memsz = 0x1000 },
	};
	assert(!mapple_elf_needs_jit(NULL, 0));
	assert(!mapple_elf_needs_jit(ph, 2));
	ph[1].p_vaddr = 0x3000;
	assert(mapple_elf_needs_jit(ph, 2));
	assert(!mapple_elf_needs_jit(ph, 3));
	ph[1].p_memsz = 0x2000; // mutable tail lies on the next native page
	assert(!mapple_elf_needs_jit(ph, 3));
	ph[2].p_memsz = 0x800; // now a mutable tail shares the executable page
	assert(mapple_elf_needs_jit(ph, 3));
	ph[1].p_flags = PF_R;
	assert(!mapple_elf_needs_jit(ph, 2));
	ph[0].p_flags |= PF_W;
	assert(mapple_elf_needs_jit(ph, 1));
	ph[0].p_memsz = 0;
	assert(!mapple_elf_needs_jit(ph, 1));
	puts("ELF native-page permissions: 9 cases passed");
	assert(mapple_elf_reserve_jit(0x4000, 3) == NULL && errno == EINVAL);
	assert(mapple_elf_reserve_jit(0x4001, 0x4000) == NULL && errno == EINVAL);
	if (argc > 1) {
		assert(argc == 2 && !strcmp(argv[1], "--exec"));
		uint32_t *a = mapple_elf_reserve_jit(0x4000, 0x40000);
		uint32_t *b = mapple_elf_reserve_jit(0x4000, 0x40000);
		assert(a && b && a != b);
		assert(!((uintptr_t)a & 0x3ffff) && !((uintptr_t)b & 0x3ffff));
		uint32_t *pages[] = { a, b };
		for (unsigned i = 0; i < 2; i++) {
			assert(!mprotect(pages[i], 0x4000, PROT_READ | PROT_WRITE));
			pages[i][0] = 0x52800540; // mov w0, #42
			pages[i][1] = 0xd65f03c0; // ret
			sys_icache_invalidate(pages[i], 0x4000);
			assert(!mprotect(pages[i], 0x4000, PROT_READ | PROT_WRITE | PROT_EXEC));
			assert(((int (*)(void))pages[i])() == 42);
			pages[i][32] = i + 1234; // mutable data shares the executable native page
			assert(pages[i][32] == i + 1234 && ((int (*)(void))pages[i])() == 42);
		}
		assert(mapple_elf_reserve_jit(32ul << 20, 0x4000) == NULL && errno == ENOMEM);
		assert(!munmap(a, 0x4000) && !munmap(b, 0x4000));
		puts("ELF JIT arena: two aligned images execute beside mutable data; bounded capacity passed");
	}
	return 0;
}
