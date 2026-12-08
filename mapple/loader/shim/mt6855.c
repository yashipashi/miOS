/*
 * devonn (Motorola moto g power 5G - 2023, XT2311-3, MediaTek MT6855) boot shim for device.conf's `boot lk-shim`.
 *
 * LK starts this as boot_b's kernel (a gzip arm64 Image in the stock header v4 image, tools/lkshim_bootimg.py) at
 * EL1 with the MMU and caches off and x0 = LK's device tree. The MAPPLEPL payload is appended to this image at its
 * linked size (_end); the ramdisk LK loads is Android's own and is not used.
 *
 * Before XNU, in this order:
 *   1. the watchdog LK armed (watchdog@1c007000, "mediatek,mt6855-wdt", mt6589 layout; mode 0x7d read on the phone)
 *      is switched off, as Linux's mtk_wdt does, so a stop below stays on screen instead of resetting into a loop;
 *   2. LK's atag,videolfb must contain FB_BASE: from here on a stop is drawn there (LK's own framebuffer memory);
 *   3. the exception level must be EL1, as LK was seen to enter on this phone;
 *   4. the display route must be the one qualified on the phone (OVL1_2L into OVL0's background, OVL0's blend output
 *      to PQ0 and DSI0) and OVL0 must scan exactly FB_BASE at FB_STRIDE, 1080x2400 XRGB8888 -- the read-only layer
 *      walk of the devonn port's devonn_video.c, which read the same registers on the phone (V20-V23);
 *   5. the payload: there, with a sane header;
 *   6. XNU's RAM [phys_base, phys_base + mem_size): inside DRAM and clear of every /reserved-memory range LK handed
 *      over, of LK's tree, of the initrd LK loaded, of the framebuffer and of this image with its payload.
 * Then loader_boot() (loader.c) as on the realme 8i. Apart from the watchdog every check only reads; a failure stops
 * here and the phone waits for a forced restart (hold Power + Volume Down) into fastboot.
 */
#include <stdint.h>
#include "console.h"
#include "fdt.h"
#include "loader.h"

/* The three hardware blocks the shim touches (overridable only so the QEMU test can put them in RAM). */
#ifndef WDT_BASE
#define WDT_BASE		0x1c007000UL
#endif
#define WDT_MODE_KEY		0x22000000U
#define WDT_MODE_EN		(1U << 0)

#define DRAM_LO			0x40000000ULL
#define DRAM_HI			0x1c0000000ULL	/* 6 GiB from 0x40000000 (the phone's mblock table, V4 capture) */

#ifndef MMSYS_BASE
#define MMSYS_BASE		0x14000000UL	/* dispsys_config@14000000, "mediatek,mt6855-mmsys" */
#endif
#ifndef OVL0_BASE
#define OVL0_BASE		0x14002000UL	/* disp_ovl0@14002000, "mediatek,mt6855-disp-ovl" */
#endif
#define VIDEO_BYTES		0x1df0000U	/* LK's three 1080x2400 buffers (ALIGN 32 x ALIGN 32 x 4, 64 KiB rounded) */

#define PAYLOAD_SEGS_MAX	16
#define PAYLOAD_MAX		0x6000000ULL	/* as tools/lkshim_bootimg.py --max-kernel */
#define RESERVED_MAX		96

#ifndef SHIM_HOST_TEST		/* mt6855_test.c includes this file with its own registers */
#define rsr(r) ({ uint64_t _v; __asm__ volatile("mrs %0, " r : "=r"(_v)); _v; })

static inline uint32_t rd32(uintptr_t a) { return *(volatile uint32_t *)a; }
static inline void wr32(uintptr_t a, uint32_t v) { *(volatile uint32_t *)a = v; }

extern char _head[], _end[];
#endif

static const char *stage;	/* set at runtime: no absolute pointers in data */
static int screen_ok;		/* FB_BASE is the scanned-out buffer: drawing is safe and visible */
static uint64_t reserved[RESERVED_MAX][2];

#ifndef SHIM_HOST_TEST
static void __attribute__((noreturn)) halt(void)
{
	for (;;)
		__asm__ volatile("wfe");
}
#endif

static void __attribute__((noreturn)) stop(const char *why, uint64_t a, uint64_t b)
{
	if (screen_ok) {
		con_clear(RED);
		con_str("STOP", stage);
		con_str("WHY", why);
		con_hex("A", a);
		con_hex("B", b);
		con_str("NEXT", "hold Power + Volume Down: fastboot");
	}
	halt();
}

