/*
 * MT6855 (devonn) modem, step 1: what LK left of the integrated MediaTek modem (MD1), and starting it up to its
 * first handshake and beyond (step B). USB link "md". Seen 25 Nov 2026: "md boot cycle" -> HS1 300 ms after
 * MD_KERNEL_BOOT_UP; HS1 answered; the MD's RPCs and ccci_fs requests over the CCIF rings, until it asserts in
 * NVRAM init for lack of a file server (mapple/cellular/PLAN.md, section 2b).
 *
 * LK (lk.img: app_load_modem, ccci_main_img_parsing, apply_md_mpu_region_setting, ccci_apply_md_bank0_1_hw_remap,
 * ccci_md_power_on, ccci_let_md_go, "Trigger MD run") loads md1img (md1rom + md1drdi + md1dsp, each signed) into
 * memory it reserves, sets the EMI MPU and the MD bank remaps, powers the MD1 MTCMOS on and, it seems, lets the MD
 * run. It tells Linux through its own tree: /soc/mddriver "ccci,modem_info_v2" points at a tag list (memory layout,
 * shared memory, md_chk_hdr, ...). The shim leaves LK's tree address in the boot_args page (loader.c,
 * MAPPLE_LKDTB_OFF): it is outside XNU's RAM, so it is still intact here.
 *
 * Boot-arg mp_md (default 0): 0 the "md" command only says it is off; 2 also allows "md boot" (below); 1 read only:
 *   md [status]   /chosen ccci/md properties, the lk_info header, the tag list, /reserved-memory md nodes,
 *                 the SPM MD1 power state and the always-on CCIF/CLDMA status words (MD side never touched)
 *   md smc        ATF's view (MTK_SIP_KERNEL_CCCI_CONTROL MD_POWER_CONFIG queries 3, 2, 4)
 *   md ccif       AP and MD CCIF registers and the CCIF SRAM (clock may be gated: last)
 *   md boot [cycle] [data]  mp_md=2: start the MD (see md_boot); "cycle" with the MTCMOS off/on Linux does;
 *                 "data" also starts DPMAIF right after MD_KERNEL_BOOT_UP, as Linux does (mt6855_ccmni.c)
 *   md at CMD     an AT command on ttyC0 (CCCI_UART2) once the MD is ready; answers also in the log (MD: AT<)
 *   md data ...   DPMAIF + the pdp_ip0 interface (mt6855_ccmni.c: start, status, up ADDR, down)
 *   md mipc ...   MIPC on ttyCMIPC0 (mt6855_ccmni.c): sim, reg, sig, radio, data APN (brings pdp_ip0 up), down
 *   md prep       mp_md=2: only the shared-memory preparation of step B (rings, runtime data), MD untouched
 *   md tags       the tag list (name, offset, size, small values inline)
 *   md tag NAME   hex of one tag's data (first 256 bytes)
 *   md dt PATH    every property of one node of LK's tree (e.g. /soc/mddriver, /chosen)
 *   md fs vol|ls P|stat P|cat P   the ccci_fs server's view (mt6855_ccci_fs.c): partitions, NVRAM files (read only)
 * Only "md boot" (mp_md=2) writes anything; "md smc" only asks ATF.
 */
#if defined(ARM64_BOARD_CONFIG_MT6781)
#include <stdbool.h>
#include <stdint.h>
#include <sys/param.h>
#include <sys/sysctl.h>
#include <kern/kalloc.h>
#include <kern/locks.h>
#include <kern/thread.h>
#include <kern/thread_call.h>
#include <kern/clock.h>
#include <libkern/libkern.h>
#include <machine/machine_routines.h>
#include <pexpert/pexpert.h>
#include <pexpert/arm64/boot.h>
#include <sys/errno.h>
#include "mt6855_voice.h"
#include "mt6855_speech.h"
#include "mt6855_sim.h"
#include <sys/systm.h>

extern int mt6855_mic_test(void);
extern int mt6855_qmux_serving_check(struct mt6855_serving *serving);
extern int mt6855_qmux_mode_check(unsigned *queried, unsigned *reported);
extern int mt6855_qmux_sim_check(bool event, unsigned *present, unsigned *app);
extern int mt6855_qmux_voice_check(unsigned *count);
extern int mt6855_mic_calibrate(void);
extern int mt6855_receiver_route(bool enable, bool testTone);
extern int mt6855_receiver_activity(unsigned high[3], unsigned changes[3], unsigned *calibrated);
void mt6855_md_link(const char *args, char *out, size_t outLen);       /* bsd/dev/usb_link.c */
extern kern_return_t thread_terminate(thread_t thread);

#define MAPPLE_LKDTB_OFF        0x3f00          /* mapple/loader/shim/loader.c */
#define LKDTB_MAGIC             0x3142544448504d4dULL   /* "MMPHDTB1" */
#define FDT_MAGIC               0xd00dfeed
#define FDT_MAX                 (2u << 20)

static LCK_GRP_DECLARE(md_grp, "mp_md");
static LCK_MTX_DECLARE(md_lock, &md_grp);
static uint32_t md_mode;
static bool md_mode_read;
static uint8_t *fdt;                    /* a copy of LK's tree */
static uint32_t fdt_size;
static uint64_t fdt_pa;

/* ---- reply buffer ---- */
static char *o_buf;
static size_t o_len, o_pos;
#define OUT(...) do { if (o_pos < o_len) o_pos += (size_t)snprintf(o_buf + o_pos, o_len - o_pos, __VA_ARGS__); } while (0)

static uint32_t
be32(const uint8_t *p)
{
	return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static uint32_t
rd32pa(uint64_t pa)
{
	return ml_phys_read_word_64(pa);
}

/* ---- LK's tree ---- */
static int
fdt_load(void)
{
	if (fdt) {
		return 0;
	}
	uint64_t ba = ((boot_args *)PE_state.bootArgs)->topOfKernelData - 0x4000 + MAPPLE_LKDTB_OFF;
	uint64_t magic = ml_phys_read_double_64(ba);
	if (magic != LKDTB_MAGIC) {
		return ENOENT;
	}
	fdt_pa = ml_phys_read_double_64(ba + 8);
	if (fdt_pa == 0 || (fdt_pa & 7) || __builtin_bswap32(rd32pa(fdt_pa)) != FDT_MAGIC) {
		return EINVAL;
	}
	uint32_t size = __builtin_bswap32(rd32pa(fdt_pa + 4));
	if (size < 64 || size > FDT_MAX) {
		return E2BIG;
	}
	uint8_t *buf = kalloc_data((size + 3) & ~3u, Z_WAITOK | Z_ZERO);
	if (!buf) {
		return ENOMEM;
	}
	for (uint32_t i = 0; i < size; i += 4) {
		uint32_t w = rd32pa(fdt_pa + i);
		memcpy(buf + i, &w, MIN(4u, size - i));
	}
	fdt = buf;
	fdt_size = size;
	return 0;
}

#define FDT_BEGIN_NODE  1
#define FDT_END_NODE    2
#define FDT_PROP        3
#define FDT_NOP         4
#define FDT_END         9

/* Walks the structure block; calls fn for every property with the node's full path. Returns early when fn != 0. */
typedef int (*prop_fn)(const char *path, const char *name, const uint8_t *val, uint32_t len, void *ctx);

static int
fdt_walk(prop_fn fn, void *ctx)
{
	uint32_t off_struct = be32(fdt + 8), off_strings = be32(fdt + 12);
	uint32_t size_struct = be32(fdt + 36);
	char path[256];
	size_t plen = 0;
	uint32_t p = off_struct, end = off_struct + size_struct;
	int depth = 0;

	path[0] = 0;
	if (end > fdt_size) {
		end = fdt_size;
	}
	while (p + 4 <= end) {
		uint32_t tok = be32(fdt + p);
		p += 4;
		if (tok == FDT_BEGIN_NODE) {
			const char *nm = (const char *)fdt + p;
			size_t n = strnlen(nm, end - p);
			if (depth > 0 && plen + 1 + n < sizeof(path)) {
				path[plen++] = '/';
				memcpy(path + plen, nm, n);
				plen += n;
				path[plen] = 0;
			}
			depth++;
			p = (p + (uint32_t)n + 1 + 3) & ~3u;
		} else if (tok == FDT_END_NODE) {
			depth--;
			while (plen > 0 && path[plen] != '/') {
				plen--;
			}
			path[plen] = 0;
			if (depth <= 0) {
				break;
			}
		} else if (tok == FDT_PROP) {
			uint32_t len = be32(fdt + p), nameoff = be32(fdt + p + 4);
			p += 8;
			if (p + len > end || off_strings + nameoff >= fdt_size) {
				return -1;
			}
			int r = fn(plen ? path : "/", (const char *)fdt + off_strings + nameoff, fdt + p, len, ctx);
			if (r) {
				return r;
			}
			p = (p + len + 3) & ~3u;
		} else if (tok == FDT_NOP) {
			continue;
		} else {
			break;
		}
	}
	return 0;
}

static bool
printable(const uint8_t *v, uint32_t len)
{
	if (len < 2 || v[len - 1] != 0 || v[0] == 0) {
		return false;
	}
	for (uint32_t i = 0; i + 1 < len; i++) {
		if (v[i] != 0 && (v[i] < 0x20 || v[i] > 0x7e)) {
			return false;
		}
	}
	return true;
}

static void
show_prop(const char *path, const char *name, const uint8_t *v, uint32_t len)
{
	OUT("%s:%s[%u] =", path, name, len);
	if (printable(v, len)) {
		OUT(" \"");
		for (uint32_t i = 0; i + 1 < len && i < 160; i++) {
			OUT("%c", v[i] ? v[i] : '|');
		}
		OUT("\"\n");
		return;
	}
	for (uint32_t i = 0; i + 4 <= len && i < 96; i += 4) {
		OUT(" %08x", be32(v + i));
	}
	OUT("%s\n", len > 96 ? " ..." : "");
}

struct find_ctx {
	const char *path, *name;
	const uint8_t *val;
	uint32_t len;
};

static int
find_fn(const char *path, const char *name, const uint8_t *v, uint32_t len, void *c)
{
	struct find_ctx *f = c;
	if (strcmp(path, f->path) == 0 && strcmp(name, f->name) == 0) {
		f->val = v;
		f->len = len;
		return 1;
	}
	return 0;
}

static const uint8_t *
fdt_prop(const char *path, const char *name, uint32_t *len)
{
	struct find_ctx f = { path, name, NULL, 0 };
	(void)fdt_walk(find_fn, &f);
	*len = f.len;
	return f.val;
}

static bool
mdish(const char *s)
{
	static const char *const keys[] = { "ccci", "md", "modem", "mdinfo", "smem", "ccb", "sib", NULL };
	char low[96];
	size_t i;
	for (i = 0; s[i] && i + 1 < sizeof(low); i++) {
		low[i] = (s[i] >= 'A' && s[i] <= 'Z') ? (char)(s[i] + 32) : s[i];
	}
	low[i] = 0;
	for (int k = 0; keys[k]; k++) {
		if (strnstr(low, keys[k], sizeof(low))) {
			return true;
		}
	}
	return false;
}

static int
chosen_fn(const char *path, const char *name, const uint8_t *v, uint32_t len, __unused void *c)
{
	if (strcmp(path, "/chosen") == 0 && mdish(name) && strcmp(name, "bootargs") != 0) {
		show_prop(path, name, v, len);
	} else if (strncmp(path, "/reserved-memory/", 17) == 0 && mdish(path + 17) && strcmp(name, "reg") == 0) {
		show_prop(path, name, v, len);
	}
	return 0;
}

struct path_ctx {
	const char *path;
	int n;
};

static int
path_fn(const char *path, const char *name, const uint8_t *v, uint32_t len, void *c)
{
	struct path_ctx *pc = c;
	size_t n = strlen(pc->path);
	/* "PATH*": every node under PATH, its reg, size, alloc-ranges and no-map only (the memory map) */
	if (n > 0 && pc->path[n - 1] == '*') {
		if (strncmp(path, pc->path, n - 1) == 0 && (strcmp(name, "reg") == 0 || strcmp(name, "size") == 0 ||
		    strcmp(name, "alloc-ranges") == 0 || strcmp(name, "no-map") == 0)) {
			show_prop(path, name, v, len);
			pc->n++;
		}
		return 0;
	}
	if (strcmp(path, pc->path) == 0) {
		show_prop(path, name, v, len);
		pc->n++;
	}
	return 0;
}

/* ---- LK's ccci tag list (ccci,modem_info_v2) ---- */
struct lk_info {
	uint64_t base;
	uint32_t size;
	int32_t err, version, tag_num;
	uint32_t ld_flag;
};

static bool
lk_info_get(struct lk_info *li)
{
	uint32_t len;
	const uint8_t *v = fdt_prop("/soc/mddriver", "ccci,modem_info_v2", &len);
	if (!v || len < 28) {
		return false;
	}
	/* LK stores it as a little-endian struct (it is a blob, not cells) */
	memcpy(&li->base, v, 8);
	memcpy(&li->size, v + 8, 4);
	memcpy(&li->err, v + 12, 4);
	memcpy(&li->version, v + 16, 4);
	memcpy(&li->tag_num, v + 20, 4);
	memcpy(&li->ld_flag, v + 24, 4);
	return true;
}

/* Tag v2: char name[64]; u32 data_offset, data_size, next_tag_offset (offsets from the tag area's base). */
#define TAG_NAME 64
static void
tags_walk(const struct lk_info *li, const char *want)
{
	uint64_t base = li->base;
	uint32_t off = 0;
	if (base == 0 || li->size == 0 || li->size > (16u << 20)) {
		OUT("tags: no usable area\n");
		return;
	}
	for (int i = 0; i < li->tag_num && i < 128; i++) {
		char name[TAG_NAME + 1];
		uint32_t w[3];
		for (int k = 0; k < TAG_NAME; k += 4) {
			uint32_t x = rd32pa(base + off + (uint32_t)k);
			memcpy(name + k, &x, 4);
		}
		name[TAG_NAME] = 0;
		for (int k = 0; k < 3; k++) {
			w[k] = rd32pa(base + off + TAG_NAME + 4u * (uint32_t)k);
		}
		if (!want) {
			OUT("tag %2d @+%05x %-24s data +%05x size %u", i, off, name, w[0], w[1]);
			if (w[1] >= 4 && w[1] <= 16) {
				OUT(" :");
				for (uint32_t k = 0; k < w[1]; k += 4) {
					OUT(" %08x", rd32pa(base + w[0] + k));
				}
			}
			OUT("\n");
		} else if (strcmp(name, want) == 0) {
			OUT("tag %s: %u bytes at pa 0x%llx\n", name, w[1], base + w[0]);
			for (uint32_t k = 0; k < w[1] && k < 768; k += 4) {
				OUT("%s%08x", k % 32 == 0 ? (k ? "\n " : " ") : " ", rd32pa(base + w[0] + k));
			}
			OUT("\n");
			return;
		}
		if (w[2] == 0 || w[2] <= off || w[2] >= li->size) {
			break;
		}
		off = w[2];
	}
	if (want) {
		OUT("tag %s not found\n", want);
	}
}

/* ---- always-on status words (AP side only) ---- */
static void
hw_status(void)
{
	/* SPM (md_power_o1 syscon, mt6855-scpsys) at 0x1c001000: PWR_STATUS / PWR_STATUS_2ND and the words around the
	 * MD1 power control (LK prints md1_pwr_con). Offsets are printed raw; decode on the host. */
	static const uint32_t spm_off[] = { 0x000, 0x0e00, 0x0e04, 0x0e08, 0x0e0c, 0x0e10, 0x0e14, 0x0e18, 0x0e1c,
		                            0x0e20, 0x0e24, 0x0e28, 0x0e2c, 0x0f2c, 0x0f34, 0x0f38, 0x0f40 };
	OUT("spm:");
	for (unsigned i = 0; i < sizeof(spm_off) / sizeof(spm_off[0]); i++) {
		OUT(" %03x=%08x", spm_off[i], rd32pa(0x1c001000ull + spm_off[i]));
	}
	OUT("\n");
	/* infracfg_ao module clock-gate status words (1 = gated): CG_0..3 */
	OUT("md bus protection sta: infrasys1 %08x emisys0 %08x (md: bit 9, bits 16-17)\n", rd32pa(0x10001c5c),
	    rd32pa(0x10001c6c));
	OUT("infracfg_ao cg sta: 090=%08x 094=%08x 0ac=%08x 0c8=%08x\n", rd32pa(0x10001090), rd32pa(0x10001094),
	    rd32pa(0x100010ac), rd32pa(0x100010c8));
	/* infracfg 0x1020e300/304: md_boot_status0/1 (ccci_md_all.ko md_cd_get_md_bootup_status) */
	OUT("infracfg md_boot_status0 %08x status1 %08x\n", rd32pa(0x1020e300), rd32pa(0x1020e304));
}

/* MTK_SIP_KERNEL_CCCI_CONTROL (0xc2000505), MD_POWER_CONFIG (6) sub-ids (eccci/platform/modem_secure_base.h):
 * 0 MD_KERNEL_BOOT_UP (md_cd_let_md_go: never here), 1 MD_LK_BOOT_UP, 2 MD_CHECK_FLAG, 3 MD_CHECK_DONE (0 = "BROM PASS",
 * polled by md_start_platform), 4 MD_BOOT_STATUS (boot_ret, boot_status_0/1), 8 MD_LK_BOOT_PLAT. */
#define SIP_CCCI_CONTROL        0xc2000505
static void
sip_ccci(uint64_t op, uint64_t arg, uint64_t r[4])
{
	register uint64_t x0 __asm__("x0") = SIP_CCCI_CONTROL;
	register uint64_t x1 __asm__("x1") = op;
	register uint64_t x2 __asm__("x2") = arg;
	register uint64_t x3 __asm__("x3") = 0;
	__asm__ volatile ("smc #0" : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3) : : "x4", "x5", "x6", "x7", "x8", "x9",
	    "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17", "memory");
	r[0] = x0;
	r[1] = x1;
	r[2] = x2;
	r[3] = x3;
}

static void
smc_status(void)
{
	uint64_t r[4];
	sip_ccci(6, 3, r);
	OUT("sip MD_CHECK_DONE: %llx (0 = BROM pass) %llx %llx %llx\n", r[0], r[1], r[2], r[3]);
	sip_ccci(6, 2, r);
	OUT("sip MD_CHECK_FLAG: %llx %llx %llx %llx\n", r[0], r[1], r[2], r[3]);
	sip_ccci(6, 4, r);
	OUT("sip MD_BOOT_STATUS: boot_ret %llx status0 %llx status1 %llx %llx\n", r[0], r[1], r[2], r[3]);
}

/* AP-side CCIF (0x10209000, ccif_hif_reg.h): CON BUSY START TCHNUM RCHNUM ACK IRQ0/1_MASK, then the SRAM
 * (CHDATA, 0x200 bytes; the control/runtime data area is at its end). Its clock may be gated: run last. */
