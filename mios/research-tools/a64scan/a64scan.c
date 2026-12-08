/*
 * a64scan: classify the instructions of an arm64e dyld shared cache (all subcaches) by what an ARMv8.2 CPU without
 * pointer authentication (Cortex-A78 + A55, MT6855) can do with them. Walks each image's instruction sections
 * (S_ATTR_PURE_INSTRUCTIONS / S_ATTR_SOME_INSTRUCTIONS), not whole mappings, so string data is not counted.
 *
 *   a64scan [-i] DIR/dyld_shared_cache_arm64e     (the subcaches .01, .02, ... next to it are found by name)
 *   -i: also a line per image with any class that needs more than a 1:1 rewrite
 *
 * Classes (the encodings are from the Arm ARM; see the table below):
 *   nop-ok   PAC instructions in the hint space: already NOPs on ARMv8.2
 *   1:1      same-size plain replacement (RETAA->RET, BRAA->BR, BLRAA->BLR, PACIA/AUTIA/XPACI reg forms->NOP,
 *            PACGA->EOR, LDRAA without writeback whose offset fits LDR/LDUR)
 *   trap     needs more than one instruction (LDRAA writeback or offset out of range, FJCVTZS, ...)
 *   isa      an instruction an ARMv8.2 Cortex-A55 lacks (v8.3+ / optional features), by feature
 *   apple    Apple-only encodings (AMX)
 */
#include <dirent.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

enum kind { NOPOK, ONE, TRAP, ISA, APPLE };
static const char *kind_name[] = { "nop-ok", "1:1", "trap", "isa", "apple" };

struct cls {
	const char *name;
	uint32_t mask, value;
	enum kind kind;
	uint64_t n;
	uint64_t img_n;         /* this image */
};

/* Order matters: the first match wins. */
static struct cls cls[] = {
	/* PAC, hint space (NOP on v8.0-8.2) */
	{ "PAC hint (PACIASP/AUTIASP/PACIBSP/AUTIBSP/XPACLRI/*1716)", 0xFFFFF01F, 0xD503201F, NOPOK, 0, 0 },     /* refined below */
	/* PAC branches */
	{ "RETAA/RETAB", 0xFFFFFBFF, 0xD65F0BFF, ONE, 0, 0 },
	{ "ERETAA/ERETAB", 0xFFFFFBFF, 0xD69F0BFF, TRAP, 0, 0 },
	{ "BRAAZ/BRABZ", 0xFFFFFA1F, 0xD61F081F, ONE, 0, 0 },
	{ "BLRAAZ/BLRABZ", 0xFFFFFA1F, 0xD63F081F, ONE, 0, 0 },
	{ "BRAA/BRAB", 0xFFFFF800, 0xD71F0800, ONE, 0, 0 },
	{ "BLRAA/BLRAB", 0xFFFFF800, 0xD73F0800, ONE, 0, 0 },
	/* PAC data processing (register forms) */
	{ "PACIx/PACDx/AUTIx/AUTDx/XPACx (register)", 0xFFFF0000, 0xDAC10000, ONE, 0, 0 },     /* opcode checked below */
	{ "PACGA", 0xFFE0FC00, 0x9AC03000, ONE, 0, 0 },
	/* LDRAA/LDRAB: split below by writeback / offset */
	{ "LDRAA/LDRAB fits LDR/LDUR", 0xFF200400, 0xF8200400, ONE, 0, 0 },
	{ "LDRAA/LDRAB writeback or out of range", 0, 1, TRAP, 0, 0 },          /* filled by the LDRAA split */
	/* v8.3 */
	{ "FJCVTZS (v8.3 JSCVT)", 0xFFFFFC00, 0x1E7E0000, ISA, 0, 0 },
	{ "FCMLA vector (v8.3 FCMA)", 0xBF20E400, 0x2E00C400, ISA, 0, 0 },
	{ "FCADD (v8.3 FCMA)", 0xBF20EC00, 0x2E00E400, ISA, 0, 0 },
	{ "FCMLA by element (v8.3 FCMA)", 0xBF009400, 0x2F001000, ISA, 0, 0 },
	/* v8.4 */
	{ "CFINV (v8.4 FlagM)", 0xFFFFFFFF, 0xD500401F, ISA, 0, 0 },
	{ "RMIF (v8.4 FlagM)", 0xFFE07C10, 0xBA000400, ISA, 0, 0 },
	{ "SETF8/SETF16 (v8.4 FlagM)", 0xFFFFBC1F, 0x3A00080D, ISA, 0, 0 },
	{ "LDAPUR/STLUR (v8.4 LRCPC2)", 0x3F200C00, 0x19000000, ISA, 0, 0 },
	/* v8.5 */
	{ "AXFLAG/XAFLAG (v8.5 FlagM2)", 0xFFFFFFDF, 0xD500401F, ISA, 0, 0 },  /* XAFLAG 0x..403F, AXFLAG 0x..405F */
	{ "SB (v8.5)", 0xFFFFFFFF, 0xD50330FF, ISA, 0, 0 },
	{ "FRINT32/64 scalar (v8.5 FRINTTS)", 0xFF3E7C00, 0x1E284000, ISA, 0, 0 },
	{ "MRS RNDR/RNDRRS (v8.5)", 0xFFFFFFC0, 0xD53B2400, ISA, 0, 0 },
	/* v8.6 / optional */
	{ "BFCVT/BFCVTN/BFDOT/BFMMLA (BF16)", 0xFFFFFC00, 0x1E634000, ISA, 0, 0 },
	{ "BFDOT vector (BF16)", 0xBFE0FC00, 0x2E40FC00, ISA, 0, 0 },
	{ "BFMMLA (BF16)", 0xFFE0FC00, 0x6E40EC00, ISA, 0, 0 },
	{ "BFCVTN (BF16)", 0xBFFFFC00, 0x0EA16800, ISA, 0, 0 },
	{ "SMMLA/UMMLA/USMMLA (I8MM)", 0xDFE0F400, 0x4E80A400, ISA, 0, 0 },
	{ "USDOT vector (I8MM)", 0xBFE0FC00, 0x4E809C00, ISA, 0, 0 },
	{ "SHA512 (SHA512)", 0xFFE0F000, 0xCE608000, ISA, 0, 0 },
	{ "EOR3/BCAX (SHA3)", 0xFFA08000, 0xCE000000, ISA, 0, 0 },
	{ "RAX1 (SHA3)", 0xFFE0FC00, 0xCE608C00, ISA, 0, 0 },
	{ "XAR (SHA3)", 0xFFE00000, 0xCE800000, ISA, 0, 0 },
	/* v8.8/8.9 */
	{ "BC.cond (v8.8 HBC)", 0xFF000010, 0x54000010, ISA, 0, 0 },
	{ "ABS/CNT/CTZ GPR (v8.9 CSSC)", 0x7FFFF000, 0x5AC01000, ISA, 0, 0 },   /* refined below */
	{ "CPYF/CPY/SET (v8.8 MOPS)", 0x3B200C00, 0x19000400, ISA, 0, 0 },
	/* SME */
	{ "SMSTART/SMSTOP (SME)", 0xFFFFF1FF, 0xD503417F, ISA, 0, 0 },
	/* Apple */
	{ "AMX (Apple matrix coprocessor)", 0xFFFFFC00, 0x00201000, APPLE, 0, 0 },
};
#define NCLS (sizeof(cls) / sizeof(cls[0]))
enum { C_HINT = 0, C_PACREG = 7, C_LDRAA = 9, C_LDRAA_TRAP = 10, C_CSSC = 34 };

