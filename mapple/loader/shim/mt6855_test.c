/*
 * Host test of mt6855.c's checks (cc -O1 -Wall -o mt6855_test mt6855_test.c fdt.c && ./mt6855_test): the registers
 * are a table, LK's device tree is a real FDT built here, the payload a buffer; halt() returns to the test through
 * longjmp. The good case uses the values the phone gave (atag,videolfb 0xfe0d0000 + 0x1df0000, OVL0 layer 1 at
 * 0xfeac6000 pitch 4320, the V23 route words); each bad case changes one thing and must stop at the right check.
 */
#include <setjmp.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SHIM_HOST_TEST 1
#define DEVONN 1
#define SHIM_APPENDED_PAYLOAD 1
#define MAPPLE_RELEASE 1
static jmp_buf out;
static const char *stopped;
static uint64_t reg_currentel = 1 << 2;
static int wdt_writes;
static uint32_t wdt_mode = 0x7d;

struct reg { uintptr_t a; uint32_t v; };
static struct reg regs[64];
static int nregs;
static void set_reg(uintptr_t a, uint32_t v)
{
	for (int i = 0; i < nregs; i++)
		if (regs[i].a == a) { regs[i].v = v; return; }
	regs[nregs].a = a; regs[nregs++].v = v;
}
static uint32_t rd32(uintptr_t a)
{
	if (a == 0x1c007000UL)
		return wdt_mode;
	for (int i = 0; i < nregs; i++)
		if (regs[i].a == a)
			return regs[i].v;
	return 0;
}
static void wr32(uintptr_t a, uint32_t v)
{
	if (a != 0x1c007000UL) { printf("FAIL: write to %#lx\n", (unsigned long)a); exit(1); }
	wdt_mode = v; wdt_writes++;
}
#define rsr(r) (strcmp(r, "CurrentEL") == 0 ? reg_currentel : 0)
static char *image;
#define _head image
static char *payload_area;
#define _end payload_area
static void __attribute__((noreturn)) halt(void) { longjmp(out, 1); }

/* console.h's functions: the shim draws only through these */
#include "console.h"
volatile uint32_t *con_fb;
void con_clear(uint32_t bg) { (void)bg; }
void con_skip(void) {}
void con_str(const char *label, const char *s) { if (!strcmp(label, "WHY")) stopped = s; }
void con_hex(const char *label, uint64_t v) { (void)label; (void)v; }
void con_hex2(const char *l, const char *a, uint32_t va, const char *b, uint32_t vb) { (void)l; (void)a; (void)va; (void)b; (void)vb; }
static int booted;
const char *loader_boot(uintptr_t dtb) { (void)dtb; booted = 1; longjmp(out, 2); }

#include "mt6855.c"

/* ---- a device tree like LK's: /chosen with initrd and atag,videolfb, /reserved-memory ---- */
static uint8_t *fdt;
static uint32_t off_struct, len_struct, len_strings;
static char strtab[512];
static void put32(uint32_t v) { v = __builtin_bswap32(v); memcpy(fdt + off_struct + len_struct, &v, 4); len_struct += 4; }
static uint32_t name_off(const char *n)
{
	for (uint32_t o = 0; o < len_strings; o += strlen(strtab + o) + 1)
		if (!strcmp(strtab + o, n)) return o;
	uint32_t o = len_strings; strcpy(strtab + o, n); len_strings += strlen(n) + 1; return o;
}
static void begin(const char *n)
{
	put32(1); size_t l = strlen(n) + 1; memcpy(fdt + off_struct + len_struct, n, l);
	len_struct += (l + 3) & ~3u;
}
static void prop(const char *n, const void *v, uint32_t l)
{
	put32(3); put32(l); put32(name_off(n)); memcpy(fdt + off_struct + len_struct, v, l); len_struct += (l + 3) & ~3u;
}
static void prop_u64(const char *n, uint64_t v) { uint64_t b = __builtin_bswap64(v); prop(n, &b, 8); }
static void prop_u32(const char *n, uint32_t v) { uint32_t b = __builtin_bswap32(v); prop(n, &b, 4); }
static void reg2(uint64_t base, uint64_t size) { uint64_t b[2] = { __builtin_bswap64(base), __builtin_bswap64(size) }; prop("reg", b, 16); }
static void end(void) { put32(2); }

static uint64_t rsv_extra = 0;
static void build_fdt(uint64_t lfb, uint32_t vram)
{
	memset(fdt, 0, 8192); len_struct = 0; len_strings = 0; off_struct = 64;
	begin("");
	begin("chosen");
	prop_u64("linux,initrd-start", 0x66f00000);
	prop_u64("linux,initrd-end", 0x688c5113);
	uint8_t tag[64] = {0};
	memcpy(tag, &lfb, 8); uint32_t one = 1, fps = 6024; memcpy(tag + 8, &one, 4); memcpy(tag + 12, &fps, 4);
	memcpy(tag + 16, &vram, 4); strcpy((char *)tag + 20, "tm_icnl9922_vid_1080x2400_120hz");
	prop("atag,videolfb", tag, 20 + 32);
	end();
	begin("reserved-memory");
	prop_u32("#address-cells", 2); prop_u32("#size-cells", 2);
	begin("framebuffer@fe0d0000"); reg2(0xfe0d0000, 0x1df0000); end();
	begin("tee@7a000000"); reg2(0x7a000000, 0x2000000); end();
	begin("md@a0000000"); reg2(0xa0000000, 0x10000000); end();
	if (rsv_extra) { begin("extra"); reg2(rsv_extra, 0x100000); end(); }
	end();
	end();
	put32(9);
	uint32_t off_strings = off_struct + len_struct;
	memcpy(fdt + off_strings, strtab, len_strings);
	uint32_t h[10] = { 0xd00dfeed, off_strings + len_strings, off_struct, off_strings, 40, 17, 16, 0, len_strings, len_struct };
	for (int i = 0; i < 10; i++) h[i] = __builtin_bswap32(h[i]);
	memcpy(fdt, h, 40);
}