static void
ccif_status(void)
{
	static const uint32_t off[] = { 0x00, 0x04, 0x08, 0x0c, 0x10, 0x14, 0x20, 0x24 };
	OUT("ap_ccif:");
	for (unsigned i = 0; i < sizeof(off) / sizeof(off[0]); i++) {
		OUT(" %02x=%08x", off[i], rd32pa(0x10209000ull + off[i]));
	}
	OUT("\nmd_ccif:");
	for (unsigned i = 0; i < sizeof(off) / sizeof(off[0]); i++) {
		OUT(" %02x=%08x", off[i], rd32pa(0x1020a000ull + off[i]));
	}
	for (uint32_t k = 0; k < 0x200; k += 4) {
		if (k % 32 == 0) {
			OUT("\nsram +%03x:", k);
		}
		OUT(" %08x", rd32pa(0x10209000ull + 0x100 + k));
	}
	OUT("\n");
}

/*
 * "md boot" (mp_md=2): the rest of Linux's md_cd_power_on + md_cd_let_md_go for this generation (md_gen 6297,
 * power_flow_config 2 = only SRCLKEN_O1_BIT; eccci/platform/md_sys1_platform.c), on the MD that LK left powered with
 * its BROM check passed (MD_CHECK_DONE 0). Linux powers the MD off and on once more before this (md_start_platform,
 * first boot); the MTCMOS and the PMIC rails are left as LK set them here. Steps:
 *   flight_mode_set_by_atf(false)  SMC MD_FLIGHT_MODE_SET (7), 0
 *   md_cd_topclkgen_on             topckgen+0 (CLK_MODE) bits 8, 9 cleared (only written when set)
 *   mtk_ccci_cfg_srclken_o1_on     SPM (md_power_o1 0x1c001000)+0 = 0x0B160001, +8 |= srclken_o1 (0x4000)
 *   md_cd_let_md_go                SMC MD_POWER_CONFIG (6), MD_KERNEL_BOOT_UP (0)
 * "md boot cycle" first does Linux's MTCMOS off/on around those steps (md_mtcmos_cycle/on, below), as Linux does,
 * then 20 s of watching (a thread, the log): AP CCIF RCHNUM (bit 15 = D2H_SRAM: handshake 1 in the CCIF SRAM's tail),
 * MD_BOOT_STATUS and the SPM MD word. No reply is sent yet: the MD is expected to time out and assert.
 */
#define AP_CCIF         0x10209000ull
#define SPM_BASE        0x1c001000ull
#define TOPCKGEN        0x10000000ull
static bool md_booted;

static void
ccif_sram_log(const char *why)
{
	printf("MD: %s: ap_ccif con %08x busy %08x start %08x tch %08x rch %08x ack %08x\n", why, rd32pa(AP_CCIF),
	    rd32pa(AP_CCIF + 4), rd32pa(AP_CCIF + 8), rd32pa(AP_CCIF + 0xc), rd32pa(AP_CCIF + 0x10), rd32pa(AP_CCIF + 0x14));
	for (uint32_t k = 0; k < 0x200; k += 32) {
		printf("MD: sram +%03x: %08x %08x %08x %08x %08x %08x %08x %08x\n", k,
		    rd32pa(AP_CCIF + 0x100 + k), rd32pa(AP_CCIF + 0x104 + k), rd32pa(AP_CCIF + 0x108 + k),
		    rd32pa(AP_CCIF + 0x10c + k), rd32pa(AP_CCIF + 0x110 + k), rd32pa(AP_CCIF + 0x114 + k),
		    rd32pa(AP_CCIF + 0x118 + k), rd32pa(AP_CCIF + 0x11c + k));
	}
}

/*
 * Step B: answering handshake 1 and reading what the MD sends over the CCIF ring queues (mp_md=2, "md boot cycle").
 * Facts: eccci ccci_modem.c (ccci_md_prepare_runtime_data, config_ap_side_feature), modem_sys1.c
 * (md_cd_send_runtime_data_v2, config_ap_runtime_data_v2_1), hif/ccci_hif_ccif.c (md_ccif_ring_buf_init, ring sizes
 * for md_gen 6295-6297, md_ccif_send), hif/ccci_ringbuf.c (ring and packet format), fsm/ccci_fsm.c (HS1/HS2).
 *
 * Shared memory comes from LK's tags: nc_smem_layout (non-cacheable, at 0x8e000000), 40-byte entries {u64 ap_pa,
 * u64 0, u32 smem user id, u32 offset, u32 size, u32 0, u32 flags, u32 md offset}, seen by the MD at 0x40000000 + md
 * offset (bank 4); the cacheable users from md1_bank4_cache_info/_layout (at 0x8a000000, MD 0x48000000).
 */
#define SMEM_RAW_DBM            0
#define SMEM_CCB_START          1
#define SMEM_RAW_CCB_CTRL       4
#define SMEM_RAW_NETD           7
#define SMEM_RAW_USB            8
#define SMEM_RAW_AUDIO          9
#define SMEM_RAW_MDCCCI_DBG     12
#define SMEM_RAW_RUNTIME_DATA   14
#define SMEM_CCISM_SCP          16
#define SMEM_CCISM_MCU          19
#define SMEM_CCISM_MCU_EXP      20
#define SMEM_RAW_MD_CONSYS      22
#define SMEM_RAW_USIP           24
#define SMEM_MD_WIFI_PROXY      31
#define SMEM_MD_NVRAM_CACHE     32
#define SMEM_MD_DRDI            41
#define MD_RX_PACKET_BUFFER     3584u  /* DPMAIF v3 BAT buffer, including 16-byte CCCI header */

struct smem_rgn {
	uint32_t id, size, md;
	uint64_t ap;
};
#define RGN_MAX 32
static struct smem_rgn rgns[RGN_MAX];
static int nrgns;
static uint64_t nc_base, c_base;
static uint32_t nc_size, c_size, c_md;

static bool
tag_find(const char *want, uint64_t *pa, uint32_t *size)
{
	struct lk_info li;
	uint32_t off = 0;

	if (fdt_load() || !lk_info_get(&li)) {
		return false;
	}
	for (int i = 0; i < li.tag_num && i < 128; i++) {
		char name[TAG_NAME + 1];
		for (int k = 0; k < TAG_NAME; k += 4) {
			uint32_t x = rd32pa(li.base + off + (uint32_t)k);
			memcpy(name + k, &x, 4);
		}
		name[TAG_NAME] = 0;
		uint32_t d = rd32pa(li.base + off + TAG_NAME), sz = rd32pa(li.base + off + TAG_NAME + 4);
		uint32_t next = rd32pa(li.base + off + TAG_NAME + 8);
		if (strcmp(name, want) == 0) {
			*pa = li.base + d;
			*size = sz;
			return true;
		}
		if (next == 0 || next <= off || next >= li.size) {
			break;
		}
		off = next;
	}
	return false;
}

/* the tags are only 4-byte aligned: 64-bit fields as two words */
static uint64_t
rd64u(uint64_t pa)
{
	return (uint64_t)rd32pa(pa) | (uint64_t)rd32pa(pa + 4) << 32;
}

static void
rgn_parse(const char *tag)
{
	uint64_t pa;
	uint32_t size;

	if (!tag_find(tag, &pa, &size)) {
		printf("MD: no tag %s\n", tag);
		return;
	}
	for (uint32_t o = 0; o + 40 <= size && nrgns < RGN_MAX; o += 40) {
		struct smem_rgn *r = &rgns[nrgns++];
		r->ap = rd64u(pa + o);
		r->id = rd32pa(pa + o + 16);
		r->size = rd32pa(pa + o + 24);
		r->md = 0x40000000u + rd32pa(pa + o + 36);
	}
}

static const struct smem_rgn *
rgn(uint32_t id)
{
	for (int i = 0; i < nrgns; i++) {
		if (rgns[i].id == id && rgns[i].size) {
			return &rgns[i];
		}
	}
	return NULL;
}

static bool
rgns_load(void)
{
	uint64_t pa;
	uint32_t size;

	if (nrgns) {
		return true;
	}
	rgn_parse("nc_smem_layout");
	if (tag_find("smem_layout", &pa, &size) && size >= 40) {
		nc_base = rd64u(pa);
		nc_size = rd32pa(pa + 32);              /* total_smem_size */
	}
	if (tag_find("md1_bank4_cache_info", &pa, &size) && size >= 24) {
		c_base = rd64u(pa);
		c_md = 0x40000000u + rd32pa(pa + 8);
		c_size = rd32pa(pa + 12);
	}
	/* cacheable users (get_md_cache_region_info): md1_bank4_cache_layout, 24-byte items {u64 ap, u32 offset in the
	 * cacheable bank, u32 size, u32 id, u32 0}; the MD sees them at c_md + offset */
	if (c_base && tag_find("md1_bank4_cache_layout", &pa, &size)) {
		for (uint32_t o = 0; o + 24 <= size && nrgns < RGN_MAX; o += 24) {
			struct smem_rgn *r = &rgns[nrgns++];
			r->ap = rd64u(pa + o);
			r->md = c_md + rd32pa(pa + o + 8);
			r->size = rd32pa(pa + o + 12);
			r->id = rd32pa(pa + o + 16);
		}
	}
	for (int i = 0; i < nrgns; i++) {
		printf("MD: smem id %2u ap 0x%llx md 0x%08x size 0x%x\n", rgns[i].id, rgns[i].ap, rgns[i].md, rgns[i].size);
	}
	printf("MD: nc smem 0x%llx+0x%x, c smem 0x%llx+0x%x (md 0x%x)\n", nc_base, nc_size, c_base, c_size, c_md);
	return nrgns > 0 && nc_base && rgn(SMEM_CCISM_MCU) && rgn(SMEM_RAW_RUNTIME_DATA);
}

/* word access to the shared memory (outside XNU's RAM: physical accessors) */
static inline void
wr32pa(uint64_t pa, uint32_t v)
{
	ml_phys_write_word_64(pa, v);
}

static void
zero_pa(uint64_t pa, uint32_t len)
{
	for (uint32_t i = 0; i < len; i += 8) {
		ml_phys_write_double_64(pa + i, 0);
	}
}

/* The stock mdinit publishes one pair of 32-byte CCB descriptors per channel
 * before starting MD1. The geometry below is the MT6855 ccb_configs table in
 * this phone's ccci_md_all.ko. Lengths in the mailbox are bytes. */
struct md_ccb_channel {
	uint32_t dl_page, ul_page, dl_pages, ul_pages;
};
#define MD_CCB_RAW_OFFSET 0x200000u
static uint32_t ccb_used;

static bool
ccb_prepare(void)
{
	static const struct md_ccb_channel channels[20] = {
		[0] = { 1024, 1024, 32, 32 },    /* DHL control */
		[1] = { 20480, 128, 6, 1 },      /* exception */
		[2] = { 512, 1024, 72, 32 },     /* protocol stack */
		[3] = { 512, 128, 64, 1 },       /* hardware loggers */
		[4] = { 512, 128, 64, 1 },
		[5] = { 512, 128, 256, 1 },
		/* 6 through 16 use one 128-byte page per direction. */
		[17] = { 128, 128, 5, 1 },
		[18] = { 512, 1024, 32, 16 },    /* MD monitor */
		[19] = { 66560, 66560, 8, 8 },   /* META */
	};
	const struct md_ccb_channel dummy = { 128, 128, 1, 1 };
	const struct smem_rgn *ctrl = rgn(SMEM_RAW_CCB_CTRL), *data = rgn(SMEM_CCB_START);
	uint32_t total = 0;
	ccb_used = 0;
	if (!ctrl || ctrl->size < sizeof(channels) / sizeof(channels[0]) * 64 ||
	    !data || data->size < MD_CCB_RAW_OFFSET) {
		printf("MD: CCB regions missing or too small\n");
		return false;
	}
	for (unsigned i = 0; i < sizeof(channels) / sizeof(channels[0]); i++) {
		const struct md_ccb_channel *c = channels[i].dl_page ? &channels[i] : &dummy;
		total += c->dl_page * c->dl_pages + c->ul_page * c->ul_pages;
		/* The three CCB users have independently page-aligned allocations. */
		if (i >= 17) {
			total = (total + 4095u) & ~4095u;
		}
	}
	if (total > MD_CCB_RAW_OFFSET) {
		return false;
	}
	zero_pa(data->ap, total);
	for (unsigned i = 0; i < sizeof(channels) / sizeof(channels[0]); i++) {
		const struct md_ccb_channel *c = channels[i].dl_page ? &channels[i] : &dummy;
		uint64_t hdr = ctrl->ap + 64 * i;
		zero_pa(hdr, 64);
		wr32pa(hdr + 20, c->dl_page);
		wr32pa(hdr + 24, c->dl_page * c->dl_pages);
		wr32pa(hdr + 28, 0xeeff0011);
		wr32pa(hdr + 52, c->ul_page);
		wr32pa(hdr + 56, c->ul_page * c->ul_pages);
		wr32pa(hdr + 60, 0xeeff0011);
	}
	__builtin_arm_dsb(0xf);
	ccb_used = total;
	printf("MD: CCB ready: 20 channels, ctrl MD 0x%x, data MD 0x%x size 0x%x\n",
	    ctrl->md, data->md, ccb_used);
	return true;
}

/* ---- CCIF ring queues (ccci_ringbuf.c): per queue [EE0000EE x2][rx r,w,len][tx r,w,len][rx buf][tx buf][FF0000FF x2] */
#define QNUM 16
static const uint32_t rxq_k[QNUM] = { 80, 80, 40, 80, 20, 20, 64, 0, 8 };
static const uint32_t txq_k[QNUM] = { 128, 40, 8, 40, 20, 20, 64, 0, 8 };
static const uint32_t rxe_k[QNUM] = { 12, 32, 8, 0, 0, 0, 8 };
static const uint32_t txe_k[QNUM] = { 12, 32, 8, 0, 0, 0, 8 };
static uint64_t ring[QNUM];             /* pa of struct ccci_ringbuf (after the 8-byte header) */
#define RB_CTL_LEN 40

static void
rings_init(uint64_t base, uint32_t size, const uint32_t *rx, const uint32_t *tx, uint64_t *out)
{
	uint64_t p = base;
	zero_pa(base, size & ~7u);
	for (int i = 0; i < QNUM; i++) {
		uint32_t rl = rx[i] * 1024, tl = tx[i] * 1024, len = RB_CTL_LEN + rl + tl;
		if (p + len > base + size) {
			printf("MD: rings do not fit at queue %d\n", i);
			return;
		}
		wr32pa(p, 0xEE0000EE);
		wr32pa(p + 4, 0xEE0000EE);
		wr32pa(p + len - 4, 0xFF0000FF);
		wr32pa(p + len - 8, 0xFF0000FF);
		wr32pa(p + 8 + 8, rl);          /* rx_control.length */
		wr32pa(p + 8 + 20, tl);         /* tx_control.length */
		if (out) {
			out[i] = p + 8;
		}
		p += len;
	}
}

/* Before MD_KERNEL_BOOT_UP (ccif_start + ccci_md_clear_smem, the parts we need): SRAM, rings, runtime data. */
static bool
step_b_prepare(void)
{
	if (!rgns_load()) {
		printf("MD: step B: no shared memory layout from LK\n");
		return false;
	}
#define STAGE(...) do { printf("MD: prep: " __VA_ARGS__); delay_for_interval(300, NSEC_PER_MSEC); } while (0)
	STAGE("layout loaded (%d regions), clearing the CCIF SRAM\n", nrgns);
	for (uint32_t k = 0; k < 0x200; k += 4) {
		wr32pa(AP_CCIF + 0x100 + k, 0);
	}
	const struct smem_rgn *m = rgn(SMEM_CCISM_MCU), *e = rgn(SMEM_CCISM_MCU_EXP), *rt = rgn(SMEM_RAW_RUNTIME_DATA);
	STAGE("rings at 0x%llx size 0x%x\n", m->ap, m->size);
	rings_init(m->ap, m->size, rxq_k, txq_k, ring);
	if (e) {
		STAGE("exception rings at 0x%llx size 0x%x\n", e->ap, e->size);
		rings_init(e->ap, e->size, rxe_k, txe_k, NULL);
	}
	STAGE("runtime data at 0x%llx size 0x%x\n", rt->ap, rt->size);
	zero_pa(rt->ap, rt->size);
	const struct smem_rgn *dbg = rgn(SMEM_RAW_MDCCCI_DBG);
	if (dbg) {
		STAGE("md ccci dbg at 0x%llx size 0x%x\n", dbg->ap, dbg->size);
		zero_pa(dbg->ap, dbg->size);
	}
	if (!ccb_prepare()) {
		return false;
	}
	STAGE("done\n");
	printf("MD: step B: rings at 0x%llx (md 0x%x), runtime data at 0x%llx (md 0x%x)\n", m->ap, m->md, rt->ap, rt->md);
	return true;
}

/* ---- the runtime data (ccci_md_prepare_runtime_data) ---- */
enum { F_NOT_EXIST, F_NOT_SUPPORT, F_MUST, F_OPTIONAL, F_BACKWARD };
static uint64_t rt_pa;

static void
rt_append(uint8_t id, uint8_t mask, uint8_t ver, const uint32_t *data, uint32_t len)
{
	wr32pa(rt_pa, (uint32_t)id | (uint32_t)(mask | ver << 4) << 8);
	wr32pa(rt_pa + 4, len);
	rt_pa += 8;
	for (uint32_t i = 0; i < len; i += 4) {
		wr32pa(rt_pa + i, data[i / 4]);
	}
	rt_pa += len;
}