static int
classify(uint32_t w)
{
	for (unsigned i = 0; i < NCLS; i++) {
		if ((w & cls[i].mask) != cls[i].value) {
			continue;
		}
		if (i == C_HINT) {
			/* HINT #imm: the PAC ones are CRm 0001 op2 x00/x10 (PACIA1716...) and CRm 0011 (PACIAZ..AUTIBSP),
			 * XPACLRI 0xD50320FF; BTI (CRm 0100) is a NOP too and not PAC: count only PAC */
			uint32_t crm = (w >> 8) & 0xF, op2 = (w >> 5) & 7;
			if (!(crm == 1 && (op2 & 1) == 0) && crm != 3 && w != 0xD50320FF) {
				return -1;
			}
		}
		if (i == C_PACREG && ((w >> 10) & 0x3F) > 0x11) {
			continue;
		}
		if (i == C_LDRAA) {
			/* LDRAA Xt, [Xn, #simm10*8]{!}: M bit 23, S bit 22, imm9 [20:12], W bit 11 */
			int32_t imm = (int32_t)(((w >> 12) & 0x1FF) | (((w >> 22) & 1) << 9));
			if (imm & 0x200) {
				imm -= 0x400;
			}
			imm *= 8;
			bool wb = (w >> 11) & 1;
			bool fits = !wb && ((imm >= 0 && imm <= 32760) || (imm >= -256 && imm < 0));
			return fits ? C_LDRAA : C_LDRAA_TRAP;
		}
		if (i == C_CSSC) {
			uint32_t op = (w >> 10) & 0x3F;     /* 000100 CTZ? 000110 CNT 001000 ABS, per sf */
			if (op != 0x06 && op != 0x07 && op != 0x08) {
				continue;
			}
		}
		return (int)i;
	}
	return -1;
}

/* ---- dyld shared cache ---- */
struct map {
	uint64_t addr, size, off;
	const uint8_t *file;
	size_t flen;
};
static struct map maps[512];
static unsigned nmaps;

static const uint8_t *
va(uint64_t a, uint64_t len)
{
	for (unsigned i = 0; i < nmaps; i++) {
		if (a >= maps[i].addr && a + len <= maps[i].addr + maps[i].size && maps[i].off + (a - maps[i].addr) + len <= maps[i].flen) {
			return maps[i].file + maps[i].off + (a - maps[i].addr);
		}
	}
	return NULL;
}

static uint32_t rd32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static uint64_t rd64(const uint8_t *p) { uint64_t v; memcpy(&v, p, 8); return v; }