static void good_regs(void)
{
	nregs = 0;
	set_reg(0x14000000 + 0xf08, 0x21); set_reg(0x14000000 + 0xfcc, 0x100010); set_reg(0x14000000 + 0xf34, 0x30003);
	set_reg(0x14000000 + 0xf38, 0x10001); set_reg(0x14000000 + 0xf84, 0x10001);
	uintptr_t o = 0x14002000, l = o + 0x20;	/* layer 1, as on the phone */
	set_reg(o + 0x0c, 1); set_reg(o + 0x2c, 2); set_reg(o + 0x24, 0); set_reg(o + 0x324, 0);
	set_reg(o + 0x20, (2400u << 16) | 1080u);
	set_reg(l + 0x30, 0x21ff); set_reg(l + 0x38, (2400u << 16) | 1080u); set_reg(l + 0x44, 4320); set_reg(l + 0x40, 0);
	set_reg(l + 0x3c, 0); set_reg(l + 0x4c, 0); set_reg(l + 0xc0, 0x010f0001);
	set_reg(l + 0xf40, 0xfeac6000); set_reg(l + 0xf4c, 0);
}

static void good_payload(uint64_t phys, uint64_t size)
{
	memset(payload_area, 0, 0x10000);
	memcpy(payload_area, "MAPPLEPL", 8);
	uint32_t v = 1, n = 1; memcpy(payload_area + 8, &v, 4); memcpy(payload_area + 12, &n, 4);
	uint64_t adt_off = 0x1000, adt_size = 0x800; memcpy(payload_area + 0x20, &adt_off, 8); memcpy(payload_area + 0x28, &adt_size, 8);
	memcpy(payload_area + 0x38, &phys, 8); memcpy(payload_area + 0x40, &size, 8);
	uint64_t seg[4] = { 0xfffffff007004000ULL, 0x4000, 0x2000, 0x3000 }; memcpy(payload_area + 0x2a8, seg, 32);
}

static int run(const char *name, const char *want)
{
	stopped = NULL; booted = 0; wdt_writes = 0; wdt_mode = 0x7d; screen_ok = 0;
	int r = setjmp(out);
	if (r == 0)
		shim_main((uintptr_t)fdt);
	/* want NULL: boots; "": stops without drawing (FB_BASE is not LK's memory); else stops drawing that reason */
	int ok = !want ? (r == 2 && booted) : !*want ? (r == 1 && !stopped && !screen_ok) :
		(r == 1 && stopped && strstr(stopped, want));
	ok = ok && wdt_writes == 1 && wdt_mode == 0x2200007c;
	printf("%s %s: %s\n", ok ? "PASS" : "FAIL", name, stopped ? stopped : (booted ? "booted" : "(silent stop)"));
	return ok;
}

int main(void)
{
	int ok = 1;
	/* Host executable globals on arm64 macOS can land inside simulated DRAM. */
	if (posix_memalign((void **)&image, 4096, 0x16000)) return 1;
	payload_area = image + 0x4000;
	fdt = (uint8_t *)(image + 0x14000);
	build_fdt(0xfe0d0000, 0x1df0000); good_regs(); good_payload(0x100000000ULL, 0xa0000000ULL);
	ok &= run("phone values", NULL);
	reg_currentel = 2 << 2; ok &= run("entered at EL2", "EL1"); reg_currentel = 1 << 2;
	set_reg(0x14002000 + 0x20 + 0xf40, 0xfe0d0000); ok &= run("other LK buffer scanned", "another buffer"); good_regs();
	set_reg(0x14002000 + 0x20 + 0x44, 4352); ok &= run("padded pitch", "another buffer"); good_regs();
	set_reg(0x14000000 + 0xf08, 0x31); ok &= run("display route changed", "route"); good_regs();
	set_reg(0x14002000 + 0x2c, 3); ok &= run("two layers on", "one full-screen"); good_regs();
	set_reg(0x14002000 + 0x20 + 0x30, 0x1000); ok &= run("RGB565 layer", "XRGB"); good_regs();
	build_fdt(0xf0000000, 0x1df0000); ok &= run("videolfb moved: nothing drawn", "");
	build_fdt(0xfe0d0000, 0x1000000); ok &= run("videolfb smaller: nothing drawn", "");
	build_fdt(0xfe0d0000, 0x1df0000);
	good_payload(0x80000000ULL, 0x40000000ULL); ok &= run("RAM over the modem", "reserved");
	good_payload(0x60000000ULL, 0x10000000ULL); ok &= run("RAM over the initrd", "initrd");
	good_payload(0x100000000ULL, 0xd0000000ULL); ok &= run("RAM past DRAM", "inside DRAM");
	good_payload(0x100002000ULL, 0x10000000ULL); ok &= run("RAM not 16K aligned", "16K");
	rsv_extra = 0x180000000ULL; build_fdt(0xfe0d0000, 0x1df0000);
	good_payload(0x100000000ULL, 0xa0000000ULL); ok &= run("LK reserves inside XNU RAM", "reserved");
	rsv_extra = 0; build_fdt(0xfe0d0000, 0x1df0000);
	good_payload(0x100000000ULL, 0xa0000000ULL); memcpy(payload_area, "XXXXXXXX", 8); ok &= run("no payload", "payload");
	good_payload(0x100000000ULL, 0xa0000000ULL); ok &= run("phone values again", NULL);
	printf(ok ? "all passed\n" : "FAILED\n");
	return !ok;
}