/* what this AP offers per feature (config_ap_side_feature, this phone): 0 = not supported */
static bool
ap_feature(uint8_t id, uint32_t *d, uint32_t *len)
{
	const struct smem_rgn *r = NULL;
	uint32_t rid = 0;

	memset(d, 0, 16 * 4);
	*len = 16;                              /* ccci_misc_info_element */
	switch (id) {
	case 0:                                 /* BOOT_INFO: control channel, normal boot, "phone" attribute */
		d[0] = 0;
		d[1] = 0;
		d[2] = 1u << 1;
		return true;
	case 1:                                 /* EXCEPTION_SHARE_MEMORY */
		r = rgn(SMEM_RAW_MDCCCI_DBG);
		*len = 8;
		d[0] = r ? r->md : 0;
		d[1] = 64 * 1024;
		return true;
	case 2: rid = SMEM_CCISM_MCU; break;            /* CCIF_SHARE_MEMORY */
	case 5: case 6: case 8: case 19:                /* HIF_DMA_REMAP, RTC_32K_LESS, GPS_COCLOCK, EE_AFTER_EPOF */
		return true;
	case 7:                                         /* RANDOM_SEED */
		d[0] = (uint32_t)mach_absolute_time();
		return true;
	case 9: case 12:                                /* SBP_ID (0: default), C2K flags */
		return true;
	case 10:                                        /* MISC_INFO_CCCI: sequence check, polling MD status */
		d[0] = 3;
		return true;
	case 11: {                                      /* CLIB_TIME: seconds, time zone */
		clock_sec_t s;
		clock_usec_t us;
		clock_get_calendar_microtime(&s, &us);
		d[0] = (uint32_t)s;
		d[1] = (uint32_t)((uint64_t)s >> 32);
		return true;
	}
	case 14: rid = SMEM_CCISM_SCP; break;           /* CCISM_SHARE_MEMORY */
	case 15:                                        /* CCB: ctrl region, data (all CCB users) */
		r = rgn(SMEM_RAW_CCB_CTRL);
		d[0] = r ? r->md : 0;
		d[1] = r ? r->size : 0;
		r = rgn(SMEM_CCB_START);
		d[2] = r ? r->md : 0;
		d[3] = ccb_used;
		return true;
	case 16:                                        /* DHL raw: CCB data after its first 2 MiB */
		r = rgn(SMEM_CCB_START);
		*len = 8;
		d[0] = r && r->size > MD_CCB_RAW_OFFSET ? r->md + MD_CCB_RAW_OFFSET : 0;
		d[1] = r && r->size > MD_CCB_RAW_OFFSET ? r->size - MD_CCB_RAW_OFFSET : 0;
		return true;
	case 17: rid = SMEM_RAW_NETD; break;
	case 18: rid = SMEM_RAW_USB; break;
	case 20:                                        /* AP_CCMNI_MTU: stock devonn advertises 0xdf0 bytes */
		*len = 4;
		d[0] = MD_RX_PACKET_BUFFER - 16;
		return true;
	case 25:                                        /* LWA: no region */
		*len = 8;
		return true;
	case 26: rid = SMEM_RAW_AUDIO; break;
	case 27:                                        /* MULTI_MD_MPU */
		*len = 0;
		return true;
	case 28: rid = SMEM_CCISM_MCU_EXP; break;
	case 30: rid = SMEM_RAW_MD_CONSYS; break;
	case 31: rid = SMEM_RAW_USIP; break;
	case 32:                                        /* MTEE: off */
		*len = 4;
		return true;
	case 35: rid = SMEM_MD_WIFI_PROXY; break;
	case 36: rid = SMEM_MD_NVRAM_CACHE; break;
	case 38: { /* MD_MEM_AP_VIEW_INF: each entry is { MD address, size, AP low, AP high }. */
		uint64_t hdr;
		uint32_t bytes;
		if (!tag_find("hdr_tbl_inf", &hdr, &bytes) || bytes < 24 ||
		    (rd32pa(hdr + 12) & 0xffff) || !nc_base || !c_base) {
			return false;
		}
		uint64_t rom = rd64u(hdr);
		d[0] = 0;
		d[1] = rd32pa(hdr + 8);
		d[2] = (uint32_t)rom;
		d[3] = (uint32_t)(rom >> 32);
		d[4] = 0x40000000;
		d[5] = nc_size;
		d[6] = (uint32_t)nc_base;
		d[7] = (uint32_t)(nc_base >> 32);
		d[8] = c_md;
		d[9] = c_size;
		d[10] = (uint32_t)c_base;
		d[11] = (uint32_t)(c_base >> 32);
		*len = 12 * sizeof(*d);
		return rom && d[1] && nc_size && c_size;
	}
	case 45: rid = SMEM_MD_DRDI; break;             /* AMMS_DRDI_COPY */
	default:
		return false;
	}
	r = rgn(rid);
	*len = 8;
	d[0] = r ? r->md : 0;
	d[1] = r ? r->size : 0;
	return true;
}

/* HS1 -> runtime data in the shared memory + ap_query_md_feature_v2_1 through the CCIF SRAM (channel 15). */
static int
hs1_reply(void)
{
	uint8_t mdf[64];
	uint32_t d[16], len;
	const struct smem_rgn *rt = rgn(SMEM_RAW_RUNTIME_DATA);

	if (rd32pa(AP_CCIF + 0x100 + 0x10) != 0x49434343 || rd32pa(AP_CCIF + 0x100 + 0x54) != 0x49434343) {
		printf("MD: HS1 patterns wrong\n");
		return -1;
	}
	for (int i = 0; i < 64; i += 4) {
		uint32_t w = rd32pa(AP_CCIF + 0x100 + 0x14 + (uint32_t)i);
		memcpy(mdf + i, &w, 4);
	}
	rt_pa = rt->ap;
	int must = 0, opt = 0;
	for (uint8_t i = 0; i < 64; i++) {
		uint8_t mask = mdf[i] & 0xf, ver = mdf[i] >> 4;
		bool ap = ap_feature(i, d, &len);
		if (mask == F_MUST) {
			if (!ap) {
				printf("MD: HS1: MD requires feature %u, not offered\n", i);
				return -1;
			}
			rt_append(i, F_MUST, ver, d, len);
			must++;
		} else if (mask == F_OPTIONAL || mask == F_BACKWARD) {
			if (ap && ver == 0) {
				rt_append(i, F_MUST, 0, d, len);
				opt++;
			} else {
				rt_append(i, F_NOT_SUPPORT, 0, NULL, 0);
			}
		} else {
			rt_append(i, mask == F_NOT_EXIST ? F_NOT_EXIST : 0, mask == F_NOT_EXIST ? ver : 0, NULL, 0);
		}
	}
	printf("MD: HS1: runtime data %llu bytes, %d must + %d optional features answered\n", rt_pa - rt->ap, must, opt);

	/* ap_query_md_feature_v2_1 at SRAM+0x100 (after up_header at +0xf0) */
	uint64_t a = AP_CCIF + 0x100 + 0x100;
	for (uint32_t k = 0; k < 0x100; k += 4) {
		wr32pa(a + k, 0);
	}
	wr32pa(a, 0x43434349);
	wr32pa(a + 4, 0x10u << 8);              /* feature_set[1] = { mask 0, version 1 } */
	uint64_t f = a + 4 + 64;
	wr32pa(f + 0, 2);                       /* MULTI_MD_MPU_SUPPORT */
	wr32pa(f + 4, rt->md);
	wr32pa(f + 8, 0x800);
	wr32pa(f + 12, rt->md + 0x800);
	wr32pa(f + 16, 0x800);
	wr32pa(f + 20, 0x40000000u + (uint32_t)(nc_base - (nc_base & ~0x1ffffffull)));
	wr32pa(f + 24, nc_size);
	wr32pa(f + 28, c_md);
	wr32pa(f + 32, c_size);
	wr32pa(f + 36 + 48, 0x43434349);        /* tail after reserve_addr[12] */
	/* up_header: data[0] 0, data[1] packet size, channel CCCI_CONTROL_TX (1), reserved MD_INIT_CHK_ID */
	uint64_t h = AP_CCIF + 0x100 + 0xf0;
	wr32pa(h, 0);
	wr32pa(h + 4, 16 + 4 + 64 + 36 + 48 + 4);
	wr32pa(h + 8, 1);
	wr32pa(h + 12, 0x5555FFFF);
	__builtin_arm_dsb(0xf);
	/* md_ccif_send(H2D_SRAM) */
	wr32pa(AP_CCIF + 0x04, 1u << 15);
	wr32pa(AP_CCIF + 0x0c, 15);
	printf("MD: HS1 answered (TCHNUM 15), busy %08x start %08x\n", rd32pa(AP_CCIF + 4), rd32pa(AP_CCIF + 8));
	return 0;
}

/* ---- AP -> MD packets: our side of a ring queue is tx_control and the buffer after the rx part ---- */
static uint16_t tx_seq[256];
static bool hs2_seen;
static bool nr_reporting_pending = true;
static uint32_t md_handshake_generation;

/* Only the CCCI receive worker ends a physical firmware session. A QMI
 * client restart does not invalidate state acknowledged by this radio. */
static void
md_end_handshake(void)
{
	if (hs2_seen) {
		__atomic_add_fetch(&md_handshake_generation, 1, __ATOMIC_RELEASE);
		hs2_seen = false;
	}
}

static LCK_GRP_DECLARE(ring_grp, "mp_md_ring");
static LCK_MTX_DECLARE(ring_lock, &ring_grp);   /* the watch thread (FS, RPC) and the link (AT) both send */

/* ccci_ringbuf_write: [AABBAABB][len][ccci_header + payload, padded to 8][CCDDEEFF x2]; payload of any length */
static int
ring_send_frame(int q, uint32_t ch, uint32_t data0, uint32_t data1, uint32_t reserved, const void *payload, uint32_t plen)
{
	uint64_t rb = ring[q];
	if (!rb) {
		return -1;
	}
	lck_mtx_lock(&ring_lock);
	uint32_t rd = rd32pa(rb + 12), wr = rd32pa(rb + 16), len = rd32pa(rb + 20), rxlen = rd32pa(rb + 8);
	uint64_t buf = rb + 24 + rxlen;
	uint32_t pkt_len = 16 + plen, tot = (8 + pkt_len + 8 + 7) & ~7u;
	uint32_t room = rd == wr ? len - 1 : rd < wr ? len - wr - 1 + rd : rd - wr - 1;
	if (len == 0 || tot >= room) {
		lck_mtx_unlock(&ring_lock);
		printf("MD: q%d tx full or bad (r %u w %u len %u, need %u)\n", q, rd, wr, len, tot);
		return -1;
	}
	/* ccci_md_inc_tx_seq_num: per channel sequence, assert bit set (before HS2 also for RPC/FS) */
	uint32_t assert_bit = (ch == 33 || ch == 15) && hs2_seen ? 0 : 1;
	uint32_t w[4] = { data0, data1, (ch & 0xffff) | (uint32_t)(tx_seq[ch & 0xff] & 0x7fff) << 16 | assert_bit << 31,
		          reserved };
	tx_seq[ch & 0xff]++;
	uint32_t pos = wr;
#define PUT(v) do { wr32pa(buf + pos, (v)); pos = (pos + 4) % len; } while (0)
	PUT(0xAABBAABB);
	PUT(pkt_len);
	for (int i = 0; i < 4; i++) {
		PUT(w[i]);
	}
	const uint8_t *pb = payload;
	for (uint32_t i = 0; i < plen; i += 4) {
		uint32_t v = 0;
		memcpy(&v, pb + i, MIN(4u, plen - i));
		PUT(v);
	}
	if ((16 + ((plen + 3) & ~3u)) & 7) {
		PUT(0);
	}
	PUT(0xCCDDEEFF);
	PUT(0xCCDDEEFF);
#undef PUT
	__builtin_arm_dsb(0xf);
	wr32pa(rb + 16, pos);
	__builtin_arm_dsb(0xf);
	/* md_ccif_send: BUSY bit, then TCHNUM = H2D_RINGQ0 + q */
	if (rd32pa(AP_CCIF + 0x04) & (1u << q)) {
		printf("MD: q%d ccif channel busy\n", q);
	} else {
		wr32pa(AP_CCIF + 0x04, 1u << q);
		wr32pa(AP_CCIF + 0x0c, (uint32_t)q);
	}
	lck_mtx_unlock(&ring_lock);
	return 0;
}

static int
ring_send(int q, uint32_t ch, uint32_t data0, uint32_t reserved, const void *payload, uint32_t plen)
{
	return ring_send_frame(q, ch, data0, 16 + plen, reserved, payload, plen);
}

/* Stock SpeechDriverNormal answers the speech processor's modem-alive
 * indication with a 16-byte control frame. Its second word is the message
 * and its parameter. The outer CCIF ring still carries the byte length. */
static bool speech_alive_pending;
static unsigned codec_acks_pending; /* owned by boot_watch and its receive loop */
static bool speech_ready, speech_running;
static unsigned speech_on_acks, speech_off_acks;
static LCK_MTX_DECLARE(speech_lock, &md_grp);

/* Devonn SpeechDriverNormal: speech-on is payload type 25 (sph_info,
 * 128 bytes). Speech-off is a mailbox message with both parameters zero.
 * This path uses the modem's built-in voice processing, without claiming
 * that Android enhancement coefficients are present in shared memory. */
static int
voice_route_locked(bool requested)
{
    int error = 0;
    if (requested && !speech_running) {
        if (!__atomic_load_n(&speech_ready, __ATOMIC_ACQUIRE)) {
            error = EAGAIN;
        } else if (!(error = mt6855_receiver_route(true, false))) {
            struct {
                uint16_t magic, type, bytes;
                uint8_t info[128];
            } voice = { .magic = 0xa2a2, .type = 25, .bytes = 128 };
            _Static_assert(sizeof(voice) == 134, "devonn speech message size");
            /* Devonn converts between 48 kHz handset audio and 32 kHz modem PCM. */
            voice.info[2] = 2;    /* sph_sample_rate_value_to_enum(32000) */
            mt6855_speech_common_params(voice.info);
            voice.info[84] = 2;   /* devonn has two physical smart amplifiers */
            int queued = ring_send(0, 5, 0, (0x2f20u << 16) | sizeof(voice), &voice, sizeof(voice));
            if (queued == 0) {
                speech_running = true;
                printf("MD: handset speech-on queued, PCM2 at 32 kHz\n");
            } else {
                (void)mt6855_receiver_route(false, false);
                error = EAGAIN;
            }
        }
    } else if (!requested && speech_running) {
        if (ring_send_frame(0, 5, UINT32_MAX, 0x2f210000, 0, NULL, 0) == 0) {
            speech_running = false;
            printf("MD: handset speech-off queued\n");
        } else {
            error = EAGAIN;
        }
        (void)mt6855_receiver_route(false, false);
    }
    return error;
}

static int
voice_route(bool requested)
{
	lck_mtx_lock(&speech_lock);
	int error = voice_route_locked(requested);
	lck_mtx_unlock(&speech_lock);
	return error;
}

static void
speech_receive(const uint32_t h[4], const uint8_t *payload, uint32_t length)
{
	uint16_t id;
	if (!length && h[0] == UINT32_MAX) {
		id = (uint16_t)(h[1] >> 16);
	} else if (length >= 6 && h[1] == 16 + length && (h[3] & 0xffff) == length &&
	    payload[0] == 0x34 && payload[1] == 0x12) {
		id = (uint16_t)(h[3] >> 16);
	} else {
		return;
	}
	/* Motorola's isAckMessageInPairByID pairs 0x2fNN with 0xafNN. */
	if (id == 0xaf20) __atomic_add_fetch(&speech_on_acks, 1, __ATOMIC_RELEASE);
	if (id == 0xaf21) __atomic_add_fetch(&speech_off_acks, 1, __ATOMIC_RELEASE);
	if (id == 0xaf90 && mt6855_codec_indication(h, payload, length) &&
	    codec_acks_pending < UINT32_MAX)
		++codec_acks_pending;
	if (id == 0xaf75 && !length && h[0] == UINT32_MAX)
		printf("MD: modem voice bandwidth %s\n", mt6855_speech_band((uint16_t)h[1]));
	if (id == 0xafa0) {
		codec_acks_pending = 0;
        __atomic_store_n(&speech_ready, false, __ATOMIC_RELEASE);
        speech_alive_pending = true;
    }
	printf("MD: speech control %04x (%u payload bytes)\n", id, length);
}

/* ---- the kernel's RPC responder (eccci port/port_rpc.c), for what the MD asks while booting ---- */
#define RPC_RESP 0xFFFF0000u
static uint32_t rpc_count;

/* The MD sends length-prefixed, word-aligned arguments. Names can include
 * a terminator followed by unused bytes (notably the PMIC queries). */
static bool
rpc_u32_arg(const uint8_t *p, uint32_t remaining, uint32_t *value)
{
	uint32_t n;
	if (remaining < 8) {
		return false;
	}
	memcpy(&n, p, 4);
	memcpy(value, p + 4, 4);
	return n == 4;
}

static int
rpc_board_value(uint32_t op, const uint8_t *p, uint32_t bytes, uint32_t nargs, uint32_t *value)
{
	char name[64];
	uint32_t n, name_len;
	if (bytes < 4 || nargs != (op == 0x4002 ? 2u : 3u)) {
		return -2;
	}
	memcpy(&n, p, 4);
	if (n == 0 || n >= sizeof(name) || 4 + ((n + 3u) & ~3u) > bytes) {
		return -2;
	}
	memcpy(name, p + 4, n);
	name[n] = 0;
	uint32_t next = 4 + ((n + 3u) & ~3u);
	if (!rpc_u32_arg(p + next, bytes - next, &name_len) || !name_len || name_len > n) {
		return -2;
	}
	name[name_len] = 0;
	uint32_t len;
	if (op == 0x4002) {
		const uint8_t *v = fdt_prop("/soc/gpio", name, &len);
		if (!v || len < 12) {
			return -5;
		}
		*value = be32(v + 4);
		return 0;
	}
	uint32_t type;
	next += 8;
	if (!rpc_u32_arg(p + next, bytes - next, &type)) {
		return -2;
	}
	static const char *const attrs[] = {
		"interrupts", "debounce", "interrupts", "interrupts", "sockettype", "dedicated", "src_pin"
	};
	if (type >= sizeof(attrs) / sizeof(attrs[0])) {
		return -12;
	}
	if (strcmp(name, "MD1_SIM1_HOT_PLUG_EINT") && strcmp(name, "MD1_SIM2_HOT_PLUG_EINT")) {
		return -11;
	}
	char path[80];
	snprintf(path, sizeof(path), "/soc/%s", name);
	const uint8_t *v = fdt_prop(path, attrs[type], &len);
	uint32_t offset = type == 0 ? 0 : 4;
	if (!v || len < offset + 4) {
		return -11;
	}
	*value = be32(v + offset);
	if (type == 1) {
		*value /= 1000; /* DT microseconds, MD milliseconds */
	} else if (type == 2 || type == 3) {
		if (*value != 1 && *value != 2 && *value != 4 && *value != 8) {
			return -11;
		}
		*value = (*value & (type == 2 ? 5u : 3u)) != 0;
	}
	return 0;
}

/* This port boots slot B. The DRDI calibration records use offsets relative
 * to the md1drdi payload within the active stock modem container. */
extern int mtk_ufs_read_part(const char *, uint64_t, void *, uint32_t, uint64_t *);
#define MD_IMAGE_PART "md1img_b"
static uint64_t drdi_base;
static uint32_t drdi_size, drdi_sets;
static bool drdi_done;

static uint32_t
rpc_word(const uint8_t *p)
{
	uint32_t v;
	memcpy(&v, p, sizeof(v));
	return v;
}