void exc_handler(uint64_t slot, uint64_t *regs)
{
	if (screen_ok) {
		con_clear(BLUE);
		con_str("PANIC", "exception");
		con_hex2("SLOT", "n=", slot, "cpu=", rsr("mpidr_el1"));
		con_str("STAGE", stage);
		con_hex("ESR", rsr("esr_el1"));
		con_hex("ELR", rsr("elr_el1"));
		con_hex("FAR", rsr("far_el1"));
		con_hex("X30", regs[29]);
	}
	halt();
}

void secondary_main(uint64_t idx)
{
	(void)idx;
	halt();
}

static uint64_t le(uintptr_t p, int n)
{
	uint64_t v = 0;
	for (int i = n - 1; i >= 0; i--)
		v = v << 8 | *(volatile uint8_t *)(p + i);
	return v;
}

static int overlaps(uint64_t a0, uint64_t a1, uint64_t b0, uint64_t b1)
{
	return a0 < b1 && b0 < a1;
}

/* The display route qualified on the phone; V23 readback repeats a selector in the upper halfword. */
static int route_value(uint32_t word, uint32_t value)
{
	return word == value || word == (value | (value << 16));
}

/* FB_BASE inside LK's own framebuffer memory (atag,videolfb): then drawing there is harmless, seen or not. */
static const char *check_lfb(uintptr_t dtb, uint64_t *lfb_base)
{
	uint32_t len = 0;
	uintptr_t tag = fdt_chosen_prop(dtb, "atag,videolfb", &len);
	if (!tag || len < 21)
		return "no atag,videolfb in /chosen";
	uint64_t base = le(tag, 8), vram = le(tag + 16, 4);
	*lfb_base = base;
	if (vram != VIDEO_BYTES || FB_BASE < base || FB_BASE + (uint64_t)FB_STRIDE * FB_H > base + vram)
		return "LK framebuffer moved; rebuild for it";
	return 0;
}

/* The buffer OVL0 scans: 0 = it is FB_BASE at FB_STRIDE, as the ADT tells XNU; otherwise why not. Reads only. */
static const char *check_scanout(void)
{
	if ((rd32(MMSYS_BASE + 0xf08) & 0x33) != 0x21 || !route_value(rd32(MMSYS_BASE + 0xfcc), 0x10) ||
	    !route_value(rd32(MMSYS_BASE + 0xf34), 3) || !route_value(rd32(MMSYS_BASE + 0xf38), 1) ||
	    !route_value(rd32(MMSYS_BASE + 0xf84), 1))
		return "display route is not OVL0 -> DSI0";
	if (!(rd32(OVL0_BASE + 0x0c) & 1))
		return "OVL0 is off";
	uint32_t active = rd32(OVL0_BASE + 0x2c), datapath = rd32(OVL0_BASE + 0x24);
	if ((active & ~15U) || (rd32(OVL0_BASE + 0x324) & 7) || rd32(OVL0_BASE + 0x20) != ((2400U << 16) | 1080U) ||
	    !active || (active & (active - 1)))
		return "OVL0 is not one full-screen layer";
	for (unsigned layer = 0; layer < 4; layer++) {
		if (!(active & (1U << layer)) || (datapath & (1U << (layer + 4))))
			continue;
		uintptr_t l = OVL0_BASE + layer * 0x20;
		uint32_t con = rd32(l + 0x30), size = rd32(l + 0x38), pitch = rd32(l + 0x44), pitch_msb = rd32(l + 0x40);
		uint32_t offset = rd32(l + 0x3c), clip = rd32(l + 0x4c), rdma = rd32(l + 0xc0);
		uint64_t plane = (uint64_t)rd32(l + 0xf4c) << 32 | rd32(l + 0xf40);
		if ((con & ~0x1ffU) != 0x2000 || ((con & 0x100) && (con & 255) != 255) || offset || clip ||
		    size != ((2400U << 16) | 1080U) || (pitch_msb & 0x1000f) || !(rdma & 1))
			return "OVL0 layer is not plain 1080x2400 XRGB";
		if (plane != FB_BASE || pitch != FB_STRIDE)
			return "OVL0 scans another buffer; rebuild for it";
		return 0;
	}
	return "no OVL0 layer on memory";
}