static void
add_file(const char *path)
{
	int fd = open(path, O_RDONLY);
	struct stat st;
	if (fd < 0 || fstat(fd, &st) != 0) {
		return;
	}
	const uint8_t *m = mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
	close(fd);
	if (m == MAP_FAILED || memcmp(m, "dyld_v1", 7) != 0) {
		return;
	}
	uint32_t mo = rd32(m + 0x10), mc = rd32(m + 0x14);
	for (uint32_t i = 0; i < mc && nmaps < 512; i++) {
		const uint8_t *e = m + mo + 32 * i;
		maps[nmaps++] = (struct map){ rd64(e), rd64(e + 8), rd64(e + 16), m, (size_t)st.st_size };
	}
}

int
main(int argc, char **argv)
{
	int per_image = 0;
	const char *main_path = NULL;
	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "-i")) {
			per_image = 1;
		} else {
			main_path = argv[i];
		}
	}
	if (!main_path) {
		fprintf(stderr, "usage: a64scan [-i] dyld_shared_cache_arm64e\n");
		return 2;
	}
	add_file(main_path);
	if (nmaps == 0) {
		fprintf(stderr, "not a dyld shared cache: %s\n", main_path);
		return 1;
	}
	for (int s = 1; s < 100; s++) {        /* subcaches: .01 .. .99, and .NN.dyldlinkedit is ignored (no magic text) */
		char p[4096];
		snprintf(p, sizeof(p), "%s.%02d", main_path, s);
		if (access(p, R_OK) == 0) {
			add_file(p);
		}
	}
	const uint8_t *h = maps[0].file;
	uint32_t io = rd32(h + 0x1C0), ic = rd32(h + 0x1C4);
	if (io == 0 || ic == 0) {
		io = rd32(h + 0x18);
		ic = rd32(h + 0x1C);
	}
	uint64_t words = 0, unk_total = 0;
	printf("images: %u, mappings: %u\n", ic, nmaps);
	for (uint32_t im = 0; im < ic; im++) {
		const uint8_t *e = h + io + 32 * im;
		uint64_t addr = rd64(e);
		const char *path = (const char *)h + rd32(e + 24);
		const uint8_t *mh = va(addr, 32);
		if (!mh || rd32(mh) != 0xFEEDFACF) {
			continue;
		}
		for (unsigned c = 0; c < NCLS; c++) {
			cls[c].img_n = 0;
		}
		uint64_t img_words = 0;
		uint32_t ncmds = rd32(mh + 16), sz = rd32(mh + 20);
		const uint8_t *lc = va(addr + 32, sz);
		if (!lc) {
			continue;
		}
		for (uint32_t k = 0, off = 0; k < ncmds && off + 8 <= sz; k++) {
			uint32_t cmd = rd32(lc + off), csz = rd32(lc + off + 4);
			if (cmd == 0x19) {             /* LC_SEGMENT_64 */
				uint32_t nsect = rd32(lc + off + 64);
				for (uint32_t s = 0; s < nsect; s++) {
					const uint8_t *sc = lc + off + 72 + 80 * s;
					uint64_t saddr = rd64(sc + 32), ssize = rd64(sc + 40);
					uint32_t flags = rd32(sc + 64);
					if (!(flags & 0x80000400) || ssize == 0) {
						continue;
					}
					const uint8_t *p = va(saddr, ssize);
					if (!p) {
						continue;
					}
					for (uint64_t o = 0; o + 4 <= ssize; o += 4) {
						int c = classify(rd32(p + o));
						if (c >= 0) {
							cls[c].n++;
							cls[c].img_n++;
						}
					}
					img_words += ssize / 4;
				}
			}
			off += csz;
		}
		words += img_words;
		if (per_image) {
			uint64_t hard = 0;
			for (unsigned c = 0; c < NCLS; c++) {
				hard += cls[c].kind >= TRAP ? cls[c].img_n : 0;
			}
			if (hard) {
				printf("IMG %8llu hard %s:", (unsigned long long)hard, path);
				for (unsigned c = 0; c < NCLS; c++) {
					if (cls[c].kind >= TRAP && cls[c].img_n) {
						printf(" [%s %llu]", cls[c].name, (unsigned long long)cls[c].img_n);
					}
				}
				printf("\n");
			}
		}
	}
	(void)unk_total;
	printf("instruction words scanned: %llu (%.1f MB of code)\n", (unsigned long long)words, words * 4 / 1e6);
	for (int k = NOPOK; k <= APPLE; k++) {
		uint64_t t = 0;
		for (unsigned c = 0; c < NCLS; c++) {
			t += cls[c].kind == (enum kind)k ? cls[c].n : 0;
		}
		printf("== %-7s %12llu\n", kind_name[k], (unsigned long long)t);
		for (unsigned c = 0; c < NCLS; c++) {
			if (cls[c].kind == (enum kind)k && cls[c].n) {
				printf("   %12llu  %s\n", (unsigned long long)cls[c].n, cls[c].name);
			}
		}
	}
	return 0;
}