static bool
drdi_locate(void)
{
	uint64_t capacity = 0, off = 0;
	if (mtk_ufs_read_part(MD_IMAGE_PART, 0, NULL, 0, &capacity)) {
		return false;
	}
	for (unsigned i = 0; i < 64 && off <= capacity && capacity - off >= 512; i++) {
		uint8_t hdr[80];
		if (mtk_ufs_read_part(MD_IMAGE_PART, off, hdr, sizeof(hdr), NULL) ||
		    rpc_word(hdr) != 0x58881688 || rpc_word(hdr + 48) != 0x58891689 ||
		    rpc_word(hdr + 52) != 512 || rpc_word(hdr + 72) != 0) {
			return false;
		}
		uint32_t size = rpc_word(hdr + 4), align = rpc_word(hdr + 68);
		off += 512;
		if (size > capacity - off || !align || (align & (align - 1))) {
			return false;
		}
		if (memcmp(hdr + 8, "md1drdi", sizeof("md1drdi")) == 0 && size) {
			drdi_base = off;
			drdi_size = size;
			return true;
		}
		off = (off + size + align - 1) & ~((uint64_t)align - 1);
	}
	return false;
}

static int
drdi_rpc(const uint8_t *p, uint32_t len, uint8_t resp[8])
{
	static uint8_t bounce[4096];
	const struct smem_rgn *r = rgn(SMEM_MD_DRDI);
	resp[0] = 0xff;
	if (len != 188 || !r) {
		return -1;
	}
	resp[1] = p[1];                      /* sequence */
	if (p[0] == 1) {                     /* initialise with up to 15 source ranges */
		drdi_sets = 0;
		resp[4] = 3;                 /* supported wire version */
		resp[6] = 0xff;
		if (p[4] != 3 || !p[5] || p[5] > 15 || (!drdi_size && !drdi_locate())) {
			return -1;
		}
		for (unsigned i = 0; i < p[5]; i++) {
			uint32_t off = rpc_word(p + 8 + 8 * i), size = rpc_word(p + 12 + 8 * i);
			if (off > drdi_size || size > drdi_size - off) {
				return -1;
			}
		}
		drdi_sets = p[5];
		resp[5] = drdi_done ? 0xff : 0;
		resp[6] = 0;
	} else if (p[0] == 2 && drdi_sets) { /* copy chunks into the 64 KiB exchange buffer */
		resp[4] = p[4] == 1 ? 0 : 0xff;
		for (unsigned i = 0; i < drdi_sets && !drdi_done; i++) {
			const uint8_t *entry = p + 8 + i * 12;
			uint32_t src = rpc_word(entry), dst = rpc_word(entry + 4), size = rpc_word(entry + 8);
			if (!size) {
				continue;
			}
			if (src > drdi_size || size > drdi_size - src || dst > r->size || size > r->size - dst) {
				return -1;
			}
			for (uint32_t at = 0; at < size;) {
				uint32_t n = MIN(size - at, (uint32_t)sizeof(bounce));
				if (mtk_ufs_read_part(MD_IMAGE_PART, drdi_base + src + at, bounce, n, NULL)) {
					return -1;
				}
				uint32_t k = 0;
				uint64_t addr = r->ap + dst + at;
				for (; k < n && ((addr + k) & 3); k++) {
					ml_phys_write_byte_64(addr + k, bounce[k]);
				}
				for (; k + 4 <= n; k += 4) {
					wr32pa(addr + k, rpc_word(bounce + k));
				}
				for (; k < n; k++) {
					ml_phys_write_byte_64(addr + k, bounce[k]);
				}
				at += n;
			}
		}
		__builtin_arm_dsb(0xf);
		if (p[4] == 1) {
			drdi_done = true;
		}
	} else {
		return -1;
	}
	resp[0] = 0;
	return 0;
}

static bool ccmni_map_queue(uint32_t channel, uint32_t modem_queue);

static void
rpc_handle(int q, const uint32_t *h, const uint8_t *p, uint32_t plen)
{
	static uint32_t out[256];
	uint32_t op, nparam, n = 2;

	if (plen < 8) {
		return;
	}
	memcpy(&op, p, 4);
	memcpy(&nparam, p + 4, 4);
	rpc_count++;
	printf("MD: RPC request op 0x%04x, %u params, %u bytes (buffer %u)\n", op, nparam, plen, h[3]);
	out[0] = op | RPC_RESP;
	switch (op) {
	case 0x4014: {
		uint8_t resp[8] = { 0xff };
		int rc = -1;
		if (nparam == 1 && plen == 200 && rpc_word(p + 8) == 188) {
			rc = drdi_rpc(p + 12, 188, resp);
			printf("MD: DRDI op %u seq %u sets %u result %d final %u\n",
			    p[12], p[13], drdi_sets, rc, drdi_done);
		}
		out[1] = 2;
		out[n++] = 4;
		out[n++] = (uint32_t)rc;
		out[n++] = sizeof(resp);
		memcpy(out + n, resp, sizeof(resp));
		n += sizeof(resp) / sizeof(uint32_t);
		break;
	}
	case 0x400d: { /* IPC_RPC_CCCI_LHIF_MAPPING */
		bool valid = nparam == 1 && plen == 20 && rpc_word(p + 8) == 8 &&
		    ccmni_map_queue(rpc_word(p + 12), rpc_word(p + 16));
		uint32_t status = valid ? 0 : (uint32_t)-2; /* FS_PARAM_ERROR */
		out[1] = 2;
		out[n++] = 4;
		out[n++] = status;
		out[n++] = 4;
		out[n++] = status;
		break;
	}
	case 0x4002: /* GPIO number, returned in both arguments */
	case 0x4005: { /* SIM interrupt attributes: status followed by value */
		uint32_t v = 0;
		int status = rpc_board_value(op, p + 8, plen - 8, nparam, &v);
		out[1] = 2;
		out[n++] = 4;
		out[n++] = status ? (uint32_t)status : (op == 0x4002 ? v : 0);
		out[n++] = 4;
		out[n++] = status ? (uint32_t)status : v;
		break;
	}
	case 0x5000: {                                  /* IPC_RPC_PRODUCT_OP (Motorola DRDI): LK's product_data tag */
		uint64_t pa;
		uint32_t sz;
		out[1] = 2;
		out[n++] = 4;
		out[n++] = 0;
		if (tag_find("product_data", &pa, &sz) && sz <= 512) {
			out[n++] = sz;
			for (uint32_t i = 0; i < sz; i += 4) {
				out[n++] = rd32pa(pa + i);
			}
			printf("MD: RPC product data: %u bytes from LK\n", sz);
		} else {
			out[2 + 1] = (uint32_t)-1;
			out[n++] = 4;
			out[n++] = 0;
		}
		break;
	}
	default:                                        /* FS_NO_OP (-1), as Linux answers an unknown op */
		out[1] = 1;
		out[n++] = 4;
		out[n++] = (uint32_t)-1;
		printf("MD: RPC op 0x%04x not handled: answered FS_NO_OP\n", op);
		break;
	}
	/* CCCI_RPC_TX (33) on the RPC queue (1); data[0] and reserved (the MD's RPC buffer index) kept */
	if (ring_send(q, 33, h[0], h[3], out, n * 4) == 0) {
		printf("MD: RPC reply op 0x%08x, %u bytes\n", out[0], n * 4);
	}
}

/*
 * ccci_fs (channels 14 RX / 15 TX): the file server is mt6855_ccci_fs.c (the phone's nvdata/protect1/protect2/nvcfg
 * ext4 partitions read from the UFS, writes in a memory overlay). Here only the transport, as Linux's port_char +
 * ccci_fsd do it: a request longer than one packet comes in pieces, every piece but the last with data[0] bit 31
 * (CCCI_FS_REQ_SEND_AGAIN) and each repeating [ccci_header][op]; replies go out the same way, at most CCCI_MTU (3456)
 * bytes after [header][op] per packet.
 */
int ccci_fs_request(const uint8_t *req, uint32_t len, uint8_t **reply, uint32_t *rlen);
void ccci_fs_reset(void);
void ccci_fs_link(const char *args, char *out, size_t outLen);
void ccci_fs_summary(void);
void ccci_fs_tick(void);
static void ccmni_poll(void);
static bool ccmni_busy(void);
static void ccmni_link(const char *args);
static bool parse_ip(const char *, uint32_t *);
static void mipc_link(const char *args);
static void mipc_rx(const uint8_t *p, uint32_t n);
static bool mipc_is_rx(uint32_t ch);
static int dpmaif_start(void);

#define CCCI_MTU        3456
#define FS_REQ_MAX      (256u << 10)
static uint32_t fs_count;
static uint8_t *fs_req;                 /* reassembly: [op][nblocks][blocks...] */
static uint32_t fs_req_len;
static bool fs_req_drop;
static uint64_t last_traffic;

/* ring_send, waiting up to 3 s for the MD to make room */
static int
ring_send_until(int q, uint32_t ch, uint32_t data0, uint32_t reserved, const void *payload, uint32_t plen,
    uint64_t deadline)
{
	for (int t = 0; t < 3000; t++) {
		if (deadline && mach_absolute_time() >= deadline) return -1;
		uint64_t rb = ring[q];
		if (!rb) {
			return -1;
		}
		uint32_t rd = rd32pa(rb + 12), wr = rd32pa(rb + 16), len = rd32pa(rb + 20);
		uint32_t tot = (8 + 16 + plen + 8 + 7) & ~7u;
		uint32_t room = rd == wr ? len - 1 : rd < wr ? len - wr - 1 + rd : rd - wr - 1;
		/* room, and the MD has taken the last doorbell (after 200 ms: send anyway, the MD also polls its rings) */
		if (len && tot < room && (t >= 200 || !(rd32pa(AP_CCIF + 0x04) & (1u << q)))) {
			return ring_send(q, ch, data0, reserved, payload, plen);
		}
		delay(1000);
	}
	printf("MD: q%d: no room for %u bytes in 3 s\n", q, plen);
	return -1;
}

static int
ring_send_wait(int q, uint32_t ch, uint32_t data0, uint32_t reserved, const void *payload, uint32_t plen)
{
	return ring_send_until(q, ch, data0, reserved, payload, plen, 0);
}

static void
fs_send_reply(int q, uint32_t reserved, const uint8_t *r, uint32_t rlen)
{
	static uint32_t pkt[(4 + CCCI_MTU) / 4];
	uint32_t body = rlen - 4, done = 0;         /* everything after the op */
	do {
		uint32_t n = MIN(body - done, (uint32_t)CCCI_MTU);
		bool more = done + n < body;
		memcpy(pkt, r, 4);
		memcpy((uint8_t *)pkt + 4, r + 4 + done, n);
		if (ring_send_wait(q, 15, more ? 0x80000000u : 0, reserved, pkt, 4 + n) != 0) {
			printf("MD: FS reply op 0x%08x lost at %u/%u bytes\n", *(const uint32_t *)r, done, body);
			return;
		}
		done += n;
	} while (done < body);
}

static void
fs_handle(int q, const uint32_t *h, const uint8_t *p, uint32_t plen)
{
	bool more = (h[0] & 0x80000000u) != 0;
	if (!fs_req) {
		fs_req = kalloc_data(FS_REQ_MAX, Z_WAITOK | Z_ZERO);
		if (!fs_req) {
			return;
		}
	}
	/* the first piece brings [op][nblocks][...]; continuations [op][more bytes] */
	const uint8_t *add = p;
	uint32_t n = plen;
	if (fs_req_len > 0) {
		if (plen < 4) {
			return;
		}
		add = p + 4;
		n = plen - 4;
	}
	if (fs_req_len + n > FS_REQ_MAX) {
		fs_req_drop = true;
	} else {
		memcpy(fs_req + fs_req_len, add, n);
		fs_req_len += n;
	}
	if (more) {
		return;
	}
	uint32_t len = fs_req_len;
	fs_req_len = 0;
	if (fs_req_drop) {
		fs_req_drop = false;
		printf("MD: FS request longer than %u bytes: dropped\n", FS_REQ_MAX);
		return;
	}
	uint8_t *r;
	uint32_t rlen;
	fs_count++;
	if (ccci_fs_request(fs_req, len, &r, &rlen) != 0) {
		/* unparsable: answer FS_PARAM_ERROR so the MD's synchronous client does not wait forever */
		static uint32_t e[4];
		memcpy(&e[0], fs_req, 4);
		e[0] |= 0xFFFF0000u;
		e[1] = 1;
		e[2] = 4;
		e[3] = (uint32_t)-2;
		r = (uint8_t *)e;
		rlen = sizeof(e);
	}
	fs_send_reply(q, h[3], r, rlen);
}

/*
 * AT commands: Android's ttyC0 = CCCI_UART2 (TX 12 / RX 10) on ring queue 5 (DATA_AT_CMD_Q, eccci port_cfg.c); a char
 * port, so each packet is a ccci_header + raw text. gsm0710muxd starts the 27.010 mux on it with AT+CMUX; until then it
 * is a plain AT channel. Everything the MD sends on it is logged ("MD: AT< ...", URCs included); "md at CMD" sends
 * CMD\r and returns what came back within 1 s (slow answers, e.g. AT+COPS=?, only reach the log).
 */
#define CH_AT_RX        10
#define CH_AT_TX        12
#define Q_AT            5
static char at_buf[2048];
static uint32_t at_len, at_lines;

/* Hayes result lines may span multiple CCCI packets. The call token survives
 * repeated RING indications and changes when a different call arrives. */
/* Tokens identify calls even when the modem reuses its small call IDs. */
static int call_serial, ringing_token;
static unsigned call_events;
static int call_tokens[256];
static bool call_audio_started;

/* Called only under md_event_lock by the receive thread. The worker can
 * sleep waiting for AT responses without stalling that receive thread. */
static void
call_changed(void)
{
	call_events++;
	wakeup(&call_events);
}


static int
new_call_token(void)
{
	call_serial = call_serial == INT_MAX ? 1 : call_serial + 1;
	return call_serial;
}

static int
reported_call_token(void)
{
	if (ringing_token) return ringing_token;
	for (size_t i = 0; i < sizeof(call_tokens) / sizeof(call_tokens[0]); i++) {
		if (call_tokens[i]) return call_tokens[i];
	}
	return 0;
}

static void
clear_calls(void)
{
	memset(call_tokens, 0, sizeof(call_tokens));
	ringing_token = 0;
}

/* MediaTek call progress reports identify individual calls. A bare RING or
 * NO CARRIER carries no ID. Never apply a per-call release to another ID. */
static void
call_result_line(const char *line)
{
	if (!strcmp(line, "RING") || !strncmp(line, "+CRING:", 7)) {
		call_changed();
		if (!reported_call_token()) ringing_token = new_call_token();
		return;
	}
	if (!strcmp(line, "NO CARRIER")) {
		/* This may follow an ID-bearing release while another call is
		 * still connected. Reconcile known IDs against CLCC. */
		call_changed();
		ringing_token = 0;
		return;
	}
	if (strncmp(line, "+ECPI:", 6)) return;
	const char *id_start = line + 6;
	char *end;
	long cid = strtol(id_start, &end, 10);
	if (end == id_start || *end != ',' || cid < 0 || cid > 255) return;
	const char *event_start = end + 1;
	long event = strtol(event_start, &end, 10);
	if (end == event_start || (*end && *end != ',')) return;
	/* Later fields may contain a telephone number. Log only the
	 * modem's call ID and progress code, including short-lived calls. */
	printf("MD: voice progress id=%ld event=%ld\n", cid, event);
	call_changed();
	switch (event) {
	case 0: /* Incoming setup, before or after RING. */
		if (!call_tokens[cid]) call_tokens[cid] = ringing_token ? ringing_token : new_call_token();
		ringing_token = 0;
		break;
	case 130: /* Outgoing call ID assigned. */
	case 6:   /* Connected. */
	case 131: /* Held. */
	case 132: /* Active. */
		if (!call_tokens[cid]) call_tokens[cid] = new_call_token();
		break;
	case 1:
	case 133:
	case 134:
		call_tokens[cid] = 0;
		break;
	case 129: /* All calls disconnected. */
		clear_calls();
		break;
	}
}
/* A complete CLCC query is authoritative. Ignore incomplete snapshots or
 * ones interleaved with a call event. Caller numbers stay inside the driver. */
static bool
parse_call_list(const char *reply, struct mt6855_calls *list)
{
	struct mt6855_calls parsed = {0};
	if (!strnstr(reply, "\r\nOK\r\n", strlen(reply))) return false;
	const char *line = reply;
	while ((line = strnstr(line, "\n+CLCC:", strlen(line))) != NULL) {
		line += 7;
		long value[5];
		const int maxima[] = {255, 1, 5, 9, 1};
		for (unsigned i = 0; i < 5; i++) {
			while (*line == ' ') line++;
			if (*line < '0' || *line > '9') return false;
			char *end;
			value[i] = strtol(line, &end, 10);
			if (value[i] > maxima[i]) return false;
			while (*end == ' ') end++;
			if (i < 4 && *end != ',') return false;
			line = i < 4 ? end + 1 : end;
		}
		if (*line != ',' && *line != '\r' && *line != '\n') return false;
		if (parsed.count == MT6855_MAX_CALLS) return false;
		for (unsigned i = 0; i < parsed.count; i++)
			if (parsed.calls[i].id == value[0]) return false;
		struct mt6855_call *call = &parsed.calls[parsed.count++];
		*call = (struct mt6855_call){value[0], value[1], value[2], value[3], value[4], {0}};
		if (line[0] == ',' && line[1] == '"') {
			const char *n = line + 2;
			for (unsigned k = 0; k + 1 < sizeof(call->number) && n[k] && n[k] != '"'; k++)
				if ((n[k] >= '0' && n[k] <= '9') || n[k] == '+' || n[k] == '*' || n[k] == '#') call->number[k] = n[k];
				else break;
		}
	}
	*list = parsed;
	return true;
}

/* Early media for an outgoing alerting call uses the same physical
 * speech path as a connected call. An incoming ring alone keeps it off. */
static bool
call_needs_speech(const struct mt6855_call *call)
{
	return call->mode == 0 && (call->state == 0 || (!call->direction && call->state == 3));
}

static bool
refresh_call_ids(const char *reply, unsigned events, bool *voice_active)
{
	struct mt6855_calls list;
	if (events != call_events || !parse_call_list(reply, &list)) return false;
	bool present[256] = {0};
	for (unsigned i = 0; i < list.count; i++) {
		struct mt6855_call *call = &list.calls[i];
		present[call->id] = true;
		if (call_needs_speech(call)) *voice_active = true;
	}
	for (int i = 0; i < 256; i++) {
		if (!present[i]) call_tokens[i] = 0;
		else if (!call_tokens[i]) {
			call_tokens[i] = ringing_token ? ringing_token : new_call_token();
			ringing_token = 0;
		}
	}
	ringing_token = 0;
	return true;
}

#include "mt6855_wds.h"
static struct mt6855_wds_link wds_link; /* protected by md_event_lock */
static LCK_MTX_DECLARE(wds_transaction_lock, &md_grp);
static int pdp_transport = -1;
static uint32_t pdp_ipv4;
static LCK_GRP_DECLARE(md_event_grp, "mp_md_events");
static LCK_MTX_DECLARE(md_event_lock, &md_event_grp);
static struct mt6855_wds_configuration wds_configured, wds_cleanup_pending;
static unsigned wds_cleanup_retries;
static thread_call_t wds_cleanup_call;