/* lk-shim: the payload LK loaded right after this image (loader.h). */
int shim_payload(uint64_t *start, uint64_t *end)
{
	uintptr_t p = ((uintptr_t)_end + 0xfff) & ~(uintptr_t)0xfff;
	static const char want[] = "MAPPLEPL";
	for (int i = 0; i < 8; i++)
		if (*(volatile char *)(p + i) != want[i])
			return 0;
	uint32_t version = (uint32_t)le(p + 8, 4), nsegs = (uint32_t)le(p + 12, 4);
	if (version != 1 || nsegs == 0 || nsegs > PAYLOAD_SEGS_MAX)
		return 0;
	uint64_t extent = le(p + 0x20, 8) + le(p + 0x28, 8);	/* adt_off + adt_size */
	for (uint32_t i = 0; i < nsegs; i++) {
		uintptr_t s = p + 0x2a8 + 32 * i;
		uint64_t e = le(s + 16, 8) + le(s + 24, 8);	/* file_off + file_size */
		if (e > extent)
			extent = e;
	}
	if (extent > PAYLOAD_MAX)
		return 0;
	*start = p;
	*end = p + extent;
	return 1;
}

/* XNU's RAM against everything LK and this program occupy; 0 = clear. */
static const char *check_ram(uintptr_t dtb, uint64_t lfb, uint64_t lo, uint64_t hi, uint64_t pl_end,
			     uint64_t *a, uint64_t *b)
{
	*a = lo;
	*b = hi;
	if (lo < DRAM_LO || hi > DRAM_HI || hi <= lo || (lo & 0x3fff) || (hi & 0x3fff))
		return "XNU RAM is not 16K pages inside DRAM";
	int n = fdt_reserved(dtb, reserved, RESERVED_MAX);
	if (n <= 0)
		return "no usable /reserved-memory list from LK";
	for (int i = 0; i < n; i++)
		if (overlaps(lo, hi, reserved[i][0], reserved[i][1])) {
			*a = reserved[i][0];
			*b = reserved[i][1];
			return "XNU RAM overlaps LK reserved memory";
		}
	uint64_t fdt_end = dtb + __builtin_bswap32(*(volatile uint32_t *)(dtb + 4));
	if (overlaps(lo, hi, dtb, fdt_end))
		return "XNU RAM overlaps LK's device tree";
	uint64_t rd0, rd1;
	if (fdt_chosen_u64(dtb, "linux,initrd-start", &rd0) && fdt_chosen_u64(dtb, "linux,initrd-end", &rd1) &&
	    overlaps(lo, hi, rd0, rd1))
		return "XNU RAM overlaps LK's initrd";
	if (overlaps(lo, hi, lfb, lfb + VIDEO_BYTES))
		return "XNU RAM overlaps the framebuffer";
	if (overlaps(lo, hi, (uintptr_t)_head, pl_end))
		return "XNU RAM overlaps this image";
	return 0;
}

void shim_main(uint64_t dtb)
{
	stage = "watchdog";
	wr32(WDT_BASE, (rd32(WDT_BASE) & ~WDT_MODE_EN & 0x00ffffffU) | WDT_MODE_KEY);

	stage = "framebuffer";
	uint64_t lfb = 0;
	const char *why = check_lfb(dtb, &lfb);
	if (why)
		stop(why, lfb, 0);	/* nothing is drawn: halts with the watchdog off */
	screen_ok = 1;

	stage = "exception level";
	if ((rsr("CurrentEL") >> 2 & 3) != 1)
		stop("not entered at EL1", rsr("CurrentEL"), 0);

	stage = "scanout";
	why = check_scanout();
	if (why)
		stop(why, lfb, FB_BASE);
#if !defined(MAPPLE_RELEASE)
	con_clear(RED);
#endif
	con_str("SHIM", "Open Mapple: devonn (MT6855)");
	con_hex2("EL", "el=", rsr("CurrentEL") >> 2, "wdt=", rd32(WDT_BASE));
	con_hex("DTB", dtb);
	con_hex("LK FB", lfb);
	con_hex("SCANOUT", FB_BASE);
	con_hex("IMAGE", (uintptr_t)_head);

	stage = "payload";
	uint64_t p0, p1;
	if (!shim_payload(&p0, &p1))
		stop("no MAPPLEPL payload after the shim", (uintptr_t)_end, 0);
	uint64_t phys_base = le(p0 + 0x38, 8), mem_size = le(p0 + 0x40, 8);

	stage = "memory";
	uint64_t a, b;
	why = check_ram(dtb, lfb, phys_base, phys_base + mem_size, p1, &a, &b);
	if (why)
		stop(why, a, b);
	con_hex2("RAM", "MiB=", (uint32_t)(mem_size >> 20), "clear=", 1);
	con_skip();

	stage = "loader";
	why = loader_boot(dtb);
	stop(why, 0, 0);
}
