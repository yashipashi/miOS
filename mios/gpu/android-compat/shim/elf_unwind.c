// SPDX-License-Identifier: GPL-3.0-or-later
// C++ exceptions in ELF code. Android's libc++.so (libc++abi inside) imports the Itanium unwinder (_Unwind_*)
// from bionic libc. We serve those with our own copy of LLVM libunwind (third_party/libunwind, built with hidden
// symbols so it never clashes with libSystem's), and tell it where ELF unwind tables are: for a PC inside an ELF
// image loaded by the bionic linker, the image's .eh_frame (found through PT_GNU_EH_FRAME / .eh_frame_hdr).
// Frames in Mach-O code (the shim, libSystem) keep unwinding through dyld's compact-unwind sections, so an
// exception can cross a Darwin callback frame.
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "acompat.h"

typedef uintptr_t unw_word_t;
struct unw_dynamic_unwind_sections {
	unw_word_t dso_base;
	unw_word_t dwarf_section;
	size_t dwarf_section_length;
	unw_word_t compact_unwind_section;
	size_t compact_unwind_section_length;
};
extern int __unw_add_find_dynamic_unwind_sections(int (*)(unw_word_t, struct unw_dynamic_unwind_sections *));
extern int android_dl_iterate_phdr(int (*cb)(void *info, size_t size, void *data), void *data);

// bionic struct dl_phdr_info (64-bit)
struct bionic_dl_phdr_info {
	uintptr_t dlpi_addr;
	const char *dlpi_name;
	const void *dlpi_phdr;
	uint16_t dlpi_phnum;
};
struct phdr64 { uint32_t p_type, p_flags; uint64_t p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_align; };
#define PT_LOAD 1
#define PT_GNU_EH_FRAME 0x6474e550

struct find_ctx { uintptr_t pc; struct unw_dynamic_unwind_sections *out; int found; };

// Decode the .eh_frame_hdr eh_frame_ptr field (DW_EH_PE encodings used by lld/bfd: pcrel|sdata4, or absptr/udata8)
static uintptr_t eh_frame_from_hdr(const uint8_t *hdr)
{
	uint8_t enc = hdr[1];
	const uint8_t *p = hdr + 4;
	int64_t v;
	switch (enc & 0x0f) {
	case 0x0b: v = *(const int32_t *)p; break;   // sdata4
	case 0x03: v = *(const uint32_t *)p; break;  // udata4
	default: v = *(const int64_t *)p; break;     // absptr / udata8 / sdata8
	}
	if ((enc & 0x70) == 0x10)                    // pcrel
		v += (intptr_t)p;
	return (uintptr_t)v;
}

static int find_cb(void *info_, size_t size, void *data)
{
	(void)size;
	struct bionic_dl_phdr_info *info = info_;
	struct find_ctx *c = data;
	const struct phdr64 *ph = info->dlpi_phdr;
	int inside = 0;
	for (int i = 0; i < info->dlpi_phnum; i++)
		if (ph[i].p_type == PT_LOAD && c->pc >= info->dlpi_addr + ph[i].p_vaddr &&
		    c->pc < info->dlpi_addr + ph[i].p_vaddr + ph[i].p_memsz)
			inside = 1;
	if (!inside)
		return 0;
	for (int i = 0; i < info->dlpi_phnum; i++) {
		if (ph[i].p_type != PT_GNU_EH_FRAME)
			continue;
		uintptr_t eh = eh_frame_from_hdr((const uint8_t *)(info->dlpi_addr + ph[i].p_vaddr));
		// .eh_frame ends with the segment that holds it (it is followed by a zero terminator in practice)
		size_t len = 0;
		for (int j = 0; j < info->dlpi_phnum; j++) {
			uintptr_t s = info->dlpi_addr + ph[j].p_vaddr, e = s + ph[j].p_filesz;
			if (ph[j].p_type == PT_LOAD && eh >= s && eh < e)
				len = e - eh;
		}
		c->out->dso_base = info->dlpi_addr;
		c->out->dwarf_section = eh;
		c->out->dwarf_section_length = len;
		c->found = 1;
		return 1;
	}
	return 1;  // inside this image but it has no unwind info
}

static int find_elf_sections(unw_word_t pc, struct unw_dynamic_unwind_sections *out)
{
	struct find_ctx c = { pc, out, 0 };
	android_dl_iterate_phdr(find_cb, &c);
	ATRACE("unwind: pc %p -> eh_frame %p (%s)", (void *)pc, (void *)out->dwarf_section, c.found ? "ELF" : "none");
	return c.found;
}

__attribute__((constructor)) static void register_elf_unwind(void)
{
	__unw_add_find_dynamic_unwind_sections(find_elf_sections);
}