static bool
wds_queue_loss_locked(void)
{
	if (!wds_queue_loss(&wds_configured, &wds_cleanup_pending, wds_link.ifups)) return false;
	wds_cleanup_retries = 0;
	return true;
}

static char at_line[256];
static volatile bool at_quiet;  /* identity queries (IMEI, IMSI): replies stay out of the log */

/* Incoming SMS (+CMT: [alpha],<length> then the PDU line, CNMI mode 2,2). Kept
 * for the native WMS service; message contents never reach the log. */
#define SMS_QUEUE 8
static struct { uint16_t len; uint8_t pdu[200]; } sms_queue[SMS_QUEUE];
static unsigned sms_head, sms_count, sms_generation;
static bool sms_expect_pdu;

static void
sms_line(const char *line)
{
	if (!strncmp(line, "+CMT:", 5)) { sms_expect_pdu = true; return; }
	if (!sms_expect_pdu) return;
	sms_expect_pdu = false;
	size_t n = strlen(line);
	if (n < 4 || n % 2 || n / 2 > sizeof(sms_queue[0].pdu)) return;
	unsigned slot = (sms_head + sms_count) % SMS_QUEUE;
	if (sms_count == SMS_QUEUE) { sms_head = (sms_head + 1) % SMS_QUEUE; sms_count--; }
	for (size_t i = 0; i < n / 2; i++) {
		int hi = mt6855_sim_hex(line[2 * i]), lo = mt6855_sim_hex(line[2 * i + 1]);
		if (hi < 0 || lo < 0) return;
		sms_queue[slot].pdu[i] = (uint8_t)(hi << 4 | lo);
	}
	sms_queue[slot].len = (uint16_t)(n / 2);
	sms_count++;
	sms_generation++;
	printf("MD: incoming SMS queued (%zu bytes)\n", n / 2);
}
static size_t at_line_used;
static bool at_line_overflow;

static void
at_result_line(const char *line)
{
	lck_mtx_lock(&md_event_lock);
	bool cleanup = wds_observe_pdn(&wds_link, line) && wds_queue_loss_locked();
	if (!strncmp(line, "+EIF: ", 6)) {
		char *end;
		long transport = strtol(line + 6, &end, 10);
		if (transport >= 0 && transport <= INT_MAX && transport % 100 <= 20) {
			if (!strncmp(end, ", ifup, ", 8)) {
				long family = strtol(end + 8, &end, 10);
				if ((family == 1 || family == 3) && !strncmp(end, ", ", 2)) {
					const char *ip = end + 2;
					size_t n = 0;
					while (ip[n] == '.' || (ip[n] >= '0' && ip[n] <= '9')) { n++; }
					char parsed[16];
					if (n && n < sizeof(parsed)) {
						memcpy(parsed, ip, n);
						parsed[n] = 0;
						uint32_t addr;
						if (parse_ip(parsed, &addr) && addr) {
							wds_link.ifups++;
							if (pdp_transport >= 0)
								wds_link_lost(&wds_link);
							pdp_transport = (int)transport;
							pdp_ipv4 = addr;
						}
					}
				}
			} else if (!strncmp(end, ", ifdown", 8) && (end[8] == 0 || end[8] == ',') && pdp_transport == transport) {
				cleanup = wds_queue_loss_locked();
				wds_link_lost(&wds_link);
				pdp_transport = -1;
				pdp_ipv4 = 0;
			}
		}
	}
	call_result_line(line);
	bool sms_pdu = sms_expect_pdu;
	sms_line(line);
	lck_mtx_unlock(&md_event_lock);
	if (cleanup) thread_call_enter(wds_cleanup_call);
	if (sms_pdu) { at_lines++; return; }
	/* Profile and call indications can arrive after the quiet transaction ends. */
	if (!at_quiet && strncmp(line, "ATD", 3) && strncmp(line, "AT+EIAAPN=", 10) &&
	    strncmp(line, "+EAPNINFO:", 10) && strncmp(line, "+EIAREG:", 8) &&
	    strncmp(line, "+ECPI:", 6) && strncmp(line, "+CLIP:", 6) && strncmp(line, "+CLCC:", 6) &&
	    strncmp(line, "+CRSM:", 6) && strncmp(line, "+CNUM:", 6) && strncmp(line, "+CMT", 4) && strncmp(line, "+CMGR:", 6)) {
		printf("MD: AT< %s\n", line);
	}
	at_lines++;
}

static void
at_rx(const uint8_t *p, uint32_t n)
{
	for (uint32_t i = 0; i < n; i++) {
		char c = (char)p[i];
		if (at_len + 1 < sizeof(at_buf)) {
			at_buf[at_len++] = c;
			at_buf[at_len] = 0;
		}
		if (c == '\r' || c == '\n') {
			if (at_line_used && !at_line_overflow) {
				at_line[at_line_used] = 0;
				at_result_line(at_line);
			}
			at_line_used = 0;
			at_line_overflow = false;
		} else if (at_line_used + 1 < sizeof(at_line)) {
			at_line[at_line_used++] = c;
		} else {
			at_line_overflow = true;
		}
	}
}

static bool
at_final(void)
{
	static const char *const finals[] = { "\r\nOK\r\n", "ERROR", "NO CARRIER", "CONNECT" };
	for (unsigned i = 0; i < sizeof(finals) / sizeof(finals[0]); i++) {
		if (strnstr(at_buf, finals[i], sizeof(at_buf))) {
			return true;
		}
	}
	return false;
}

static uint64_t ia_port_deadline; /* accessed only while the AT transaction owns md_lock */

static void
at_cmd(const char *cmd)
{
	char line[512];
	if (!hs2_seen) {
		OUT("md at: the MD is not ready (no HS2 yet)\n");
		return;
	}
	size_t n = strlcpy(line, cmd, sizeof(line) - 1);
	if (n >= sizeof(line) - 1) {
		OUT("AT command too long\n");
		return;
	}
	line[n++] = '\r';
	line[n] = 0;
	at_len = 0;
	at_buf[0] = 0;
	const char *trace = cmd;
	if (!strncmp(cmd, "ATD", 3)) trace = "voice dial";
	if (!strncmp(cmd, "AT+EIAAPN=", 10)) trace = "set initial attach profile";
	printf("MD: AT> %s\n", trace);
	if (ring_send_until(Q_AT, CH_AT_TX, 0, 0, line, (uint32_t)n, ia_port_deadline) != 0) {
		OUT("md at: send failed\n");
		return;
	}
	for (int t = 0; t < 100 && !at_final(); t++) {
		if (ia_port_deadline && mach_absolute_time() >= ia_port_deadline) break;
		delay_for_interval(10, NSEC_PER_MSEC);
	}
	OUT("%s%s", at_buf, at_final() ? "" : "\n(no final result within 1 s: see the log, lines MD: AT<)\n");
}

/* The native voice channel shares the single AT command port with data setup.
 * These calls are sleepable. Do not call them on the CCCI receive thread. */
static int
voice_command_locked(const char *command, char *reply, size_t length)
{
	reply[0] = 0;
	char *saved_buf = o_buf;
	size_t saved_len = o_len, saved_pos = o_pos;
	o_buf = reply;
	o_len = length;
	o_pos = 0;
	at_cmd(command);
	o_buf = saved_buf;
	o_len = saved_len;
	o_pos = saved_pos;
	return strnstr(reply, "\r\nOK\r\n", strlen(reply)) ? 0 : EIO;
}

/* Query the radio's current SIM; none of these operations supplies a PIN
 * or changes the card. Return an error for uncertain state or multiple USIMs. */
static int
sim_status_locked(struct mt6855_sim *sim)
{
	char reply[768], command[48];
	if (!hs2_seen) return ENXIO;
	if (voice_command_locked("AT+CPIN?", reply, sizeof(reply))) {
		if (strnstr(reply, "\n+CME ERROR: 10\r", strlen(reply)) || strnstr(reply, "\n+CME ERROR: SIM not inserted\r", strlen(reply)))
			return 0;
		return EIO;
	}
	sim->present = 1;
	if (strnstr(reply, "\n+CPIN: SIM PIN\r", strlen(reply))) sim->app_state = 2;
	else if (strnstr(reply, "\n+CPIN: SIM PUK\r", strlen(reply))) sim->app_state = 3;
	else if (strnstr(reply, "\n+CPIN: READY\r", strlen(reply))) sim->app_state = 7;
	else return EAGAIN;
	unsigned length, records;
	if (voice_command_locked("AT+CRSM=192,12032,0,0,0", reply, sizeof(reply)) ||
	    !mt6855_sim_dir_size(reply, &length, &records)) return EPROTO;
	for (unsigned record = 1; record <= records; record++) {
		snprintf(command, sizeof(command), "AT+CRSM=178,12032,%u,4,%u", record, length);
		if (voice_command_locked(command, reply, sizeof(reply))) return EIO;
		if (mt6855_sim_dir_record(reply, length, sim)) return EPROTO;
	}
	if (!sim->aid_len) return ENOTSUP;
	if (sim->app_state == 7) {
		if (voice_command_locked("AT+CLCK=\"SC\",2", reply, sizeof(reply))) return EIO;
		if (strnstr(reply, "\n+CLCK: 0\r", strlen(reply))) sim->pin1_state = 3;
		else if (strnstr(reply, "\n+CLCK: 1\r", strlen(reply))) sim->pin1_state = 2;
		else return EPROTO;
	} else sim->pin1_state = sim->app_state == 2 ? 1 : 4;
	if (voice_command_locked("AT+EPINC", reply, sizeof(reply))) return EIO;
	const char *field = strnstr(reply, "\n+EPINC:", strlen(reply));
	if (!field) return EPROTO;
	field += 8;
	uint8_t retries[4];
	for (unsigned i = 0; i < 4; i++) {
		int n = mt6855_at_decimal(&field);
		if (n < 0 || (i < 3 && *field++ != ',')) return EPROTO;
		retries[i] = n;
	}
	if (*field != '\r' && *field != '\n') return EPROTO;
	sim->pin1_left = retries[0];
	sim->pin2_left = retries[1];
	sim->puk1_left = retries[2];
	sim->puk2_left = retries[3];
	return 0;
}

/* One AT command for the native QMI emulation (MT6855VoiceQMUX). The reply
 * holds the full response; quiet keeps identity replies out of the log. */
int mt6855_at_query(const char *command, char *reply, size_t length, int quiet);
int mt6855_md_ready(void);
int
mt6855_md_ready(void)
{
	return hs2_seen;
}
void mt6855_qmi_link(const char *args, char *out, size_t outLen);

unsigned mt6855_sms_generation(void);
unsigned
mt6855_sms_generation(void)
{
	lck_mtx_lock(&md_event_lock);
	unsigned g = sms_generation;
	lck_mtx_unlock(&md_event_lock);
	return g;
}

int mt6855_sms_pop(uint8_t *pdu, unsigned capacity, unsigned *length);
int
mt6855_sms_pop(uint8_t *pdu, unsigned capacity, unsigned *length)
{
	int error = EAGAIN;
	lck_mtx_lock(&md_event_lock);
	if (sms_count && sms_queue[sms_head].len <= capacity) {
		*length = sms_queue[sms_head].len;
		memcpy(pdu, sms_queue[sms_head].pdu, *length);
		memset(&sms_queue[sms_head], 0, sizeof(sms_queue[0]));
		sms_head = (sms_head + 1) % SMS_QUEUE;
		sms_count--;
		error = 0;
	}
	lck_mtx_unlock(&md_event_lock);
	return error;
}

/* AT+CMGS in PDU mode: the full PDU (SMSC prefix first), the TPDU length,
 * the '>' prompt, then the hex PDU and Ctrl-Z. The network answer can take
 * several seconds. Returns the message reference. */
int mt6855_sms_send(const uint8_t *pdu, unsigned length, int *reference);
int
mt6855_sms_send(const uint8_t *pdu, unsigned length, int *reference)
{
	if (!length || length > 200 || pdu[0] >= length) return EINVAL;
	char line[2 * 200 + 4];
	int error = 0;
	lck_mtx_lock(&md_lock);
	if (!hs2_seen) { lck_mtx_unlock(&md_lock); return ENXIO; }
	int n = snprintf(line, sizeof(line), "AT+CMGS=%u\r", length - 1 - pdu[0]);
	at_len = 0;
	at_buf[0] = 0;
	printf("MD: AT> AT+CMGS (%u bytes)\n", length);
	if (ring_send_wait(Q_AT, CH_AT_TX, 0, 0, line, (uint32_t)n) != 0) error = EIO;
	for (int t = 0; !error && t < 300 && !strnstr(at_buf, ">", sizeof(at_buf)); t++) {
		if (strnstr(at_buf, "ERROR", sizeof(at_buf))) error = EIO;
		delay_for_interval(10, NSEC_PER_MSEC);
	}
	if (!error && !strnstr(at_buf, ">", sizeof(at_buf))) error = ETIMEDOUT;
	if (!error) {
		for (unsigned i = 0; i < length; i++) snprintf(line + 2 * i, 3, "%02X", pdu[i]);
		line[2 * length] = 0x1a;
		at_len = 0;
		at_buf[0] = 0;
		if (ring_send_wait(Q_AT, CH_AT_TX, 0, 0, line, 2 * length + 1) != 0) error = EIO;
		for (int t = 0; !error && t < 6000 && !at_final(); t++) delay_for_interval(10, NSEC_PER_MSEC);
		const char *mr = strnstr(at_buf, "+CMGS:", sizeof(at_buf));
		if (!error && (!at_final() || !mr || !strnstr(at_buf, "\r\nOK\r\n", sizeof(at_buf)))) error = EIO;
		if (!error) {
			mr += 6;
			int v = mt6855_at_decimal(&mr);
			*reference = v < 0 ? 0 : v;
		}
	}
	if (error) {
		/* Leave the prompt if the modem is still waiting. */
		char esc = 0x1b;
		ring_send_wait(Q_AT, CH_AT_TX, 0, 0, &esc, 1);
	}
	lck_mtx_unlock(&md_lock);
	memset(line, 0, sizeof(line));
	printf("MD: SMS send result %d\n", error);
	return error;
}

int
mt6855_at_query(const char *command, char *reply, size_t length, int quiet)
{
	lck_mtx_lock(&md_lock);
	int error = ENXIO;
	reply[0] = 0;
	if (hs2_seen) {
		at_quiet = quiet != 0;
		error = voice_command_locked(command, reply, length);
		at_quiet = false;
	}
	lck_mtx_unlock(&md_lock);
	return error;
}

int
mt6855_sim_status(struct mt6855_sim *sim)
{
	struct mt6855_sim current = {0};
	lck_mtx_lock(&md_lock);
	int error = sim_status_locked(&current);
	lck_mtx_unlock(&md_lock);
	if (!error) *sim = current;
	return error;
}

int
mt6855_operating_mode(uint8_t *mode)
{
	char reply[sizeof(at_buf) + 80];
	lck_mtx_lock(&md_lock);
	int error = hs2_seen ? voice_command_locked("AT+CFUN?", reply, sizeof(reply)) : ENXIO;
	if (!error && !mt6855_operating_mode_reply(reply, mode)) error = EPROTO;
	lck_mtx_unlock(&md_lock);
	return error;
}

/* The RX thread delivers both HS2 and AT replies. Configure reporting from
 * the querying thread, once per modem handshake, without changing RAT selection. */
static uint8_t
nr_registration_locked(char *reply, size_t length)
{
	if (voice_command_locked("AT+C5GREG?", reply, length)) return 0;
	int mode;
	uint8_t state = mt6855_nr_registration_reply(reply, &mode);
	if (mode >= 0 && __atomic_exchange_n(&nr_reporting_pending, false, __ATOMIC_ACQ_REL) &&
	    mode < 2 && !voice_command_locked("AT+C5GREG=2", reply, length) &&
	    !voice_command_locked("AT+C5GREG?", reply, length))
		state = mt6855_nr_registration_reply(reply, NULL);
	return state;
}

int
mt6855_serving_system(struct mt6855_serving *status)
{
	char reply[sizeof(at_buf) + 80];
	struct mt6855_registration cs = {-1, -1}, eps = {-1, -1};
	struct mt6855_serving current = {0};
	lck_mtx_lock(&md_lock);
	if (!hs2_seen) { lck_mtx_unlock(&md_lock); return ENXIO; }
	if (!voice_command_locked("AT+CREG?", reply, sizeof(reply)))
		mt6855_registration_reply(reply, "+CREG:", &cs);
	if (!voice_command_locked("AT+CEREG?", reply, sizeof(reply)))
		mt6855_registration_reply(reply, "+CEREG:", &eps);
	current.nr_state = nr_registration_locked(reply, sizeof(reply));
	if (!voice_command_locked("AT+CGATT?", reply, sizeof(reply))) {
		int attached = mt6855_packet_attach_reply(reply);
		if (attached >= 0) current.ps_attach = attached ? 1 : 2;
	}
	lck_mtx_unlock(&md_lock);
	if (!mt6855_set_serving_registration(&current, &cs, &eps)) return EIO;
	*status = current;
	return 0;
}

static int
voice_inventory_locked(struct mt6855_calls *calls)
{
	char reply[sizeof(at_buf) + 80];
	if (!hs2_seen) return ENXIO;
	for (unsigned attempt = 0; attempt < 3; attempt++) {
		unsigned initial = mt6855_voice_generation();
		int error = voice_command_locked("AT+CLCC", reply, sizeof(reply));
		if (error) return error;
		if (!parse_call_list(reply, calls)) return EPROTO;
		if (initial == mt6855_voice_generation()) return 0;
	}
	return EAGAIN;
}

#include "mt6855_initial_attach.h"

static uint32_t
ia_modem_generation(void)
{
	return __atomic_load_n(&md_handshake_generation, __ATOMIC_ACQUIRE);
}

static bool
ia_voice_idle_locked(void)
{
	struct mt6855_calls calls = {};
	if (voice_inventory_locked(&calls) || calls.count) return false;
	lck_mtx_lock(&md_event_lock);
	bool idle = reported_call_token() == 0;
	lck_mtx_unlock(&md_event_lock);
	return idle;
}

static unsigned
ia_apply_locked(const char *apn, unsigned action, uint32_t epoch, uint64_t deadline)
{
	static struct mt6855_ia_state state; /* survives CommCenter reopening its pipes */
	enum mt6855_ia_result result = MT6855_IA_UNAVAILABLE;
	if (hs2_seen) {
		ia_port_deadline = deadline;
		at_quiet = true;
		result = mt6855_ia_apply(&state, apn, action, voice_command_locked, ia_voice_idle_locked,
		    ia_modem_generation, epoch, deadline);
		at_quiet = false;
		ia_port_deadline = 0;
	}
	switch (result) {
	case MT6855_IA_VERIFIED: return 0;
	case MT6855_IA_UNSUPPORTED: return 0x5e;
	case MT6855_IA_BUSY: return 0x17; /* QMI device in use */
	case MT6855_IA_CONTEXT_PENDING: return deadline ? MT6855_ATTACH_PENDING : 0x4a;
	default: return 0x4a; /* QMI information unavailable */
	}
}

unsigned mt6855_initial_attach(const char *apn, unsigned action);
unsigned
mt6855_initial_attach(const char *apn, unsigned action)
{
	lck_mtx_lock(&md_lock);
	unsigned result = ia_apply_locked(apn, action, ia_modem_generation(), 0);
	lck_mtx_unlock(&md_lock);
	return result;
}

unsigned
mt6855_initial_attach_step(const char *apn, uint32_t *epoch, uint64_t deadline, int resume)
{
	if (!resume) *epoch = ia_modem_generation();
	if (*epoch != ia_modem_generation() || mach_absolute_time() >= deadline) return 0x4a;
	if (!lck_mtx_try_lock(&md_lock)) return MT6855_ATTACH_PENDING;
	unsigned result = ia_apply_locked(apn, 2, *epoch, deadline);
	lck_mtx_unlock(&md_lock);
	return result;
}

static void
call_audio_worker(void *arg, wait_result_t why)
{
#pragma unused(arg, why)
	unsigned observed = 0;
	bool recheck = false;
	for (;;) {
		lck_mtx_lock(&md_event_lock);
		while (!recheck && observed == call_events)
			msleep(&call_events, &md_event_lock, PZERO, "mdvoice", NULL);
		if (recheck && observed == call_events) {
			/* Reconcile a missed end/hold event and retry a busy audio path. */
			struct timespec interval = {1, 0};
			msleep(&call_events, &md_event_lock, PZERO, "mdvoice", &interval);
		}
		observed = call_events;
		lck_mtx_unlock(&md_event_lock);

		struct mt6855_calls calls;
		lck_mtx_lock(&md_lock);
		int error = voice_inventory_locked(&calls);
		if (!error) {
			bool needed = false;
			for (unsigned i = 0; i < calls.count; i++)
				if (call_needs_speech(&calls.calls[i])) needed = true;
			error = voice_route(needed);
		}
		recheck = error || calls.count != 0;
		lck_mtx_unlock(&md_lock);
	}
}

/* Exercise the actual carrier speech transport with the modem idle. This
 * never dials, answers, records samples, or changes network registration. */
static int
speech_check_locked(unsigned *on, unsigned *off)
{
	struct mt6855_calls calls;
	int error = voice_inventory_locked(&calls);
	if (error || calls.count) return error ? error : EBUSY;
	lck_mtx_lock(&speech_lock);
	if (speech_running) {
		lck_mtx_unlock(&speech_lock);
		return EBUSY;
	}
	unsigned on_before = __atomic_load_n(&speech_on_acks, __ATOMIC_ACQUIRE);
	unsigned off_before = __atomic_load_n(&speech_off_acks, __ATOMIC_ACQUIRE);
	error = voice_route_locked(true);
	if (!error) {
		for (unsigned i = 0; i < 100 && __atomic_load_n(&speech_on_acks, __ATOMIC_ACQUIRE) == on_before; ++i)
			delay_for_interval(10, NSEC_PER_MSEC);
		*on = __atomic_load_n(&speech_on_acks, __ATOMIC_ACQUIRE) - on_before;
		error = voice_route_locked(false);
		if (!error) {
			for (unsigned i = 0; i < 100 && __atomic_load_n(&speech_off_acks, __ATOMIC_ACQUIRE) == off_before; ++i)
				delay_for_interval(10, NSEC_PER_MSEC);
			*off = __atomic_load_n(&speech_off_acks, __ATOMIC_ACQUIRE) - off_before;
			if (!*on || !*off) error = ETIMEDOUT;
		}
	}
	lck_mtx_unlock(&speech_lock);
	return error;
}

unsigned
mt6855_voice_generation(void)
{
	lck_mtx_lock(&md_event_lock);
	unsigned value = call_events;
	lck_mtx_unlock(&md_event_lock);
	return value;
}

int
mt6855_voice_calls(struct mt6855_calls *calls)
{
	lck_mtx_lock(&md_lock);
	int error = voice_inventory_locked(calls);
	lck_mtx_unlock(&md_lock);
	return error;
}

int
mt6855_voice_control(uint8_t id, int answer)
{
	struct mt6855_calls list;
	char reply[256];
	lck_mtx_lock(&md_lock);
	int error = voice_inventory_locked(&list);
	if (!error) {
		/* ATA and CHUP affect the whole modem. Refuse to apply either to
		 * an ambiguous call leg, or answer a call which already ended. */
		if (list.count != 1 || list.calls[0].id != id || list.calls[0].mode != 0 ||
		    (answer && (list.calls[0].direction != 1 || list.calls[0].state != 4)))
			error = ESTALE;
		else error = voice_command_locked(answer ? "ATA" : "AT+CHUP", reply, sizeof(reply));
	}
	lck_mtx_unlock(&md_lock);
	return error;
}

int
mt6855_voice_dial(const char *number, uint8_t *id)
{
	const char *digits = number + (number[0] == '+');
	size_t count = strlen(digits);
	if (!count || count > 15) return EINVAL;
	for (size_t i = 0; i < count; i++)
		if (digits[i] < '0' || digits[i] > '9') return EINVAL;
	char command[24], reply[256];
	struct mt6855_calls list;
	snprintf(command, sizeof(command), "ATD%s;", number);
	lck_mtx_lock(&md_lock);
	int error = voice_inventory_locked(&list);
	if (!error && list.count) error = EBUSY;
	if (!error) {
		error = voice_command_locked(command, reply, sizeof(reply));
		if (!error) {
			/* Resolve the call ID from the modem. Never resend ATD
			 * when its acknowledgement races the outgoing assignment. */
			error = EAGAIN;
			for (unsigned i = 0; i < 6; i++) {
				if (!voice_inventory_locked(&list) && list.count == 1 &&
				    list.calls[0].direction == 0 && list.calls[0].mode == 0) {
					*id = list.calls[0].id;
					error = 0;
					break;
				}
				delay_for_interval(50, NSEC_PER_MSEC);
			}
		}
	}
	lck_mtx_unlock(&md_lock);
	return error;
}

/* MD exception: the printable strings of the debug areas (assert file/line, fatal error text) */
static void
ee_strings(void)
{
	static const uint32_t ids[] = { SMEM_RAW_MDCCCI_DBG, 13 /* MDSS_DBG */ };
	for (unsigned k = 0; k < 2; k++) {
		const struct smem_rgn *r = rgn(ids[k]);
		if (!r) {
			continue;
		}
		char run[96];
		size_t n = 0;
		int lines = 0;
		for (uint32_t i = 0; i < r->size && lines < 40; i++) {
			uint32_t w = rd32pa(r->ap + (i & ~3u));
			uint8_t c = (uint8_t)(w >> (8 * (i & 3)));
			if (c >= 0x20 && c < 0x7f && n + 1 < sizeof(run)) {
				run[n++] = (char)c;
				continue;
			}
			if (n >= 6) {
				run[n] = 0;
				printf("MD: EE smem%u +%04x: %s\n", ids[k], i - (uint32_t)n, run);
				lines++;
			}
			n = 0;
		}
	}
}

/* ---- MD -> AP packets on the ring queues ---- */
static uint32_t pkts, fs_pkts, other_shown;

static void
rb_read(uint64_t buf, uint32_t len, uint32_t pos, uint8_t *out, uint32_t n)
{
	for (uint32_t i = 0; i < n; i++) {
		uint32_t p = (pos + i) % len;
		uint32_t w = rd32pa(buf + (p & ~3u));
		out[i] = (uint8_t)(w >> (8 * (p & 3)));
	}
}

static void
rings_poll(void)
{
	for (int q = 0; q < QNUM; q++) {
		if (!ring[q]) {
			continue;
		}
		uint64_t rb = ring[q];
		for (int n = 0; n < 32; n++) {
			uint32_t rd = rd32pa(rb), wr = rd32pa(rb + 4), len = rd32pa(rb + 8);
			if (len == 0 || rd == wr || rd >= len || wr >= len) {
				break;
			}
			int32_t avail = (int32_t)wr - (int32_t)rd;
			if (avail < 0) {
				avail += (int32_t)len;
			}
			uint64_t buf = rb + 24;
			uint32_t hdr[2];
			rb_read(buf, len, rd, (uint8_t *)hdr, 8);
			if (hdr[0] != 0xAABBAABB || hdr[1] < 16 || hdr[1] > len) {
				printf("MD: q%d bad packet header %08x %08x (r %u w %u)\n", q, hdr[0], hdr[1], rd, wr);
				wr32pa(rb, wr);
				break;
			}
			uint32_t plen = hdr[1], tot = (8 + plen + 8 + 7) & ~7u;
			if ((int32_t)tot > avail) {
				break;
			}
			static uint8_t pkt[4096];
			uint32_t got = plen < sizeof(pkt) ? plen : sizeof(pkt);
			uint32_t show = got < 64 ? got : 64;
			rb_read(buf, len, (rd + 8) % len, pkt, got);
			uint32_t h[4];
			memcpy(h, pkt, 16);
			uint32_t ch = h[2] & 0xffff;
			pkts++;
			if (ch == 0 && h[1] == 0 && h[3] != 0x5555FFFF) {
				if (!hs2_seen) __atomic_store_n(&nr_reporting_pending, true, __ATOMIC_RELEASE);
				hs2_seen = true;
				printf("MD: HS2 (q%d): %08x %08x %08x %08x len %u: MD ready\n", q, h[0], h[1], h[2], h[3], plen);
			} else if (ch == 4 || ch == 14 || ch == CH_AT_RX || mipc_is_rx(ch)) {
				fs_pkts += ch == 14;    /* the FS server and the AT port log their own lines */
			} else if (ch == 32 || other_shown++ < 200) {
				printf("MD: q%d ch %u seq %u len %u: %08x %08x %08x %08x |", q, ch, (h[2] >> 16) & 0x7fff, plen,
				    h[0], h[1], h[2], h[3]);
				for (uint32_t i = 16; i < show; i++) {
					printf(" %02x", pkt[i]);
				}
				printf(" |");
				for (uint32_t i = 16; i < show; i++) {
					printf("%c", pkt[i] >= 0x20 && pkt[i] < 0x7f ? pkt[i] : '.');
				}
				printf("\n");
			}
			last_traffic = mach_absolute_time();
			wr32pa(rb, (rd + tot) % len);   /* ccci_ringbuf_move_rpointer */
			if (ch == 4 && q == 0 && got == plen) {
				speech_receive(h, pkt + 16, plen - 16);
			} else if (ch == 32 && got == plen) {
				rpc_handle(q, h, pkt + 16, plen - 16);
			} else if (ch == 14 && got == plen) {
				fs_handle(q, h, pkt + 16, plen - 16);
			} else if (ch == CH_AT_RX) {
				at_rx(pkt + 16, got - 16);
			} else if (mipc_is_rx(ch)) {
				mipc_rx(pkt + 16, got - 16);
			}
		}
	}
}

void mt6855_md_power_status(bool *powered, bool *reset);
extern void mt6855_native_reset_edge(bool reset);

static void
boot_watch(__unused void *arg, __unused wait_result_t w)
{
	uint32_t last_rch = 0xffffffff, last_spm = 0, last_s0 = 0, last_s1 = 0;
	bool dumped = false, answered = false;
	bool have_reset_sample = false, last_reset = false, was_ready = false;
	uint64_t r[4];

	/*
	 * HS1 -> answer -> ring traffic (HS2, the FS server's NVRAM init: thousands of synchronous requests, then the
	 * ports). Polled: every 1 ms while packets came in the last 500 ms (or data flows), else every 20 ms; the status
	 * line only when something other than the ring doorbells changes. Ends after 30 s without HS1; otherwise it runs
	 * as long as the MD does (it also saves the FS overlay and polls DPMAIF).
	 */
	uint64_t t0 = mach_absolute_time(), now, ms = 0, quiet_ns, last_sum = 0;
	last_traffic = t0;
	for (;;) {
		now = mach_absolute_time();
		absolutetime_to_nanoseconds(now - t0, &ms);
		ms /= NSEC_PER_MSEC;
		absolutetime_to_nanoseconds(now - last_traffic, &quiet_ns);
		if (!answered && ms > 30000) {
			break;          /* no HS1: nothing to serve */
		}
		ccci_fs_tick();
		if (speech_alive_pending && hs2_seen &&
		    ring_send_frame(0, 5, UINT32_MAX, 0x2fa00000, 0, NULL, 0) == 0) {
			speech_alive_pending = false;
			__atomic_store_n(&speech_ready, true, __ATOMIC_RELEASE);
			printf("MD: acknowledged speech processor startup\n");
		}
		if (codec_acks_pending && hs2_seen &&
		    ring_send_frame(0, 5, UINT32_MAX, 0x2f900000, 0, NULL, 0) == 0) {
			--codec_acks_pending;
			printf("MD: acknowledged network codec indication\n");
		}
		ccmni_poll();
		if (answered && ms - last_sum >= 15000 && fs_count) {
			last_sum = ms;
			ccci_fs_summary();
		}
		uint32_t rch = rd32pa(AP_CCIF + 0x10), spm = rd32pa(SPM_BASE + 0xe00);
		sip_ccci(6, 4, r);
		uint32_t rch_log = answered ? rch & ~0x7fffu : rch;
		if (rch_log != last_rch || spm != last_spm || (uint32_t)r[1] != last_s0 || (uint32_t)r[2] != last_s1) {
			printf("MD: t=%llu ms rchnum %08x spm_e00 %08x boot_ret %llx status0 %08x status1 %08x\n", ms, rch, spm,
			    r[0], (uint32_t)r[1], (uint32_t)r[2]);
			last_rch = rch_log;
			last_spm = spm;
			last_s0 = (uint32_t)r[1];
			last_s1 = (uint32_t)r[2];
		}
		if ((rch & (1u << 15)) && !dumped) {
			ccif_sram_log("handshake 1 (D2H_SRAM)");
			dumped = true;
			if (md_mode >= 2 && nrgns) {
				wr32pa(AP_CCIF + 0x14, 1u << 15);       /* ACK */
				answered = hs1_reply() == 0;
			}
		}
		if (answered) {
			uint32_t data = rch & 0x7fff & ~(1u << 15);
			if (data) {
				wr32pa(AP_CCIF + 0x14, data);
			}
			if (rch & 0xffff0000u) {
				printf("MD: exception/notify channels %08x\n", rch & 0xffff0000u);
				if (rch & (1u << 16)) {
					md_end_handshake();
					lck_mtx_lock(&md_event_lock);
					call_events++;
					clear_calls();
					lck_mtx_unlock(&md_event_lock);
					ee_strings();
				}
				wr32pa(AP_CCIF + 0x14, rch & 0xffff0000u);
			}
			rings_poll();
		}
		/* Only the CCCI receive worker owns HS2. A physical reset or
		 * loss of power invalidates any earlier firmware handshake.
		 * The stock reset getter reads SPM too; do not signal hardware
		 * reset for a protocol exception while RST_B is still released. */
		bool powered, reset;
		mt6855_md_power_status(&powered, &reset);
		if (!powered || reset) md_end_handshake();
		bool ready = powered && !reset && hs2_seen;
		bool asserted = have_reset_sample && reset && !last_reset;
		bool alive = ready && !was_ready;
		if (was_ready && !ready) {
			lck_mtx_lock(&md_event_lock);
			bool cleanup = wds_queue_loss_locked();
			wds_link_lost(&wds_link);
			pdp_ipv4 = 0;
			pdp_transport = -1;
			lck_mtx_unlock(&md_event_lock);
			if (cleanup) thread_call_enter(wds_cleanup_call);
		}
		last_reset = reset;
		have_reset_sample = true;
		was_ready = ready;
		if (asserted || alive) mt6855_native_reset_edge(asserted);

		delay_for_interval(quiet_ns < 500 * NSEC_PER_MSEC || ccmni_busy() ? 1 : 20, NSEC_PER_MSEC);
	}
	ccif_sram_log("no HS1 in 30 s");
	ccci_fs_summary();
	printf("MD: %u packets, %u RPC, %u on ccci_fs (%u answered), HS2 %s\n", pkts, rpc_count, fs_pkts, fs_count,
	    hs2_seen ? "seen" : "not seen");
	thread_terminate(current_thread());
}

/*
 * The MD1 MTCMOS off/on cycle Linux does around the boot (md_start_platform -> md_cd_power_off at probe, then
 * md_cd_power_on): drivers/soc/mediatek/mtk-scpsys.c scpsys_md_power_off/on with mtk-scpsys-mt6855.c's "md" domain:
 * ctl 0xE00 (bit 0 RST_B, 2 PWR_ON), status 0xF34 bit 0, ext buck iso 0xF2C bits 0-1, bus protection in infracfg_ao
 * (0x10001000): INFRASYS1 set/clr/en/sta 0xC54/0xC58/0xC50/0xC5C bit 9, EMISYS0 0xC64/0xC68/0xC60/0xC6C bits 16-17
 * (clear acks ignored). Plus md_cd_power_off's SMC MD_FLIGHT_MODE_SET(1) and topclkgen_off (CLK_MODE bits 8-9 set).
 */
#define INFRA_AO        0x10001000ull
void
mt6855_md_power_status(bool *powered, bool *reset)
{
	*powered = (rd32pa(SPM_BASE + 0xf34) & 1) != 0;
	*reset = (rd32pa(SPM_BASE + 0xe00) & 1) == 0;
}

static bool
poll_bits(uint64_t pa, uint32_t mask, uint32_t want, uint32_t us)
{
	for (uint32_t t = 0; t <= us; t += 10) {
		if ((rd32pa(pa) & mask) == want) {
			return true;
		}
		delay(10);
	}
	return false;
}

static bool
md_mtcmos_cycle(void)
{
	uint64_t r[4];
	uint32_t ctl;

	/* off: bus protection on, PWR_ON off, wait status 0, iso up, RST_B low */
	ml_phys_write_word_64(INFRA_AO + 0xc54, 1u << 9);
	bool p1 = poll_bits(INFRA_AO + 0xc5c, 1u << 9, 1u << 9, 1000);
	ml_phys_write_word_64(INFRA_AO + 0xc64, 3u << 16);
	bool p2 = poll_bits(INFRA_AO + 0xc6c, 3u << 16, 3u << 16, 1000);
	OUT("off: bus protect infrasys1 %s (sta %08x), emisys0 %s (sta %08x)\n", p1 ? "ok" : "TIMEOUT",
	    rd32pa(INFRA_AO + 0xc5c), p2 ? "ok" : "TIMEOUT", rd32pa(INFRA_AO + 0xc6c));
	if (!p1 || !p2) {
		ml_phys_write_word_64(INFRA_AO + 0xc68, 3u << 16);
		ml_phys_write_word_64(INFRA_AO + 0xc58, 1u << 9);
		OUT("off: bus protection did not ack: released again, MD left on\n");
		return false;
	}
	ctl = rd32pa(SPM_BASE + 0xe00) & ~(1u << 2);
	ml_phys_write_word_64(SPM_BASE + 0xe00, ctl);
	bool off = poll_bits(SPM_BASE + 0xf34, 1, 0, 1000);
	ml_phys_write_word_64(SPM_BASE + 0xf2c, rd32pa(SPM_BASE + 0xf2c) | 3);
	ctl &= ~1u;
	ml_phys_write_word_64(SPM_BASE + 0xe00, ctl);
	sip_ccci(7, 1, r);
	ml_phys_write_word_64(TOPCKGEN, rd32pa(TOPCKGEN) | 0x300);
	OUT("off: %s, e00 %08x f34 %08x f2c %08x, flight mode on %llx, clk_mode %08x\n", off ? "ok" : "STATUS STILL ON",
	    rd32pa(SPM_BASE + 0xe00), rd32pa(SPM_BASE + 0xf34), rd32pa(SPM_BASE + 0xf2c), r[0], rd32pa(TOPCKGEN));
	delay(10000);
	/* on (after md_boot's topclkgen/srclken/flight-mode steps): iso down, RST_B, PWR_ON, status, bus protection off */
	return true;
}

static bool
md_mtcmos_on(void)
{
	ml_phys_write_word_64(SPM_BASE + 0xf2c, rd32pa(SPM_BASE + 0xf2c) & ~3u);
	uint32_t ctl = rd32pa(SPM_BASE + 0xe00) | 1u;
	ml_phys_write_word_64(SPM_BASE + 0xe00, ctl);
	ctl |= 1u << 2;
	ml_phys_write_word_64(SPM_BASE + 0xe00, ctl);
	bool on = poll_bits(SPM_BASE + 0xf34, 1, 1, 1000);
	ml_phys_write_word_64(INFRA_AO + 0xc68, 3u << 16);
	ml_phys_write_word_64(INFRA_AO + 0xc58, 1u << 9);
	bool p = poll_bits(INFRA_AO + 0xc5c, 1u << 9, 0, 1000);
	OUT("on: %s, e00 %08x f34 %08x f2c %08x, bus sta %08x %08x%s\n", on ? "ok" : "NO STATUS", rd32pa(SPM_BASE + 0xe00),
	    rd32pa(SPM_BASE + 0xf34), rd32pa(SPM_BASE + 0xf2c), rd32pa(INFRA_AO + 0xc5c), rd32pa(INFRA_AO + 0xc6c),
	    p ? "" : " (infrasys1 still protected)");
	return on;
}

static void md_boot(bool cycle, bool data);
static void
md_boot_thread(void *arg, __unused wait_result_t w)
{
	static char buf[1024];
	lck_mtx_lock(&md_lock);
	o_buf = buf;
	o_len = sizeof(buf);
	o_pos = 0;
	buf[0] = 0;
	md_boot(((uintptr_t)arg & 1) != 0, ((uintptr_t)arg & 2) != 0);
	lck_mtx_unlock(&md_lock);
	printf("MD: boot: %s", buf);
	thread_terminate(current_thread());
}

static void
prep_thread(__unused void *arg, __unused wait_result_t w)
{
	printf("MD: prep: %s\n", step_b_prepare() ? "ok" : "FAILED");
	thread_terminate(current_thread());
}

static void
md_boot(bool cycle, bool data)
{
	uint64_t r[4];
	uint32_t v;

	if (md_mode < 2) {
		OUT("md boot: needs mp_md=2\n");
		return;
	}
	if (md_booted) {
		OUT("md boot: already done this boot\n");
		return;
	}
	sip_ccci(6, 3, r);
	if (r[0] != 0) {
		OUT("md boot: MD_CHECK_DONE %llx: LK's BROM check did not pass, not starting\n", r[0]);
		return;
	}
	md_booted = true;
	OUT("md boot: spm e00 %08x f34 %08x f2c %08x, bus prot sta %08x %08x before\n", rd32pa(SPM_BASE + 0xe00),
	    rd32pa(SPM_BASE + 0xf34), rd32pa(SPM_BASE + 0xf2c), rd32pa(INFRA_AO + 0xc5c), rd32pa(INFRA_AO + 0xc6c));
	if (cycle && !md_mtcmos_cycle()) {
		return;
	}
	sip_ccci(7, 0, r);
	OUT("flight mode off (SMC 7,0): %llx %llx %llx %llx\n", r[0], r[1], r[2], r[3]);
	v = rd32pa(TOPCKGEN);
	if (v & 0x300) {
		ml_phys_write_word_64(TOPCKGEN, v & ~0x300u);
	}
	OUT("topckgen+0 %08x -> %08x\n", v, rd32pa(TOPCKGEN));
	ml_phys_write_word_64(SPM_BASE, 0x0B160001);
	v = rd32pa(SPM_BASE + 8);
	ml_phys_write_word_64(SPM_BASE + 8, v | 0x4000);
	OUT("spm+8 %08x -> %08x\n", v, rd32pa(SPM_BASE + 8));
	if (cycle && !md_mtcmos_on()) {
		OUT("md boot: MTCMOS did not come back: stopping before let_md_go\n");
		return;
	}
	if (cycle && md_mode >= 2 && !step_b_prepare()) {
		OUT("md boot: step B preparation failed (no LK layout): HS1 will not be answered\n");
	}
	ccci_fs_reset();
	if (data) {
		/* The factory FSM starts the packet queues before releasing the modem CPU. */
		OUT("dpmaif: %s\n", dpmaif_start() == 0 ? "started" : "start FAILED (see MD: DPMAIF lines)");
	}
	sip_ccci(6, 0, r);
	OUT("let md go (SMC 6,0): ret %llx boot_status_0 %llx boot_status_1 %llx boot_slave %llx\n", r[0], r[1], r[2], r[3]);
	thread_t t;
	if (kernel_thread_start(boot_watch, NULL, &t) == KERN_SUCCESS) {
		thread_deallocate(t);
		if (!call_audio_started && kernel_thread_start(call_audio_worker, NULL, &t) == KERN_SUCCESS) {
			thread_deallocate(t);
			__atomic_store_n(&call_audio_started, true, __ATOMIC_RELEASE);
		}
		OUT("watching 120 s (log lines MD:)%s\n", nrgns ? ", answering HS1" : "");
	}
}

static void
status(void)
{
	int e = fdt_load();
	if (e) {
		OUT("md: LK's tree: %s (%d)\n", e == ENOENT ? "the shim left no address (old shim?)" : "unusable", e);
		return;
	}
	OUT("md: LK's tree at pa 0x%llx, %u bytes\n", fdt_pa, fdt_size);
	(void)fdt_walk(chosen_fn, NULL);
	struct lk_info li;
	if (lk_info_get(&li)) {
		OUT("lk_info: base 0x%llx size 0x%x err %d version %d tags %d ld_flag 0x%x (md tags: the list)\n", li.base,
		    li.size, li.err, li.version, li.tag_num, li.ld_flag);
	} else {
		OUT("lk_info: no /soc/mddriver ccci,modem_info_v2\n");
	}
	hw_status();
}

static void
md_mode_init(void)
{
	if (!md_mode_read) {
		md_mode = 0;
		(void)PE_parse_boot_argn("mp_md", &md_mode, sizeof(md_mode));
		md_mode_read = true;
	}
}

int mt6855_md_request_power(bool on, bool cycle);
int
mt6855_md_request_power(bool on, bool cycle)
{
	char diagnostic[512];
	bool powered, reset;
	int error = 0;
	lck_mtx_lock(&md_lock);
	md_mode_init();
	mt6855_md_power_status(&powered, &reset);
	if (md_mode < 2) error = ENXIO;
	else if (!on) error = powered ? EBUSY : 0;
	else if (cycle && md_booted) error = EBUSY;
	else if (!md_booted) {
		char *saved_buf = o_buf;
		size_t saved_len = o_len, saved_pos = o_pos;
		o_buf = diagnostic;
		o_len = sizeof(diagnostic);
		o_pos = 0;
		/* Same board bring-up as the network service, including the
		 * Motorola boot ROM result and the pre-release DMA setup. */
		md_boot(true, true);
		o_buf = saved_buf;
		o_len = saved_len;
		o_pos = saved_pos;
		mt6855_md_power_status(&powered, &reset);
		if (!md_booted || !powered || reset) error = EIO;
	} else if ((!powered || reset) && !hs2_seen) error = EIO;
	lck_mtx_unlock(&md_lock);
	printf("MT6855 baseband: requested %s, hardware power=%u reset=%u, result %d\n",
	    cycle ? "cycle" : on ? "on" : "off", powered, reset, error);
	return error;
}

void
mt6855_md_link(const char *args, char *out, size_t outLen)
{
	while (*args == ' ') {
		args++;
	}
	if (!strncmp(args, "qmi", 3) && (args[3] == 0 || args[3] == ' ')) {
		mt6855_qmi_link(args + 3, out, outLen);
		return;
	}
	if (!strcmp(args, "radio-mode-check")) {
		unsigned queried, reported;
		int err = mt6855_qmux_mode_check(&queried, &reported);
		if (err) snprintf(out, outLen, "QMI operating mode unavailable: %d\n", err);
		else snprintf(out, outLen, "QMI physical radio mode=%u indication=%u (0 online, 1 low power)\n",
		    queried, reported);
		return;
	}
	bool simEvent = !strcmp(args, "sim-event-check");
	if (simEvent || !strcmp(args, "sim-channel-check")) {
		unsigned present = 0, app = 0;
		int err = mt6855_qmux_sim_check(simEvent, &present, &app);
		if (err) snprintf(out, outLen, "QMI SIM %s unavailable: %d\n", simEvent ? "indication" : "status", err);
		else snprintf(out, outLen, "QMI physical SIM%s present=%u USIM state=%u\n",
		    simEvent ? " indication" : "", present, app);
		return;
	}
	if (!strcmp(args, "serving-channel-check")) {
		struct mt6855_serving serving;
		int err = mt6855_qmux_serving_check(&serving);
		if (err) snprintf(out, outLen, "QMI network registration unavailable: %d\n", err);
		else snprintf(out, outLen, "QMI network registration=%u CS=%u PS=%u network=%u radio=%u roaming=%s\n",
		    serving.registration, serving.cs_attach, serving.ps_attach, serving.network, serving.radio,
		    serving.serving_state == 1 ? "off" : serving.serving_state == 5 ? "on" : "unknown");
		return;
	}
	if (!strcmp(args, "voice-channel-check")) {
		unsigned count = 0;
		int err = mt6855_qmux_voice_check(&count);
		if (err) snprintf(out, outLen, "QMI voice inventory unavailable: %d\n", err);
		else snprintf(out, outLen, "QMI voice inventory from physical modem: %u calls\n", count);
		return;
	}
	if (!strcmp(args, "receiver-activity")) {
		unsigned high[3], changes[3], calibrated;
		int err = mt6855_receiver_activity(high, changes, &calibrated);
		if (err) snprintf(out, outLen, "Receiver activity unavailable: %d\n", err);
		else snprintf(out, outLen, "Receiver I2S BCK/LRCK/DATA high %u/%u/%u changes %u/%u/%u calibrated=%u\n",
		    high[0], high[1], high[2], changes[0], changes[1], changes[2], calibrated);
		return;
	}
	lck_mtx_lock(&md_lock);
	o_buf = out;
	o_len = outLen;
	o_pos = 0;
	out[0] = 0;
	md_mode_init();
	if (md_mode == 0) {
		OUT("md: off (boot-arg mp_md=1 for the read-only modem status)\n");
	} else if (md_mode >= 2 && !strcmp(args, "speech-check")) {
		unsigned on = 0, off = 0;
		int error = speech_check_locked(&on, &off);
		OUT("Modem speech acknowledgements: on %u, off %u, result %d\n", on, off, error);
	} else if (md_mode >= 2 && (!strcmp(args, "receiver-test") || !strcmp(args, "mic-calibrate") || !strcmp(args, "mic-test"))) {
        lck_mtx_lock(&md_event_lock);
        bool in_call = reported_call_token() != 0;
        lck_mtx_unlock(&md_event_lock);
        int rc = EBUSY;
        if (!in_call) {
            if (!strcmp(args, "mic-test")) rc = mt6855_mic_test();
            else if (!strcmp(args, "mic-calibrate")) rc = mt6855_mic_calibrate();
            else rc = mt6855_receiver_route(true, true);
        }
        OUT("%s: %d\n", args, rc);
    } else if (strncmp(args, "boot", 4) == 0 || strncmp(args, "prep", 4) == 0) {
		/* in a thread: the work sleeps and logs as it goes (the reply only says it started) */
		thread_t t;
		bool prep = args[0] == 'p';
		if (md_mode < 2) {
			OUT("md: needs mp_md=2\n");
		} else if (kernel_thread_start(prep ? prep_thread : md_boot_thread,
		    (void *)(uintptr_t)((!prep && strnstr(args, "cycle", 128) ? 1 : 0) | (!prep && strnstr(args, "data", 128) ? 2 : 0)),
		    &t) == KERN_SUCCESS) {
			thread_deallocate(t);
			OUT("md: %s started (log lines MD:)\n", prep ? "prep" : "boot");
		}
	} else if (strncmp(args, "at ", 3) == 0) {
		at_cmd(args + 3);
	} else if (strncmp(args, "mipc", 4) == 0 && (args[4] == 0 || args[4] == ' ')) {
		mipc_link(args + 4);
	} else if (strncmp(args, "data", 4) == 0 && (args[4] == 0 || args[4] == ' ')) {
		ccmni_link(args + 4);
	} else if (strncmp(args, "fs", 2) == 0 && (args[2] == 0 || args[2] == ' ')) {
		ccci_fs_link(args + 2, out, outLen);
		o_pos = strlen(out);
	} else if (strncmp(args, "ccif", 4) == 0) {
		ccif_status();
	} else if (strncmp(args, "smc", 3) == 0) {
		smc_status();
	} else if (strncmp(args, "tags", 4) == 0) {
		struct lk_info li;
		if (fdt_load() == 0 && lk_info_get(&li)) {
			tags_walk(&li, NULL);
		} else {
			OUT("md: no lk_info\n");
		}
	} else if (strncmp(args, "tag ", 4) == 0) {
		struct lk_info li;
		if (fdt_load() == 0 && lk_info_get(&li)) {
			tags_walk(&li, args + 4);
		} else {
			OUT("md: no lk_info\n");
		}
	} else if (strncmp(args, "dt ", 3) == 0) {
		struct path_ctx pc = { args + 3, 0 };
		if (fdt_load() == 0) {
			(void)fdt_walk(path_fn, &pc);
		}
		OUT("md: %d properties at %s\n", pc.n, args + 3);
	} else {
		status();
	}
	/* the link reply holds 4 KiB; the log keeps all of it */
	for (char *l = out; *l;) {
		char *nl = strchr(l, '\n');
		size_t n = nl ? (size_t)(nl - l) : strlen(l);
		printf("MD: %.*s\n", (int)n, l);
		l += n + (nl ? 1 : 0);
	}
	lck_mtx_unlock(&md_lock);
}

/* Root service for the port. A token prevents a late UI action from
 * answering or releasing a different call. All radio commands stay here. */
static int
md_service SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
	char cmd[128] = {0}, result[1024] = {0};
	if (req->newlen >= sizeof(cmd)) {
		return EINVAL;
	}
	int err = req->newlen ? SYSCTL_IN(req, cmd, req->newlen) : 0;
	if (err) {
		return err;
	}
	md_mode_init();
	if (md_mode < 2) {
		return ENXIO;
	}
	/* mp_mcell=0: the MappleCellular service steps aside (CommCenter owns pdp_ip0 through WDS). */
	static int mcell = -1;
	if (mcell < 0) {
		mcell = 1;
		PE_parse_boot_argn("mp_mcell", &mcell, sizeof(mcell));
	}
	if (!mcell) {
		return ENXIO;
	}
	if (!strcmp(cmd, "start")) {
		if (!md_booted) {
			mt6855_md_link("boot cycle data", result, sizeof(result));
		}
	} else if (cmd[0] == 0 || !strcmp(cmd, "state")) {
		lck_mtx_lock(&md_event_lock);
		uint8_t *ip = (uint8_t *)&pdp_ipv4;
		int call = reported_call_token();
		snprintf(result, sizeof(result), "%d %d %d %u.%u.%u.%u", hs2_seen, call,
		    pdp_transport, ip[0], ip[1], ip[2], ip[3]);
		lck_mtx_unlock(&md_event_lock);
		if (!call && !__atomic_load_n(&call_audio_started, __ATOMIC_ACQUIRE)) (void)voice_route(false);
	} else {
		const char *at = NULL;
		char command[256];
		if (!strcmp(cmd, "call-events")) { at = "AT+ECPI=4294967295"; }
		if (!strcmp(cmd, "call-inventory")) { at = "AT+CLCC"; }
		if (!strcmp(cmd, "profile")) { at = "AT+CGDCONT?"; }
		if (!strcmp(cmd, "registered")) { at = "AT+CEREG?"; }
		if (!strcmp(cmd, "packet-registered")) { at = "AT+EGREG?"; }
		if (!strcmp(cmd, "ps-registered")) { at = "AT+CGREG?"; }
		if (!strcmp(cmd, "network-code")) { at = "AT+COPS=3,2;+COPS?;+COPS=3,0"; }
		if (!strcmp(cmd, "events")) { at = "AT+EIFCONFIG=1"; }
		if (!strcmp(cmd, "activate")) { at = "AT+CGACT=1,1"; }
		if (!strcmp(cmd, "dns")) { at = "AT+CGCONTRDP=1"; }
		if (!strcmp(cmd, "active-contexts")) { at = "AT+CGACT?"; }
		if (!strncmp(cmd, "bearer-ip ", 10) || !strncmp(cmd, "bearer-dns ", 11) ||
		    !strncmp(cmd, "bearer-confirm ", 15)) {
			const char *arg = strchr(cmd, ' ') + 1;
			char *end;
			long cid = strtol(arg, &end, 10);
			if (*arg < '0' || *arg > '9' || *end || cid < 0 || cid > 255) { return EINVAL; }
			if (!strncmp(cmd, "bearer-ip ", 10)) {
				snprintf(command, sizeof(command), "AT+CGPADDR=%ld", cid);
			} else if (!strncmp(cmd, "bearer-dns ", 11)) {
				snprintf(command, sizeof(command), "AT+CGCONTRDP=%ld", cid);
			} else {
				snprintf(command, sizeof(command), "AT+EPDN=%ld,\"ifst\",1", cid);
			}
			at = command;
		}
		if (!strncmp(cmd, "context ", 8) || !strncmp(cmd, "attach-context ", 15) ||
		    !strncmp(cmd, "default-apn ", 12)) {
			const char *apn = strchr(cmd, ' ') + 1;
			if (!*apn) { return EINVAL; }
			for (const char *c = apn; *c; c++) {
				if (!strchr("0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ.-", *c)) { return EINVAL; }
			}
			if (!strncmp(cmd, "default-apn ", 12)) {
				snprintf(command, sizeof(command), "AT+EAPNACT=1,\"%s\",\"default\",0", apn);
			} else {
				unsigned cid = !strncmp(cmd, "attach-context ", 15) ? 0 : 1;
				snprintf(command, sizeof(command), "AT+CGDCONT=%u,\"IPV4V6\",\"%s\"", cid, apn);
			}
			at = command;
		}
		if (!strcmp(cmd, "address") || !strcmp(cmd, "link-up") || !strcmp(cmd, "confirm") ||
		    !strcmp(cmd, "confirm-ip")) {
			lck_mtx_lock(&md_event_lock);
			int transport = pdp_transport;
			uint32_t address = pdp_ipv4;
			lck_mtx_unlock(&md_event_lock);
			if (transport < 0 || !address) { return ENETDOWN; }
			if (!strcmp(cmd, "address")) {
				const uint8_t *ip = (const uint8_t *)&address;
				snprintf(command, sizeof(command), "data up %u.%u.%u.%u route", ip[0], ip[1], ip[2], ip[3]);
				mt6855_md_link(command, result, sizeof(result));
				return SYSCTL_OUT(req, result, strlen(result) + 1);
			}
			if (!strcmp(cmd, "link-up")) {
				snprintf(command,sizeof(command),"AT+EIF=%d,\"ifst\",\"up\",1",transport);
				at = command;
			} else if (!strcmp(cmd, "confirm-ip")) {
				const uint8_t *ip = (const uint8_t *)&address;
				snprintf(command, sizeof(command), "AT+EIF=%d,\"ipupdate\",1,\"%u.%u.%u.%u\"",
				    transport, ip[0], ip[1], ip[2], ip[3]);
				at = command;
			} else {
				at = "AT+EPDN=1,\"ifst\",1";
			}
		}
		if (!strcmp(cmd, "power")) { at = "AT+CFUN=1"; }
		if (!strcmp(cmd, "operator")) { at = "AT+COPS?"; }
		if (!strcmp(cmd, "sim")) { at = "AT+CPIN?"; }
		if (!strncmp(cmd, "answer ", 7) || !strncmp(cmd, "end ", 4)) {
			const char *n = strchr(cmd, ' ') + 1;
			char *end;
			long token = strtol(n, &end, 10);
			lck_mtx_lock(&md_event_lock);
			bool current = token && token == reported_call_token();
			for (size_t i = 0; current && i < sizeof(call_tokens) / sizeof(call_tokens[0]); i++) {
				if (call_tokens[i] && call_tokens[i] != token) current = false;
			}
			lck_mtx_unlock(&md_event_lock);
			if (*end || !current) {
				return ESTALE;
			}
			at = cmd[0] == 'a' ? "ATA" : "AT+CHUP";
		}
		if (!at || !hs2_seen) {
			return at ? ENXIO : EINVAL;
		}
		lck_mtx_lock(&md_lock);
		bool inventory = !strcmp(cmd, "call-inventory");
		unsigned events = 0;
		if (inventory) {
			lck_mtx_lock(&md_event_lock);
			events = call_events;
			lck_mtx_unlock(&md_event_lock);
		}
		o_buf = result;
		o_len = sizeof(result);
		o_pos = 0;
		at_cmd(at);
		if (inventory) {
			lck_mtx_lock(&md_event_lock);
			bool voice_active = false;
			bool complete = refresh_call_ids(result, events, &voice_active);
			snprintf(result, sizeof(result), "%s", complete ? "updated" : "pending");
			lck_mtx_unlock(&md_event_lock);
			if (complete && !__atomic_load_n(&call_audio_started, __ATOMIC_ACQUIRE)) (void)voice_route(voice_active);
		}
		lck_mtx_unlock(&md_lock);
	}
	return SYSCTL_OUT(req, result, strlen(result) + 1);
}

SYSCTL_PROC(_kern, OID_AUTO, mapple_modem, CTLTYPE_STRING | CTLFLAG_RW | CTLFLAG_LOCKED,
    NULL, 0, md_service, "A", "Modem ready state and current call token");

/*
 * The data path (DPMAIF v3 + the pdp_ip0 interface) lives in its own file, compiled as part of this one: it shares
 * the shared-memory layout, the logging and the link command, and bsd/conf/files is shared with other work.
 */
#include "mt6855_ccmni.c"

/* CommCenter's data path expects pdp_ip0 to exist before a bearer is up. */
int mt6855_pdp_attach(void);
int
mt6855_pdp_attach(void)
{
	int e;

	lck_mtx_lock(&pdp_config_lock);
	e = pdp_attach();
	lck_mtx_unlock(&pdp_config_lock);
	return e;
}

/* Run BSD ioctls on the kernel's normal thread-call pool. The CCCI
 * receive worker also delivers synchronous AT replies and must never block
 * on teardown. A sleeping cleanup can be superseded by a new configuration. */
static void
wds_cleanup_worker(thread_call_param_t arg, thread_call_param_t unused)
{
#pragma unused(arg, unused)
	lck_mtx_lock(&md_event_lock);
	struct mt6855_wds_configuration old = wds_cleanup_pending;
	lck_mtx_unlock(&md_event_lock);
	if (!old.generation) return;
	int error = pdp_unconfigure_expected(old.address, old.generation, old.ifups);
	lck_mtx_lock(&md_event_lock);
	if (wds_cleanup_pending.generation == old.generation) {
		if (!error || wds_link.ifups != old.ifups) {
			wds_cleanup_pending.generation = 0;
		} else {
			/* Retain authority to retry this BSD cleanup, never a modem
			 * command. Back off to one attempt every 32 seconds. */
			uint64_t deadline;
			clock_interval_to_deadline(1u << wds_cleanup_retries, NSEC_PER_SEC, &deadline);
			if (wds_cleanup_retries < 5) wds_cleanup_retries++;
			thread_call_enter_delayed(wds_cleanup_call, deadline);
		}
	}
	lck_mtx_unlock(&md_event_lock);
}

/* The WDS transaction lock spans activation, address assignment and release.
 * The receive thread only takes md_event_lock and never runs BSD or AT work. */
static bool
wds_current_locked(uint64_t epoch, int transport, uint32_t address)
{
	return hs2_seen && epoch == wds_link.epoch && transport == pdp_transport &&
	    address && address == pdp_ipv4;
}

static int
wds_active_context(const char *address)
{
	char active[1024], reply[320], command[48];
	if (voice_command_locked("AT+CGACT?", active, sizeof(active))) return -1;
	const char *cursor = active, *line;
	size_t n;
	int matched = -1;
	while ((line = wds_line(&cursor, &n))) {
		if (n == 2 && !memcmp(line, "OK", 2)) return matched;
		if (!wds_prefix(line, n, "+CGACT:")) continue;
		const char *p = line + 7, *end = line + n;
		int cid = wds_uint(&p, end);
		if (cid < 0 || p == end || *p++ != ',') return -1;
		int state = wds_uint(&p, end);
		if (p != end || (state != 0 && state != 1)) return -1;
		if (!state) continue;
		snprintf(command, sizeof(command), "AT+CGPADDR=%d", cid);
		if (voice_command_locked(command, reply, sizeof(reply))) return -1;
		if (!wds_context_address(reply, cid, address)) continue;
		if (matched >= 0) return -1;
		matched = cid;
	}
	return -1;
}

static int
wds_connect(const char *apn, uint32_t *handle)
{
	char reply[1024], command[160];
	char known_apn[sizeof(wds_link.apn)] = {};
	*handle = 0;
	if (apn) {
		if (!wds_default_apn(apn) || strlen(apn) >= sizeof(known_apn)) return EINVAL;
		for (const char *c = apn; *c; c++)
			if (!strchr("0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ.-", *c)) return EINVAL;
	}
	/* Serialized by wds_transaction_lock before any configuration is published. */
	if (!wds_cleanup_call) {
		wds_cleanup_call = thread_call_allocate_with_options(wds_cleanup_worker, NULL,
		    THREAD_CALL_PRIORITY_KERNEL, THREAD_CALL_OPTIONS_ONCE);
		if (!wds_cleanup_call) return ENOMEM;
	}
	lck_mtx_lock(&md_lock);
	if (!hs2_seen) { lck_mtx_unlock(&md_lock); return ENXIO; }
	lck_mtx_lock(&md_event_lock);
	bool owned = wds_link.owner != 0;
	bool up = pdp_transport >= 0 && pdp_ipv4;
	uint64_t epoch = wds_link.epoch, activations = wds_link.activations;
	if (up && wds_link.address == pdp_ipv4 && wds_link.transport == pdp_transport &&
	    wds_link.configuration_generation) strlcpy(known_apn, wds_link.apn, sizeof(known_apn));
	lck_mtx_unlock(&md_event_lock);
	if (owned) { lck_mtx_unlock(&md_lock); return EBUSY; }
	if (!apn) apn = known_apn;
	if (!*apn) { lck_mtx_unlock(&md_lock); return EADDRNOTAVAIL; }
	(void)voice_command_locked("AT+EIFCONFIG=1", reply, sizeof(reply));
	int aid = -1;
	if (!up) {
		int helper = 1;
		PE_parse_boot_argn("mp_mcell", &helper, sizeof(helper));
		bool exclusive = !helper &&
		    !voice_command_locked("AT+CGACT?", reply, sizeof(reply)) && wds_all_inactive(reply);
		/* MediaTek activates a PDN only for an APN defined in a PDP context (the MappleCellular helper's
		 * "context" step); CID 1 is the Internet context, CID 0 stays the LTE attach profile. */
		snprintf(command, sizeof(command), "AT+CGDCONT=1,\"IPV4V6\",\"%s\"", apn);
		if (voice_command_locked(command, reply, sizeof(reply)))
			printf("MT6855 WDS: Internet context definition refused\n");
		snprintf(command, sizeof(command), "AT+EAPNACT=1,\"%s\",\"default\",0", apn);
		if (!voice_command_locked(command, reply, sizeof(reply)) && exclusive)
			aid = wds_transaction_aid(reply, command, true);
	}
	for (int i = 0; i < 150 && !up; i++) {
		lck_mtx_unlock(&md_lock);
		delay_for_interval(100, NSEC_PER_MSEC);
		lck_mtx_lock(&md_lock);
		lck_mtx_lock(&md_event_lock);
		up = pdp_transport >= 0 && pdp_ipv4;
		bool valid = hs2_seen && epoch == wds_link.epoch;
		lck_mtx_unlock(&md_event_lock);
		if (!valid) { lck_mtx_unlock(&md_lock); return ENETDOWN; }
	}
	if (!up) { lck_mtx_unlock(&md_lock); return ETIMEDOUT; }
	lck_mtx_lock(&md_event_lock);
	uint32_t address = pdp_ipv4;
	int transport = pdp_transport;
	uint64_t ifups = wds_link.ifups;
	lck_mtx_unlock(&md_event_lock);
	const uint8_t *b = (const uint8_t *)&address;
	char address_text[16];
	snprintf(address_text, sizeof(address_text), "%u.%u.%u.%u", b[0], b[1], b[2], b[3]);
	int context = wds_active_context(address_text);
	if (context < 0) { lck_mtx_unlock(&md_lock); return EADDRNOTAVAIL; }
	snprintf(command, sizeof(command), "AT+CGCONTRDP=%d", context);
	if (voice_command_locked(command, reply, sizeof(reply)) || !wds_context_matches(reply, context, apn)) {
		lck_mtx_unlock(&md_lock);
		return EADDRNOTAVAIL;
	}
	uint32_t dns[2] = {};
	const char *p = strnstr(reply, "+CGCONTRDP:", strlen(reply));
	unsigned field = 0, found = 0;
	for (; p && *p && *p != '\r' && found < 2; p++) {
		if (*p != '"') continue;
		const char *end = strchr(p + 1, '"');
		if (!end) break;
		field++;
		size_t n = (size_t)(end - p - 1);
		if ((field == 4 || field == 5) && n > 0 && n < 16) {
			char text[16] = {};
			memcpy(text, p + 1, n);
			uint32_t value;
			if (parse_ip(text, &value) && value) dns[found++] = value;
		}
		p = end;
	}
	lck_mtx_lock(&md_event_lock);
	bool current = wds_current_locked(epoch, transport, address);
	if (current) *handle = wds_assign_owner(&wds_link, epoch, activations, aid, context, transport, address, apn);
	lck_mtx_unlock(&md_event_lock);
	if (!current) { lck_mtx_unlock(&md_lock); return ENETDOWN; }
	uint64_t configuration_generation = 0;
	int error = pdp_configure(address, true, &configuration_generation);
	if (error) {
		lck_mtx_unlock(&md_lock);
		printf("MT6855 data: pdp_ip0 configuration failed (%d)\n", error);
		return error;
	}
	snprintf(command, sizeof(command), "AT+EIF=%d,\"ipupdate\",1,\"%s\"", transport, address_text);
	(void)voice_command_locked(command, reply, sizeof(reply));
	snprintf(command, sizeof(command), "AT+EIF=%d,\"ifst\",\"up\",1", transport);
	(void)voice_command_locked(command, reply, sizeof(reply));
	snprintf(command, sizeof(command), "AT+EPDN=%d,\"ifst\",1", context);
	(void)voice_command_locked(command, reply, sizeof(reply));
	lck_mtx_lock(&md_event_lock);
	current = wds_current_locked(epoch, transport, address);
	if (current) {
		wds_link.address = address;
		wds_link.transport = transport;
		wds_link.context = context;
		wds_link.configuration_generation = configuration_generation;
		wds_configured = (struct mt6855_wds_configuration){address, configuration_generation, ifups};
		strlcpy(wds_link.apn, apn, sizeof(wds_link.apn));
		memcpy(wds_link.dns, dns, sizeof(wds_link.dns));
	}
	bool same_interface = ifups == wds_link.ifups;
	lck_mtx_unlock(&md_event_lock);
	lck_mtx_unlock(&md_lock);
	if (!current) {
		if (same_interface) (void)pdp_unconfigure_expected(address, configuration_generation, ifups);
		return ENETDOWN;
	}
	printf("MT6855 data: pdp_ip0 up on interface %d (context %d, %u DNS)\n", transport, context, found);
	return 0;
}

int mt6855_data_owns(uint32_t handle);
int
mt6855_data_owns(uint32_t handle)
{
	lck_mtx_lock(&md_event_lock);
	bool owned = hs2_seen && wds_owns_link(&wds_link, handle, pdp_transport, pdp_ipv4);
	lck_mtx_unlock(&md_event_lock);
	return owned;
}

void mt6855_data_forget(uint32_t handle);
void
mt6855_data_forget(uint32_t handle)
{
	lck_mtx_lock(&md_event_lock);
	if (handle && wds_link.owner == handle) wds_link.owner = 0;
	lck_mtx_unlock(&md_event_lock);
}

void mt6855_data_settings(uint32_t *ip, uint32_t dns[2]);
void
mt6855_data_settings(uint32_t *ip, uint32_t dns[2])
{
	lck_mtx_lock(&md_event_lock);
	bool configured = hs2_seen && wds_link.configuration_generation && pdp_transport == wds_link.transport &&
	    pdp_ipv4 == wds_link.address;
	*ip = configured ? pdp_ipv4 : 0;
	dns[0] = configured ? wds_link.dns[0] : 0;
	dns[1] = configured ? wds_link.dns[1] : 0;
	lck_mtx_unlock(&md_event_lock);
}

/* Caller holds wds_transaction_lock. A CID or IP alone cannot authorize release. */
static unsigned
wds_disconnect(uint32_t handle)
{
	char command[64], reply[1024], apn[sizeof(wds_link.apn)];
	lck_mtx_lock(&md_lock);
	lck_mtx_lock(&md_event_lock);
	bool owned = hs2_seen && wds_owns_link(&wds_link, handle, pdp_transport, pdp_ipv4);
	int aid = wds_link.aid, context = wds_link.context;
	uint32_t address = wds_link.address;
	uint64_t generation = wds_link.configuration_generation, ifups = wds_link.ifups;
	strlcpy(apn, wds_link.apn, sizeof(apn));
	lck_mtx_unlock(&md_event_lock);
	bool powered, reset;
	mt6855_md_power_status(&powered, &reset);
	if (!owned || !powered || reset) { lck_mtx_unlock(&md_lock); return 9; }
	snprintf(command, sizeof(command), "AT+CGCONTRDP=%d", context);
	if (voice_command_locked(command, reply, sizeof(reply)) || !wds_context_matches(reply, context, apn)) {
		lck_mtx_unlock(&md_lock);
		return 3;
	}
	mt6855_md_power_status(&powered, &reset);
	if (!powered || reset || !mt6855_data_owns(handle)) { lck_mtx_unlock(&md_lock); return 9; }
	snprintf(command, sizeof(command), "AT+EAPNACT=0,%d,1", aid);
	bool confirmed = !voice_command_locked(command, reply, sizeof(reply)) &&
	    wds_transaction_aid(reply, command, false) == aid;
	/* An ambiguous command may already have reached the radio. Do not retry
	 * it against a possibly recycled AID. */
	lck_mtx_lock(&md_event_lock);
	if (wds_link.owner == handle) wds_link.owner = 0;
	bool replaced = wds_link.ifups != ifups;
	bool cleanup = false;
	if (confirmed && !replaced) {
		cleanup = wds_queue_loss_locked();
		wds_link_lost(&wds_link);
		pdp_ipv4 = 0;
		pdp_transport = -1;
	}
	lck_mtx_unlock(&md_event_lock);
	lck_mtx_unlock(&md_lock);
	if (cleanup) thread_call_enter(wds_cleanup_call);
	if (confirmed && !replaced && generation) {
		int error = pdp_unconfigure_expected(address, generation, ifups);
		if (error) {
			printf("MT6855 WDS: pdp_ip0 release failed (%d)\n", error);
			return 3;
		}
	}
	return confirmed ? 0 : 3;
}

unsigned mt6855_data_disconnect(uint32_t handle);
unsigned
mt6855_data_disconnect(uint32_t handle)
{
	lck_mtx_lock(&wds_transaction_lock);
	unsigned result = wds_disconnect(handle);
	lck_mtx_unlock(&wds_transaction_lock);
	printf("MT6855 WDS: native stop result %u\n", result);
	return result;
}

int mt6855_data_connect(const char *apn, uint32_t *handle);
int
mt6855_data_connect(const char *apn, uint32_t *handle)
{
	lck_mtx_lock(&wds_transaction_lock);
	int result = wds_connect(apn, handle);
	if (result && *handle) {
		(void)wds_disconnect(*handle);
		mt6855_data_forget(*handle);
		*handle = 0;
	}
	lck_mtx_unlock(&wds_transaction_lock);
	return result;
}
#endif /* ARM64_BOARD_CONFIG_MT6781 */
