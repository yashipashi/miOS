/*
 * MT6855 (devonn): Imagination PowerVR BXM-8-256 (BVNC 35.3.408.101, Volcanic architecture, META MTP219 firmware
 * processor), bring-up step 1: power the MFG domain up and read the core's ID registers.
 * Matches /arm-io/rgx ("mediatek,mt6855-rgx", device/motorola/devonn/adt.py). Off unless the boot-arg mp_pvr=1.
 *
 * ADT reg: 0 RGX (0x13000000), 1 SPM / SLEEP (0x1c001000), 2 MFG_RPC (0x13f90000), 3 MFG_PLL (0x13fa0000),
 * 4 MFG_TOP_CONFIG (0x13fbf000), 5 INFRACFG_AO (0x10001000). interrupts: SPI 0x10d level high (not used yet).
 *
 * Power sequence: facts (register offsets, bit positions, order) from Motorola's devonn kernel
 * (kernel-mtk android-14-release-u1tos34.1-157-5-13: drivers/gpu/mediatek/gpufreq/v2/gpufreq_mt6855.c, the AP-side
 * path used when gpueb-support = 0; drivers/soc/mediatek/mtk-scpsys-mt6855.c and mtk-scpsys.c; GPL-2.0, read, not
 * copied). The stock phone runs the EB path (GPUEB firmware powers the GPU on IPI); this driver does what the AP
 * path does instead:
 *   VGPU    MT6363 VBUCK5 (SPMI slave 4): EN 0x240 bit 5, VOSEL 0x251 (6.25 mV/step from 0 V). Read through
 *           MTKSpmi; enabled with mp_pvr>=2 only at a VOSEL between 0.55 and 0.80 V; set to 0.625 V for the OPP (>=3).
 *   AOC     SPM_SEMA_M4 0x6ac bit 0 (write 1 to take, 1 again to give), SOC_BUCK_ISO_CON 0xf30: clear bit 9
 *           (AOC_VGPU_SRAM_ISO_DIN) then bit 10 (AOC_VGPU_SRAM_LATCH_ENB).
 *   MTCMOS  MFG0 PWR_CON 0xeb8 (left on by LK/ATF), MFG1 0xebc, MFG2 0xec0 (MFG2+ by the GPU's HWAPM):
 *           ON (bit 2), ON_2ND (bit 3), wait PWR_CON bits 31:30 (ack, MTK_SCPD_IS_PWR_CON_ON), 100 us,
 *           clear CLK_DIS (4), clear ISO (1), set RST_B (0), clear SRAM_PDN (8), wait SRAM_PDN_ACK (12) = 0;
 *           then the bus protection off, last step first: INFRACFG_AO MD0 clear 0xca8 bits 3, 2, EMISYS0 clear
 *           0xc68 bits 19:18, MD0 bits 1, 0.
 *   clock   MFG_RPC_AO_CLK_CFG 0x1034: bit 4 core mux, bit 5 park mux (1 = MFGPLL, 0 = sub). Left on the sub
 *           clock here: MFGPLL (0x13fa0008 CON0) is off after LK.
 * The ID registers (Imagination DDK m1.15RTM26133109 hwdefs/volcanic/km/rgx_cr_defs_km.h, Dual MIT/GPLv2):
 *   RGX_CR_CORE_ID 0x0020 (64-bit: B 63:48, V 47:32, N 31:16, C 15:0), RGX_CR_CLK_CTRL0 0x0000,
 *   RGX_CR_CLK_STATUS0 0x0008, RGX_CR_SOFT_RESET 0x0100, RGX_CR_SYS_BUS_SECURE 0xa100.
 * Never touched without the MFG1 ack: a read of a powered-off RGX can hang the bus.
 *
 * Seen on the phone (24-25 Nov 2026, peek/poke over the USB link): after LK, MFG0 PWR_CON = 0xc000224d (on),
 * MFG1/2 = 0x00001112 (off), SOC_BUCK_ISO_CON = 0x00011711 (AOC isolated), MFGPLL off, mux on sub. Setting
 * MFG1's ON/ON_2ND with VBUCK5 untouched gave no ack (VGPU off?), hence the VGPU step.
 *
 * Boot-arg mp_pvr=N (0 = off, the default; the boot-args line is near XNU's 607-character limit, hence one
 * number): 1 = power and ID read with VGPU as LK left it, 2 = also enable VGPU (VBUCK5), 3 = also the lowest OPP
 * (VGPU 0.625 V, MFGPLL 390 MHz, GPU muxed to it, ID read again), 4 = also the GPU MMU + META DMA test,
 * 5 = the DRAM-write ladder: the DMA test after each candidate fix in turn (cumulative), stopping at the first
 *     one with which GPU writes reach DRAM ("PVR: ladder ..." / "PVR: RESULT ..." lines), then a register dump,
 * 6 = as 5, but MFG1 powered through MFG_RPC (0x13f91070, GPUEB's way) instead of SPM from the start,
 * 7 = let GPUEB do it: tinysys mailbox IPI_ID_GPUFREQ CMD_INIT_SHARED_MEM + CMD_POWER_CONTROL(1), then the DMA test,
 * 8 = GPUEB power-on + DVFS (fixed OPP 36), MIU/EMI MPU violation registers decoded and cleared around each test,
 *     a physical-address sweep of the GPU writes, then the secure-attribute steps (session8()).
 * mp_pvr_off=1 powers MFG1 down again at the end (default: left on for link peeks).
 *
 * What GPUEB does (its firmware: the "gpueb" partition of the stock image, MTK image "tinysys-gpueb-RV33_A",
 * RISC-V code at GPUEB address 0 = AP 0x13c40000; disassembled 25 Nov 2026, scratchpad gpu/eb/seg0.ann):
 * __gpufreq_power_control(ON) = buck on (VGPU through GPUEB's own PMIF channel) -> AOC (SPM_SEMA_M4, 0xf30) ->
 * __gpufreq_mtcmos_control -> __gpufreq_rpc_control: MFG1 through **MFG_RPC 0x13f91070** (not SPM 0xebc): ON (2),
 * wait bit 30, ON_2ND (3), wait 31:30, clear CLK_DIS (4), clear ISO (1), set RST_B (0), clear SRAM_PDN (8), wait
 * bit 12 clear; INFRACFG_AO 0xc68 = 0xc0000 (EMISYS0 bits 18/19 off; no MD0 bits); MFG_RPC 0x1044 = 0xf0000, then
 * 0x1044 = 0xf (sleep protection off, upper half first; off = 0x1040 = 0xf, wait 0x1048 & 0xf, 0x1040 = 0xf0000,
 * wait) -> clock on -> HWAPM (MFG_TOP 0xc10..0xc34, 0xc00 = 0x9004001b then 0x8004001b) -> HW DCM -> merger light
 * (0x8a0 = 0x8b0 = 0x1818f783, 0x700..0x724) -> RGX_CR_SYS_BUS_SECURE = 0 (written directly).
 */
#include <pexpert/arm64/board_config.h>

#if defined(MT6781)
#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <pexpert/pexpert.h>

#include <IOKit/IOBufferMemoryDescriptor.h>

#include "MTKSpmi.h"
#include "PVRGPU.h"

extern "C" unsigned int ml_phys_read_word_64(addr64_t paddr);
extern "C" vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);

/* SPM (SLEEP) */
#define SPM_SEMA_M4             0x6ac
#define SPM_MFG0_PWR_CON        0xeb8
#define SPM_MFG1_PWR_CON        0xebc
#define SPM_MFG2_PWR_CON        0xec0
#define SPM_SOC_BUCK_ISO_CON    0xf30
#define SPM_PWR_STATUS          0xf3c
#define SPM_PWR_STATUS_2ND      0xf40

#define PWR_RST_B               (1u << 0)
#define PWR_ISO                 (1u << 1)
#define PWR_ON                  (1u << 2)
#define PWR_ON_2ND              (1u << 3)
#define PWR_CLK_DIS             (1u << 4)
#define PWR_SRAM_PDN            (1u << 8)
#define PWR_SRAM_PDN_ACK        (1u << 12)
#define PWR_ACK_MASK            (3u << 30)

#define AOC_VGPU_SRAM_ISO_DIN   (1u << 9)
#define AOC_VGPU_SRAM_LATCH_ENB (1u << 10)

/* INFRACFG_AO bus protection (set/clr/en/sta) */
#define IFR_MD0_CLR             0xca8
#define IFR_MD0_EN              0xca0
#define IFR_EMISYS0_CLR         0xc68
#define IFR_EMISYS0_EN          0xc60

/* MFG_RPC */
#define MFG_RPC_AO_CLK_CFG      0x1034

/* MFG_PLL */
#define MFGPLL_CON0             0x008
#define MFGPLL_CON1             0x00c
#define MFGPLL_CON3             0x014           /* bit 0 PWR_ON, bit 1 ISO_EN */
#define CKMUX_SEL_REF_CORE      (1u << 4)
#define CKMUX_SEL_REF_PARK      (1u << 5)

/* RGX (Volcanic) */
#define RGX_CR_CLK_CTRL0        0x0000
#define RGX_CR_CLK_STATUS0      0x0008
#define RGX_CR_CORE_ID          0x0020
#define RGX_CR_SOFT_RESET       0x0100
#define RGX_CR_SYS_BUS_SECURE   0xa100

/* MT6363 VBUCK5 = VGPU */
#define MT6363_VBUCK5_EN        0x240
#define MT6363_VBUCK5_EN_BIT    0x20
#define MT6363_VBUCK5_VOSEL     0x251
#define VGPU_UV(vosel)          ((uint32_t)(vosel) * 6250)
#define VGPU_MIN_OK_UV          550000
#define VGPU_MAX_OK_UV          800000

enum { R_RGX, R_SPM, R_RPC, R_PLL, R_TOP, R_IFR, R_COUNT };

class PVRGPU : public IOService {
	OSDeclareDefaultStructors(PVRGPU);

public:
	virtual bool start(IOService *provider) APPLE_KEXT_OVERRIDE;

private:
	inline uint32_t rd(int r, uint32_t off) { return *(volatile uint32_t *)(fBase[r] + off); }
	inline void wr(int r, uint32_t off, uint32_t v) { *(volatile uint32_t *)(fBase[r] + off) = v; __builtin_arm_dsb(0xf); }
	inline uint64_t rgx64(uint32_t off) { return (uint64_t)rd(R_RGX, off + 4) << 32 | rd(R_RGX, off); }
	bool waitBits(int r, uint32_t off, uint32_t mask, uint32_t want, uint32_t us);
	void dumpState(const char *when);
	bool vgpu(bool allowEnable);
	bool aoc(bool on);
	bool mfg1On(void);
	void mfg1Off(void);
	void readId(void);
	bool clockOn(void);
	bool spWait(void);
	bool metaRead(uint32_t addr, uint32_t *v);
	bool metaWrite(uint32_t addr, uint32_t v);
	bool dmaSetup(void);
	int dmaProbe(const char *tag);
	void writeLadder(void);
	void mfgTopInit(bool ebOrder);
	void resetSequence(void);
	inline void wr64(uint32_t off, uint64_t v) { wr(R_RGX, off, (uint32_t)v); wr(R_RGX, off + 4, (uint32_t)(v >> 32)); }
	/* GPUEB's way (see the header comment) */
	bool mfg1OnRpc(void);
	void slpProtRelease(void);
	void slpProtCycle(void);
	void hwapmOn(void);
	bool pmifMpuOff(void);
	bool ebIpi(const uint32_t msg[8], uint32_t reply[8], uint32_t timeoutUs);
	bool ebPowerOn(void);
	void diagDump(const char *when);
	/* mp_pvr=8 (29 Nov 2026): MIU MPU violations, GPUEB DVFS, physical-address sweep */
	void miuDump(const char *when);
	void miuClear(void);
	void cfgDump(const char *name, uint64_t pa, uint32_t len);
	bool ebCmd(uint32_t cmd, uint32_t arg, int32_t *ret);
	void ebDvfs(void);
	void sweepSetup(void);
	void smcBusSecure(uint64_t arg);
	void session8(void);
	static void session8Thread(void *arg, wait_result_t w);
	void setPteFlags(uint64_t flags);
	void slcProbe(void);
	int bypassTest(const char *tag);
	void aliasScan(void);
	bool metaCoreReg(uint32_t reg, uint32_t *v, bool write);
	void metaCoreStore(void);
	bool mfg2On(void);
	uint32_t phys32(uint64_t pa);
	vm_offset_t ioPage(uint64_t pa);

public:
	bool powerUp(void);
	vm_offset_t rgxBase(void) { return fBase[R_RGX]; }
	void powerDown(void);
	uint32_t fClockKhz;

private:
	IOBufferMemoryDescriptor *fFwMem;
	IOBufferMemoryDescriptor *fEbMem;
	enum { SWEEP_MAX = 8 };
	IOBufferMemoryDescriptor *fSweepMem[SWEEP_MAX];
	uint64_t fSweepPA[SWEEP_MAX];
	volatile uint32_t *fSweepVA[SWEEP_MAX];
	uint32_t fSweepN;
	uint64_t fFwPA;
	uint8_t *fFwVA;
	uint64_t fAceReset;
	uint64_t fAce;
	uint32_t fLevel;
	bool fAceRead;

	struct { uint64_t pa; vm_offset_t va; } fPages[16];

	IOMemoryMap *fMap[R_COUNT];
	vm_offset_t fBase[R_COUNT];
};

OSDefineMetaClassAndStructors(PVRGPU, IOService);

static void pvrCache(const void *p, uint64_t len);
static PVRGPU *gPVRGPU;
static bool gPVRGPUOn;

/* Extra register pages (not in the ADT node; diagnostics, GPUEB mailbox, PMIF MPU), mapped once each. */
vm_offset_t
PVRGPU::ioPage(uint64_t pa)
{
	uint64_t page = pa & ~0xfffull;
	for (unsigned i = 0; i < sizeof(fPages) / sizeof(fPages[0]); i++) {
		if (fPages[i].va != 0 && fPages[i].pa == page) {
			return fPages[i].va + (vm_offset_t)(pa & 0xfff);
		}
		if (fPages[i].va == 0) {
			fPages[i].pa = page;
			fPages[i].va = ml_io_map((vm_offset_t)page, 0x1000);
			return fPages[i].va == 0 ? 0 : fPages[i].va + (vm_offset_t)(pa & 0xfff);
		}
	}
	return 0;
}

uint32_t
PVRGPU::phys32(uint64_t pa)
{
	vm_offset_t va = ioPage(pa);
	return va ? *(volatile uint32_t *)va : 0xdeadd00d;
}

static inline void
phys32w(vm_offset_t va, uint32_t v)
{
	*(volatile uint32_t *)va = v;
	__builtin_arm_dsb(0xf);
}

bool
PVRGPU::waitBits(int r, uint32_t off, uint32_t mask, uint32_t want, uint32_t us)
{
	for (uint32_t i = 0; i <= us; i++) {
		if ((rd(r, off) & mask) == want) {
			return true;
		}
		IODelay(1);
	}
	return false;
}

void
PVRGPU::dumpState(const char *when)
{
	IOLog("PVR: %s: MFG0/1/2 PWR_CON %08x %08x %08x, PWR_STATUS %08x/%08x, BUCK_ISO %08x, CLK_CFG %08x, "
	    "MFGPLL CON0 %08x CON1 %08x, IFR MD0 en %08x EMISYS0 en %08x; RPC MFG1 %08x SLP_PROT en %08x sta %08x\n", when,
	    rd(R_SPM, SPM_MFG0_PWR_CON), rd(R_SPM, SPM_MFG1_PWR_CON), rd(R_SPM, SPM_MFG2_PWR_CON),
	    rd(R_SPM, SPM_PWR_STATUS), rd(R_SPM, SPM_PWR_STATUS_2ND), rd(R_SPM, SPM_SOC_BUCK_ISO_CON),
	    rd(R_RPC, MFG_RPC_AO_CLK_CFG), rd(R_PLL, MFGPLL_CON0), rd(R_PLL, MFGPLL_CON1),
	    rd(R_IFR, IFR_MD0_EN), rd(R_IFR, IFR_EMISYS0_EN), rd(R_RPC, 0x1070), rd(R_RPC, 0x1040), rd(R_RPC, 0x1048));
}

/* VGPU (MT6363 VBUCK5): report it; enable it only when allowed and its voltage setting is already sane. */
bool
PVRGPU::vgpu(bool allowEnable)
{
	uint8_t en = 0, vosel = 0;
	int e1 = mtk_spmi_read(SPMI_SID_MT6363, MT6363_VBUCK5_EN, &en);
	int e2 = mtk_spmi_read(SPMI_SID_MT6363, MT6363_VBUCK5_VOSEL, &vosel);
	if (e1 != 0 || e2 != 0) {
		IOLog("PVR: VGPU (MT6363 VBUCK5): unreadable (SPMI %d/%d; needs the spmi node and mp_spmi=1)\n", e1, e2);
		return false;
	}
	bool on = (en & MT6363_VBUCK5_EN_BIT) != 0;
	IOLog("PVR: VGPU (MT6363 VBUCK5): EN reg 0x%02x (%s), VOSEL 0x%02x = %u uV\n", en, on ? "on" : "off", vosel,
	    VGPU_UV(vosel));
	if (on) {
		return true;
	}
	if (!allowEnable) {
		IOLog("PVR: VGPU is off; mp_pvr=2 would enable it\n");
		return false;
	}
	if (VGPU_UV(vosel) < VGPU_MIN_OK_UV || VGPU_UV(vosel) > VGPU_MAX_OK_UV) {
		IOLog("PVR: VGPU setting outside %u..%u uV: not enabled\n", VGPU_MIN_OK_UV, VGPU_MAX_OK_UV);
		return false;
	}
	int e3 = mtk_spmi_update(SPMI_SID_MT6363, MT6363_VBUCK5_EN, MT6363_VBUCK5_EN_BIT, MT6363_VBUCK5_EN_BIT);
	IODelay(300);   /* regulator-enable-ramp-delay 200 us */
	mtk_spmi_read(SPMI_SID_MT6363, MT6363_VBUCK5_EN, &en);
	IOLog("PVR: VGPU enable: %d, EN reg now 0x%02x\n", e3, en);
	return e3 == 0 && (en & MT6363_VBUCK5_EN_BIT) != 0;
}

/* AOC 2.0: the VGPU SRAM isolation, under SPM hardware semaphore M4. */
bool
PVRGPU::aoc(bool on)
{
	int i;
	for (i = 0; i < 5000; i++) {
		wr(R_SPM, SPM_SEMA_M4, rd(R_SPM, SPM_SEMA_M4) | 1);
		IODelay(10);
		if (rd(R_SPM, SPM_SEMA_M4) & 1) {
			break;
		}
	}
	if (i == 5000) {
		IOLog("PVR: SPM_SEMA_M4 not acquired (%08x)\n", rd(R_SPM, SPM_SEMA_M4));
		return false;
	}
	uint32_t v = rd(R_SPM, SPM_SOC_BUCK_ISO_CON);
	if (on) {
		wr(R_SPM, SPM_SOC_BUCK_ISO_CON, v & ~AOC_VGPU_SRAM_ISO_DIN);
		wr(R_SPM, SPM_SOC_BUCK_ISO_CON, rd(R_SPM, SPM_SOC_BUCK_ISO_CON) & ~AOC_VGPU_SRAM_LATCH_ENB);
	} else {
		wr(R_SPM, SPM_SOC_BUCK_ISO_CON, v | AOC_VGPU_SRAM_LATCH_ENB);
		wr(R_SPM, SPM_SOC_BUCK_ISO_CON, rd(R_SPM, SPM_SOC_BUCK_ISO_CON) | AOC_VGPU_SRAM_ISO_DIN);
	}
	wr(R_SPM, SPM_SEMA_M4, rd(R_SPM, SPM_SEMA_M4) | 1);     /* give it back */
	IODelay(10);
	return true;
}

bool
PVRGPU::mfg1On(void)
{
	uint32_t v = rd(R_SPM, SPM_MFG1_PWR_CON);
	if ((v & PWR_ACK_MASK) == PWR_ACK_MASK && (v & PWR_RST_B) && !(v & PWR_ISO)) {
		IOLog("PVR: MFG1 already on (%08x)\n", v);
		return true;
	}
	v |= PWR_ON;
	wr(R_SPM, SPM_MFG1_PWR_CON, v);
	v |= PWR_ON_2ND;
	wr(R_SPM, SPM_MFG1_PWR_CON, v);
	if (!waitBits(R_SPM, SPM_MFG1_PWR_CON, PWR_ACK_MASK, PWR_ACK_MASK, 1000)) {
		IOLog("PVR: MFG1 power ack timeout (PWR_CON %08x): undoing\n", rd(R_SPM, SPM_MFG1_PWR_CON));
		wr(R_SPM, SPM_MFG1_PWR_CON, rd(R_SPM, SPM_MFG1_PWR_CON) & ~(PWR_ON | PWR_ON_2ND));
		return false;
	}
	IODelay(100);
	v &= ~PWR_CLK_DIS;
	wr(R_SPM, SPM_MFG1_PWR_CON, v);
	v &= ~PWR_ISO;
	wr(R_SPM, SPM_MFG1_PWR_CON, v);
	v |= PWR_RST_B;
	wr(R_SPM, SPM_MFG1_PWR_CON, v);
	v &= ~PWR_SRAM_PDN;
	wr(R_SPM, SPM_MFG1_PWR_CON, v);
	if (!waitBits(R_SPM, SPM_MFG1_PWR_CON, PWR_SRAM_PDN_ACK, 0, 1000)) {
		IOLog("PVR: MFG1 SRAM_PDN_ACK still set (PWR_CON %08x)\n", rd(R_SPM, SPM_MFG1_PWR_CON));
		return false;
	}
	/* bus protection off, in reverse order of the table (steps 4..0); BUS_PROT_IGN: no ack wait */
	wr(R_IFR, IFR_MD0_CLR, 1u << 3);
	wr(R_IFR, IFR_MD0_CLR, 1u << 2);
	wr(R_IFR, IFR_EMISYS0_CLR, 3u << 18);
	wr(R_IFR, IFR_MD0_CLR, 1u << 1);
	wr(R_IFR, IFR_MD0_CLR, 1u << 0);
	IOLog("PVR: MFG1 on (PWR_CON %08x)\n", rd(R_SPM, SPM_MFG1_PWR_CON));
	return true;
}

void
PVRGPU::mfg1Off(void)
{
	/* bus protection back on (set registers are clr - 4), then the domain down, as scpsys_power_off */
	wr(R_IFR, IFR_MD0_CLR - 4, 1u << 0);
	wr(R_IFR, IFR_MD0_CLR - 4, 1u << 1);
	wr(R_IFR, IFR_EMISYS0_CLR - 4, 3u << 18);
	wr(R_IFR, IFR_MD0_CLR - 4, 1u << 2);
	wr(R_IFR, IFR_MD0_CLR - 4, 1u << 3);
	uint32_t v = rd(R_SPM, SPM_MFG1_PWR_CON);
	v |= PWR_SRAM_PDN;
	wr(R_SPM, SPM_MFG1_PWR_CON, v);
	(void)waitBits(R_SPM, SPM_MFG1_PWR_CON, PWR_SRAM_PDN_ACK, PWR_SRAM_PDN_ACK, 1000);
	v |= PWR_ISO;
	wr(R_SPM, SPM_MFG1_PWR_CON, v);
	v &= ~PWR_RST_B;
	wr(R_SPM, SPM_MFG1_PWR_CON, v);
	v |= PWR_CLK_DIS;
	wr(R_SPM, SPM_MFG1_PWR_CON, v);
	v &= ~PWR_ON;
	wr(R_SPM, SPM_MFG1_PWR_CON, v);
	v &= ~PWR_ON_2ND;
	wr(R_SPM, SPM_MFG1_PWR_CON, v);
	(void)waitBits(R_SPM, SPM_MFG1_PWR_CON, PWR_ACK_MASK, 0, 1000);
	IOLog("PVR: MFG1 off (PWR_CON %08x)\n", rd(R_SPM, SPM_MFG1_PWR_CON));
}

/*
 * MFG1 the way GPUEB's __gpufreq_rpc_control does it: through MFG_RPC's own power control register 0x13f91070
 * (same bit layout as SPM PWR_CON; GPUEB's error dump prints it next to SPM 0xebc). After our SPM power-on it reads
 * c0000312: acks set, but ISO, CLK_DIS, SRAM_PDN asserted and RST_B low from MFG_RPC's side.
 */
#define MFG_RPC_MFG1_PWR_CON    0x1070
#define MFG_RPC_SLP_PROT_EN     0x1040          /* write: set (GPUEB writes 0xf, then 0xf0000) */
#define MFG_RPC_SLP_PROT_CLR    0x1044
#define MFG_RPC_SLP_PROT_STA    0x1048          /* 1 = port protected (acked) */

bool
PVRGPU::mfg1OnRpc(void)
{
	uint32_t before = rd(R_RPC, MFG_RPC_MFG1_PWR_CON), v = before;
	v |= PWR_ON;
	wr(R_RPC, MFG_RPC_MFG1_PWR_CON, v);
	bool a1 = waitBits(R_RPC, MFG_RPC_MFG1_PWR_CON, 1u << 30, 1u << 30, 1000);
	v |= PWR_ON_2ND;
	wr(R_RPC, MFG_RPC_MFG1_PWR_CON, v);
	bool a2 = waitBits(R_RPC, MFG_RPC_MFG1_PWR_CON, PWR_ACK_MASK, PWR_ACK_MASK, 5000);
	if (!a2) {
		IOLog("PVR: RPC MFG1: no ack (%08x -> %08x, bit30 %d)\n", before, rd(R_RPC, MFG_RPC_MFG1_PWR_CON), a1);
		return false;
	}
	v &= ~PWR_CLK_DIS;
	wr(R_RPC, MFG_RPC_MFG1_PWR_CON, v);
	v &= ~PWR_ISO;
	wr(R_RPC, MFG_RPC_MFG1_PWR_CON, v);
	v |= PWR_RST_B;
	wr(R_RPC, MFG_RPC_MFG1_PWR_CON, v);
	v &= ~PWR_SRAM_PDN;
	wr(R_RPC, MFG_RPC_MFG1_PWR_CON, v);
	bool sram = waitBits(R_RPC, MFG_RPC_MFG1_PWR_CON, PWR_SRAM_PDN_ACK, 0, 5000);
	wr(R_IFR, IFR_EMISYS0_CLR, 3u << 18);
	slpProtRelease();
	IOLog("PVR: RPC MFG1: %08x -> %08x (sram ack %s), SPM MFG1 %08x, EMISYS0 en %08x sta %08x\n", before,
	    rd(R_RPC, MFG_RPC_MFG1_PWR_CON), sram ? "ok" : "TIMEOUT", rd(R_SPM, SPM_MFG1_PWR_CON),
	    rd(R_IFR, IFR_EMISYS0_EN), rd(R_IFR, IFR_EMISYS0_EN + 0xc));
	return true;
}

/* Sleep protection off as GPUEB: upper half (16..19) first, then 0..3; then watch the status for up to 1 ms. */
void
PVRGPU::slpProtRelease(void)
{
	uint32_t en = rd(R_RPC, MFG_RPC_SLP_PROT_EN), sta = rd(R_RPC, MFG_RPC_SLP_PROT_STA);
	wr(R_RPC, MFG_RPC_SLP_PROT_CLR, 0x000f0000);
	wr(R_RPC, MFG_RPC_SLP_PROT_CLR, 0x0000000f);
	bool clear = waitBits(R_RPC, MFG_RPC_SLP_PROT_STA, 0x000f000f, 0, 1000);
	IOLog("PVR: slp-prot release: en %08x sta %08x -> en %08x sta %08x%s\n", en, sta, rd(R_RPC, MFG_RPC_SLP_PROT_EN),
	    rd(R_RPC, MFG_RPC_SLP_PROT_STA), clear ? " (all ports released)" : " (ports still protected)");
}

/* Protect and release again with GPUEB's full handshake (its power-off half, then the power-on half). */
void
PVRGPU::slpProtCycle(void)
{
	wr(R_RPC, MFG_RPC_SLP_PROT_EN, 0x0000000f);
	bool lo = waitBits(R_RPC, MFG_RPC_SLP_PROT_STA, 0xf, 0xf, 5000);
	wr(R_RPC, MFG_RPC_SLP_PROT_EN, 0x000f0000);
	bool hi = waitBits(R_RPC, MFG_RPC_SLP_PROT_STA, 0xf0000, 0xf0000, 5000);
	IOLog("PVR: slp-prot set: ack lo %d hi %d, en %08x sta %08x\n", lo, hi, rd(R_RPC, MFG_RPC_SLP_PROT_EN),
	    rd(R_RPC, MFG_RPC_SLP_PROT_STA));
	slpProtRelease();
}

/* GPUEB power-on steps 5 (HWAPM) and 7 (transaction merger "light"), values from its firmware. */
void
PVRGPU::hwapmOn(void)
{
	static const uint32_t v[10] = { 0x01a80000, 0x00080010, 0x00100008, 0x00b800c8, 0x00b000c0, 0x00c000c8,
		0x00b000b8, 0x00d000d0, 0x00d000d0, 0x00d00000 };
	for (int i = 0; i < 10; i++) {
		wr(R_TOP, 0xc10 + 4 * i, v[i]);
	}
	wr(R_TOP, 0xc00, 0x9004001b);
	wr(R_TOP, 0xc00, 0x8004001b);
	wr(R_TOP, 0x8a0, 0x1818f783);
	wr(R_TOP, 0x8b0, 0x1818f783);
	IODelay(100);
	IOLog("PVR: HWAPM on: MFG_TOP c00 %08x, merger %08x; MFG2 PWR_CON %08x\n", rd(R_TOP, 0xc00), rd(R_TOP, 0x8a0),
	    rd(R_SPM, SPM_MFG2_PWR_CON));
}

/*
 * SPMI PMIF MPU (stock DT spmi_pmif_mpu@1c804900, "mediatek,mt6895-spmi_pmif_mpu"; stock spmi-mtk-mpu.ko): it
 * filters PMIC register writes per PMIF channel. Register 0x9b0 = PMIC_ALL_RGN_EN (one bit per protected region;
 * the stock driver ORs in DT's 0x60401 and then writes 1 to 0x900, which looks like a lock), "disable" in the DT
 * makes it write 0 ("Disable PMIF MPU"). GPUEB scales VGPU through its own PMIF channel, so a region holding
 * MT6363 0x251 for GPUEB would explain why the AP's VOSEL write is dropped while the EN write (0x240) lands.
 */
#define PMIF_MPU_PA             0x1c804900ull
bool
PVRGPU::pmifMpuOff(void)
{
	vm_offset_t m = ioPage(PMIF_MPU_PA);
	if (m == 0) {
		return false;
	}
	volatile uint32_t *r = (volatile uint32_t *)m;
	IOLog("PVR: PMIF MPU: 900 %08x 9b0 (RGN_EN) %08x; 904.. %08x %08x %08x %08x %08x %08x %08x %08x\n", r[0],
	    r[0xb0 / 4], r[1], r[2], r[3], r[4], r[5], r[6], r[7], r[8]);
	uint32_t was = r[0xb0 / 4];
	phys32w(m + 0xb0, 0);
	IOLog("PVR: PMIF MPU: RGN_EN %08x -> wrote 0 -> %08x%s\n", was, r[0xb0 / 4],
	    r[0xb0 / 4] == 0 ? "" : " (locked)");
	return was != 0 && r[0xb0 / 4] == 0;
}

/*
 * GPUEB mailbox (stock DT gpueb@13c00000 and gpueb_ipi.c / mtk-mbox): one mbox, 0xa0 slots of 4 bytes at
 * 0x13c5fd80; send pins first, in send_table order, each msg_size slots, then the receive pins. IPI_ID_GPUFREQ
 * is pin 1: send slots 4..11, receive slots 54..61 (8 words, struct gpufreq_ipi_data: cmd, target, union).
 * AP -> GPUEB: write the slots, write 1 << pin to 0x13c62004 (set); 0x13c62000 shows it pending until GPUEB takes
 * it. GPUEB -> AP: 0x13c62078 bit (pin) set; read the slots, write the bit to 0x13c62074 (clear).
 */
#define EB_MBOX_PA              0x13c5fd80ull
#define EB_SEND_STA_PA          0x13c62000ull
#define EB_SET_PA               0x13c62004ull
#define EB_CLR_PA               0x13c62074ull
#define EB_RECV_STA_PA          0x13c62078ull
#define EB_PIN_GPUFREQ          1u
#define EB_SEND_OFS             4u
#define EB_RECV_OFS             54u

bool
PVRGPU::ebIpi(const uint32_t msg[8], uint32_t reply[8], uint32_t timeoutUs)
{
	vm_offset_t mb = ioPage(EB_MBOX_PA), send = ioPage(EB_SEND_STA_PA), set = ioPage(EB_SET_PA);
	vm_offset_t clr = ioPage(EB_CLR_PA), recv = ioPage(EB_RECV_STA_PA);
	if (!mb || !send || !set || !clr || !recv) {
		return false;
	}
	volatile uint32_t *slot = (volatile uint32_t *)mb;
	const uint32_t bit = 1u << EB_PIN_GPUFREQ;
	if (*(volatile uint32_t *)recv & bit) {                 /* a stale reply */
		phys32w(clr, bit);
	}
	for (int i = 0; i < 8; i++) {
		slot[EB_SEND_OFS + i] = msg[i];
	}
	__builtin_arm_dsb(0xf);
	phys32w(set, bit);
	uint32_t t, taken = 0;
	for (t = 0; t < timeoutUs; t += 10) {
		if (!taken && !(*(volatile uint32_t *)send & bit)) {
			taken = t + 1;
		}
		if (*(volatile uint32_t *)recv & bit) {
			break;
		}
		IODelay(10);
	}
	bool got = t < timeoutUs;
	for (int i = 0; i < 8; i++) {
		reply[i] = slot[EB_RECV_OFS + i];
	}
	if (got) {
		phys32w(clr, bit);
	}
	IOLog("PVR: GPUEB IPI cmd %u: %s after %u us (taken %s), reply %08x %08x %08x %08x; send sta %08x recv sta %08x\n",
	    msg[0], got ? "reply" : "NO REPLY", t, taken ? "yes" : "no", reply[0], reply[1], reply[2], reply[3],
	    *(volatile uint32_t *)send, *(volatile uint32_t *)recv);
	return got;
}

bool
PVRGPU::ebPowerOn(void)
{
	IOLog("PVR: GPUEB: SRAM[0] %08x, mbox send sta %08x recv sta %08x\n", phys32(0x13c40000ull),
	    phys32(EB_SEND_STA_PA), phys32(EB_RECV_STA_PA));
	/* the shared status/debug memory gpufreq_v2.c gives it (MEM_ID_GPUFREQ, 4 KiB in stock; status >= 0x158) */
	fEbMem = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task,
	    kIODirectionInOut | kIOMemoryPhysicallyContiguous, 0x2000, 0x00000000fffff000ull);
	if (fEbMem == NULL) {
		return false;
	}
	IOByteCount len = 0;
	uint64_t pa = fEbMem->getPhysicalSegment(0, &len, kIOMemoryMapperNone);
	uint32_t *va = (uint32_t *)fEbMem->getBytesNoCopy();
	bzero(va, 0x2000);
	pvrCache(va, 0x2000);
	uint32_t msg[8] = { 0, 0, (uint32_t)pa, (uint32_t)(pa >> 32), (uint32_t)(pa + 0x1000),
		(uint32_t)((pa + 0x1000) >> 32), 0x1000, 0x1000 };
	uint32_t rep[8];
	IOLog("PVR: GPUEB shared memory at %llx (status) / %llx (debug)\n", pa, pa + 0x1000);
	if (!ebIpi(msg, rep, 200000)) {
		IOLog("PVR: GPUEB does not answer: not running, or a different protocol\n");
		return false;
	}
	uint32_t pwr[8] = { 6, 0, 1, 0, 0, 0, 0, 0 };          /* CMD_POWER_CONTROL, POWER_ON */
	bool ok = ebIpi(pwr, rep, 500000);
	pvrCache(va, 64);
	IOLog("PVR: GPUEB power on: %s, return %d; shared status: opp %d, fgpu %u, vgpu %u, vsram %u; SPM MFG1 %08x RPC "
	    "MFG1 %08x\n", ok ? "answered" : "NO REPLY", (int)rep[2], (int)va[0], va[4], va[6], va[8],
	    rd(R_SPM, SPM_MFG1_PWR_CON), rd(R_RPC, MFG_RPC_MFG1_PWR_CON));
	return ok && (rd(R_SPM, SPM_MFG1_PWR_CON) & PWR_ACK_MASK) == PWR_ACK_MASK;
}

/*
 * The registers GPUEB's own error dump prints when its RPC control times out, plus the EMI / MIU MPU violation
 * registers of the stock DT (emimpu@10226000 dump = 0x1f0 0x1f8 0x1fc; miu_mpu@10352000 dump 0x1c0..) and the
 * GPU's AXI view. Read only once, at the end, from pages Linux reads at EL1 non-secure as well.
 */
void
PVRGPU::diagDump(const char *when)
{
	IOLog("PVR: diag %s: RPC 1040 %08x 1048 %08x 1070 %08x; SPM ebc %08x; IFR c60 %08x c6c %08x ca0 %08x cac %08x\n",
	    when, rd(R_RPC, 0x1040), rd(R_RPC, 0x1048), rd(R_RPC, 0x1070), rd(R_SPM, SPM_MFG1_PWR_CON), rd(R_IFR, 0xc60),
	    rd(R_IFR, 0xc6c), rd(R_IFR, 0xca0), rd(R_IFR, 0xcac));
	IOLog("PVR: diag %s: NTH_EMICFG 82c %08x 830 %08x, AO_MEM 228 %08x 22c %08x, EMI CEN 1f0 %08x 1f8 %08x 1fc %08x\n",
	    when, phys32(0x1021c82cull), phys32(0x1021c830ull), phys32(0x10270228ull), phys32(0x1027022cull),
	    phys32(0x102191f0ull), phys32(0x102191f8ull), phys32(0x102191fcull));
	IOLog("PVR: diag %s: MIU MPU 1c0.. %08x %08x %08x %08x %08x %08x %08x %08x, MIU KP 200.. %08x %08x %08x %08x; "
	    "RGX SOC_AXI %08x ACE_CTRL %08x\n", when, phys32(0x103521c0ull), phys32(0x103521c4ull), phys32(0x103521c8ull),
	    phys32(0x103521ccull), phys32(0x103521d0ull), phys32(0x103521d4ull), phys32(0x103521d8ull),
	    phys32(0x103521dcull), phys32(0x10350200ull), phys32(0x10350204ull), phys32(0x10350208ull),
	    phys32(0x1035020cull), rd(R_RGX, 0xe338), rd(R_RGX, 0xe320));
}

/*
 * The lowest signed-off OPP of gpufreq_mt6855.h's g_default_gpu table (index 36): 390 MHz, VGPU 0.625 V,
 * VSRAM 0.75 V (VSRAM_LEVEL_0), posdiv /4. (480 MHz, LK's PLL setting, needs 0.6375 V: never run it at LK's 0.60 V.)
 * Order as __gpufreq_generic_scale_gpu: voltage up first, then the frequency.
 * PCW = ((MHz * 4) << 14) / 26 MHz (__gpufreq_calculate_pcw): 390 MHz -> 0xf0000. CON1 = 1 << 31 (SDM_PCW_CHG) |
 * posdiv 2 << 24 | PCW, written while the core mux is on the sub clock, 20 us to settle (non-FHCTL path).
 * VSRAM (MT6369 VSRAM_CORE, VOSEL 0x1b3e[6:0], 0.4 V + 6.25 mV/step) is shared with the SoC: only checked here.
 */
#define OPP_KHZ                 390000
#define OPP_VGPU_VOSEL          100                     /* 0.625 V */
#define OPP_VSRAM_MIN_UV        750000
#define OPP_POSDIV              2                       /* /4 */
#define OPP_PCW                 ((((OPP_KHZ / 100) * (1u << OPP_POSDIV)) << 14) / 26 + 5) / 10
#define MT6369_VSRAM_CORE_VOSEL 0x1b3e

bool
PVRGPU::clockOn(void)
{
	uint8_t vs = 0, vg = 0;
	if (mtk_spmi_read(SPMI_SID_MT6369, MT6369_VSRAM_CORE_VOSEL, &vs) != 0) {
		IOLog("PVR: VSRAM unreadable: clock stays on the sub source\n");
		return false;
	}
	uint32_t vsramUv = 400000 + (vs & 0x7f) * 6250;
	if (vsramUv < OPP_VSRAM_MIN_UV) {
		IOLog("PVR: VSRAM %u uV < %u: clock stays on the sub source\n", vsramUv, OPP_VSRAM_MIN_UV);
		return false;
	}
	int e = mtk_spmi_write(SPMI_SID_MT6363, MT6363_VBUCK5_VOSEL, OPP_VGPU_VOSEL);
	IODelay(1000);  /* 25 mV up: a few us at the buck's slew rate */
	mtk_spmi_read(SPMI_SID_MT6363, MT6363_VBUCK5_VOSEL, &vg);
	if (vg != OPP_VGPU_VOSEL && pmifMpuOff()) {
		/* the write was dropped: try again with the PMIF MPU regions off */
		e = mtk_spmi_write(SPMI_SID_MT6363, MT6363_VBUCK5_VOSEL, OPP_VGPU_VOSEL);
		IODelay(1000);
		mtk_spmi_read(SPMI_SID_MT6363, MT6363_VBUCK5_VOSEL, &vg);
		IOLog("PVR: VGPU VOSEL with the PMIF MPU off: write %d, reads 0x%02x (%s)\n", e, vg,
		    vg == OPP_VGPU_VOSEL ? "STICKS: the PMIF MPU was the lock" : "still dropped");
	}
	uint32_t con1 = 0x80000000u | (OPP_POSDIV << 24) | OPP_PCW;
	if (vg != OPP_VGPU_VOSEL) {
		/*
		 * 25 Nov 2026: the AP's write to 0x251 does not stick (reads back 0x60 = 0.60 V). Then run below the table
		 * instead: 200 MHz (posdiv /16, VCO 3.2 GHz, PCW 0x1ec4ec), half the lowest OPP's frequency at 25 mV less.
		 */
		if (vg != 0x60) {
			IOLog("PVR: VGPU VOSEL write %d, reads 0x%02x: clock stays on the sub source\n", e, vg);
			return false;
		}
		IOLog("PVR: VGPU VOSEL write %d, stays 0x%02x (0.60 V): MFGPLL at 200 MHz instead of OPP 36\n", e, vg);
		con1 = 0x80000000u | (4u << 24) | 0x1ec4ec;
	}
	wr(R_RPC, MFG_RPC_AO_CLK_CFG, rd(R_RPC, MFG_RPC_AO_CLK_CFG) & ~CKMUX_SEL_REF_CORE);
	if (!(rd(R_PLL, MFGPLL_CON0) & 1)) {
		wr(R_PLL, MFGPLL_CON3, rd(R_PLL, MFGPLL_CON3) | 1);
		IODelay(1);
		wr(R_PLL, MFGPLL_CON3, rd(R_PLL, MFGPLL_CON3) & ~2u);
		IODelay(1);
		wr(R_PLL, MFGPLL_CON1, con1);
		wr(R_PLL, MFGPLL_CON0, rd(R_PLL, MFGPLL_CON0) | 1);
	} else {
		wr(R_PLL, MFGPLL_CON1, con1);
	}
	IODelay(20);
	wr(R_RPC, MFG_RPC_AO_CLK_CFG, rd(R_RPC, MFG_RPC_AO_CLK_CFG) | CKMUX_SEL_REF_PARK);
	wr(R_RPC, MFG_RPC_AO_CLK_CFG, rd(R_RPC, MFG_RPC_AO_CLK_CFG) | CKMUX_SEL_REF_CORE);
	uint32_t c1 = rd(R_PLL, MFGPLL_CON1);
	uint32_t khz = (uint32_t)((26000ull * (c1 & 0x3fffff) >> 14) >> ((c1 >> 24) & 7));
	fClockKhz = khz;
	IOLog("PVR: clock: VGPU VOSEL 0x%02x (%u uV), VSRAM %u uV, MFGPLL %u kHz (CON0 %08x CON1 %08x CON3 %08x), "
	    "CLK_CFG %08x\n", vg, VGPU_UV(vg), vsramUv, khz, rd(R_PLL, MFGPLL_CON0), c1, rd(R_PLL, MFGPLL_CON3),
	    rd(R_RPC, MFG_RPC_AO_CLK_CFG));
	return true;
}

/*
 * Firmware memory and the GPU's DMA, step 1: does a META slave-port access reach our RAM?
 * As the DDK's RGXFabricCoherencyTest (services/server/devices/volcanic/rgxlayer_impl.c) and RGXStart
 * (volcanic/rgxstartstop.c), from Imagination's DDK m1.15RTM26133109 (Dual MIT/GPLv2; register and table
 * layouts from hwdefs/volcanic/km/rgx_cr_defs_km.h, rgxmmudefs_km.h, include/rgx_meta.h, rgx_heap_firmware.h):
 *   - one GPU MMU (v4, 4 KiB pages) context: PC (1024 x 32-bit, PD address >> 12 << 4 | valid), PD (512 x 64-bit,
 *     PT address | 4 KiB size | valid), PT (512 x 64-bit, page address | valid); VA bits 39:30 / 29:21 / 20:12;
 *     RGX_CR_MMU_CBASE_MAPPING_CONTEXT 0xe140 = context, RGX_CR_MMU_CBASE_MAPPING 0xe148 = PC address >> 12,
 *     for the FW contexts 0 (FWPRIV) and 7 (FWIF);
 *   - the FW heap's bootloader window: META address 0x40000000 (| 0x80000000 = uncached) is segment 6 of META's
 *     segment MMU, out address RGXFW_BOOTLDR_DEVV_ADDR 0xe1c0000000 (RGX_FIRMWARE_RAW_HEAP_BASE), top bits
 *     RGXFW_SEGMMU_OUTADDR_TOP_VIVT_SLC(pers, slc_policy, ctx) = pers << 52 | ctx << 44 | slc_policy << 40;
 *     META_CR_MMCU_SEGMENTn_BASE/LIMIT/OUTA0/OUTA1(n) = 0x04850000 + 0x10 n + 0/4/8/c;
 *   - META registers and memory through the slave port (META_REGISTER_UNPACKED_ACCESSES): MSLVCTRL0 0x3080
 *     (address | 1 = read), MSLVCTRL1 0x30c0 (READY bit 24, GBLPORT_IDLE bit 26), MSLVDATAX 0x3000 (read data),
 *     MSLVDATAT 0x3040 (write data).
 * The CPU writes a word, META reads it; META writes a word, the CPU reads it (caches cleaned/invalidated to PoC).
 */
#define RGX_CR_MTS_GARTEN_WRAPPER_CONFIG 0x0b50
#define RGX_CR_META_BOOT                0x0bf8
#define RGX_CR_MMU_CBASE_MAPPING_CONTEXT 0xe140
#define RGX_CR_MMU_CBASE_MAPPING        0xe148
#define RGX_CR_MMU_FAULT_STATUS1        0xe150
#define RGX_CR_MMU_FAULT_STATUS2        0xe158
#define RGX_CR_MMU_FAULT_STATUS_META    0xe160
#define RGX_CR_MMU_STATUS               0xe170
#define RGX_CR_ACE_CTRL                 0xe320
#define SP_DATAX                        0x3000
#define SP_DATAT                        0x3040
#define SP_CTRL0                        0x3080
#define SP_CTRL1                        0x30c0
#define SP_READY                        ((1u << 24) | (1u << 26))
#define META_CR_SYSC_JTAG_THREAD        0x04830030
#define META_CR_MMCU_SEG_BASE(n)        (0x04850000u + 0x10u * (n))
#define META_CR_MMCU_SEG_LIMIT(n)       (0x04850004u + 0x10u * (n))
#define META_CR_MMCU_SEG_OUTA0(n)       (0x04850008u + 0x10u * (n))
#define META_CR_MMCU_SEG_OUTA1(n)       (0x0485000cu + 0x10u * (n))
#define FW_HEAP_VA                      0xe1c0000000ull
#define FW_META_UNCACHED                0xc0000000u      /* 0x40000000 | global (uncached) range */
#define SEG_TOP(pers, slc, ctx)         ((uint64_t)(pers) << 52 | (uint64_t)(ctx) << 44 | (uint64_t)(slc) << 40)

static void
pvrCache(const void *p, uint64_t len)
{
	uintptr_t end = (uintptr_t)p + len;
	for (uintptr_t line = (uintptr_t)p & ~(uintptr_t)63; line < end; line += 64) {
		__asm__ volatile ("dc civac, %0" : : "r"(line) : "memory");
	}
	__asm__ volatile ("dsb sy" : : : "memory");
}

bool
PVRGPU::spWait(void)
{
	return waitBits(R_RGX, SP_CTRL1, SP_READY, SP_READY, 1000);
}

bool
PVRGPU::metaRead(uint32_t addr, uint32_t *v)
{
	if (!spWait()) {
		return false;
	}
	wr(R_RGX, SP_CTRL0, addr | 1);
	(void)rd(R_RGX, SP_CTRL0);
	if (!spWait()) {
		return false;
	}
	*v = rd(R_RGX, SP_DATAX);
	return true;
}

bool
PVRGPU::metaWrite(uint32_t addr, uint32_t v)
{
	if (!spWait()) {
		return false;
	}
	wr(R_RGX, SP_CTRL0, addr);
	wr(R_RGX, SP_DATAT, v);
	return spWait();
}

/* The test memory: GPU MMU tables, a data page at +0x4000, 256 KiB at +0x10000 (SLC eviction). Allocated once. */
bool
PVRGPU::dmaSetup(void)
{
	const uint64_t size = 0x50000;
	if (fFwMem != NULL) {
		return true;
	}
	fFwMem = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task,
	    kIODirectionInOut | kIOMemoryPhysicallyContiguous, size, 0x000000fffffff000ull);
	if (fFwMem == NULL) {
		IOLog("PVR: fw: no memory\n");
		return false;
	}
	IOByteCount len = 0;
	fFwPA = fFwMem->getPhysicalSegment(0, &len, kIOMemoryMapperNone);
	fFwVA = (uint8_t *)fFwMem->getBytesNoCopy();
	if (fFwPA == 0 || len < size) {
		IOLog("PVR: fw: memory not contiguous (pa %llx len %llx)\n", fFwPA, (uint64_t)len);
		fFwMem->release();
		fFwMem = NULL;
		return false;
	}
	bzero(fFwVA, size);
	uint32_t *pc = (uint32_t *)fFwVA;
	uint64_t *pd = (uint64_t *)(fFwVA + 0x1000), *pt = (uint64_t *)(fFwVA + 0x2000);
	uint64_t pa = fFwPA;
	pc[(FW_HEAP_VA >> 30) & 0x3ff] = (uint32_t)(((pa + 0x1000) >> 12) << 4) | 1;
	pd[(FW_HEAP_VA >> 21) & 0x1ff] = (pa + 0x2000) | 1;
	/* PTE: page | CC (bit 2, cache-coherent: the DDK maps all FW memory coherent) | valid */
	pt[(FW_HEAP_VA >> 12) & 0x1ff] = (pa + 0x4000) | 4 | 1;
	for (uint32_t i = 0; i < 64; i++) {                     /* VA + 64 KiB.. -> pa + 0x10000.. */
		pt[((FW_HEAP_VA >> 12) & 0x1ff) + 16 + i] = (pa + 0x10000 + 0x1000ull * i) | 4 | 1;
	}
	pvrCache(fFwVA, size);
	IOLog("PVR: fw: tables at %llx (PC[%u] %08x), data page %llx, 256 KiB at %llx\n", pa,
	    (unsigned)((FW_HEAP_VA >> 30) & 0x3ff), pc[(FW_HEAP_VA >> 30) & 0x3ff], pa + 0x4000, pa + 0x10000);
	return true;
}

/*
 * One GPU memory test (the DDK's RGXFabricCoherencyTest idea), from a fresh GPU reset each time: META out of
 * reset in slave mode, the MMU on our tables, then through META's segment 6 (0x40000000 -> FW heap VA, the
 * reset default policy: SLC cached): a read of our word, a word write, a 128-byte burst, and one word in each
 * 128-byte line of 256 KiB (twice the SLC, so lines must be evicted to DRAM). Returns 1 if any GPU write reached
 * DRAM, 0 if none did, -1 if the GPU could not even read (slave port or MMU fetch stuck).
 */
int
PVRGPU::dmaProbe(const char *tag)
{
	if (!dmaSetup()) {
		return -1;
	}
	volatile uint32_t *data = (volatile uint32_t *)(fFwVA + 0x4000);
	volatile uint32_t *big = (volatile uint32_t *)(fFwVA + 0x10000);
	bzero((void *)data, 0x1000);
	bzero((void *)big, 0x40000);
	data[0] = 0xc0ffee01;
	pvrCache((const void *)data, 0x1000);
	pvrCache((const void *)big, 0x40000);

	wr(R_RGX, RGX_CR_SYS_BUS_SECURE, 0);
	if (!fAceRead) {
		fAceReset = rgx64(RGX_CR_ACE_CTRL);
		fAce = 0xf00 | 0xf0 | (0xfull << 15) | 2;       /* the DDK's RGXInitAXIACE value */
		fAceRead = true;
	}
	resetSequence();                                        /* leaves only GARTEN (META) in reset */
	wr(R_RGX, RGX_CR_META_BOOT, 0);                         /* slave boot */
	wr64(RGX_CR_MTS_GARTEN_WRAPPER_CONFIG, 0);              /* IDLE_CTRL_META */
	wr64(RGX_CR_ACE_CTRL, fAce);
	static const uint32_t ctxs[2] = { 0, 7 };
	for (int i = 0; i < 2; i++) {
		wr(R_RGX, RGX_CR_MMU_CBASE_MAPPING_CONTEXT, ctxs[i]);
		(void)rd(R_RGX, RGX_CR_MMU_CBASE_MAPPING_CONTEXT);
		wr(R_RGX, RGX_CR_MMU_CBASE_MAPPING, (uint32_t)(fFwPA >> 12));
	}
	IODelay(1);
	wr64(RGX_CR_SOFT_RESET, 0);                             /* DeassertMetaReset */
	(void)rgx64(RGX_CR_SOFT_RESET);
	IODelay(1);

	uint32_t v = 0, seg0 = 0;
	bool ok = metaWrite(META_CR_SYSC_JTAG_THREAD, 4);
	ok = metaRead(META_CR_MMCU_SEG_BASE(6), &seg0) && ok;
	if (ok && (seg0 & 0x7ffff000) != 0x40000000) {
		ok = metaWrite(META_CR_MMCU_SEG_BASE(6), 0x40000000u | 0xf02) && ok;   /* all threads, writable */
		ok = metaWrite(META_CR_MMCU_SEG_LIMIT(6), 0x1ffff000u - 1) && ok;
		/* out address: low word VA 31:0, high word = top bits | VA 39:32 (0x003000e1, the LK/reset default seen) */
		ok = metaWrite(META_CR_MMCU_SEG_OUTA0(6), (uint32_t)FW_HEAP_VA) && ok;
		ok = metaWrite(META_CR_MMCU_SEG_OUTA1(6), (uint32_t)((SEG_TOP(3, 0, 0) | FW_HEAP_VA) >> 32)) && ok;
	}
	bool r = ok && metaRead(FW_META_UNCACHED, &v);
	bool readOk = r && v == 0xc0ffee01;
	uint32_t back = 0, burst = 0, landed = 0;
	bool w = false;
	if (readOk) {
		w = metaWrite(FW_META_UNCACHED + 4, 0x600df00d);
		(void)metaRead(FW_META_UNCACHED + 4, &back);
		for (uint32_t i = 0; i < 32 && w; i++) {
			w = metaWrite(FW_META_UNCACHED + 0x80 + 4 * i, 0xb0000000 | i);
		}
		for (uint32_t k = 0; k < fSweepN && w; k++) {    /* sweep pages: VA + 0x80000 + 4 KiB k, 128 bytes each */
			for (uint32_t i = 0; i < 32 && w; i++) {
				w = metaWrite(FW_META_UNCACHED + 0x80000 + 0x1000 * k + 4 * i, 0x5e000000 | k << 8 | i);
			}
		}
		for (uint32_t i = 0; i < 0x40000 / 128 && w; i++) {
			w = metaWrite(FW_META_UNCACHED + 0x10000 + 128 * i, 0xe0000000 | i);
		}
		IODelay(1000);
		pvrCache((const void *)data, 0x1000);
		pvrCache((const void *)big, 0x40000);
		for (uint32_t i = 0; i < 32; i++) {
			burst += data[32 + i] == (0xb0000000 | i);
		}
		for (uint32_t i = 0; i < 0x40000 / 128; i++) {
			landed += big[32 * i] == (0xe0000000 | i);
		}
	}
	if (fSweepN && readOk) {
		char line[200];
		int o = 0;
		for (uint32_t k = 0; k < fSweepN; k++) {
			pvrCache((const void *)fSweepVA[k], 128);
			uint32_t ok32 = 0;
			for (uint32_t i = 0; i < 32; i++) {
				ok32 += fSweepVA[k][i] == (0x5e000000 | k << 8 | i);
			}
			o += snprintf(line + o, sizeof(line) - o, " %llx:%u", fSweepPA[k], ok32);
		}
		IOLog("PVR: sweep %s: page:words landed of 32 =%s\n", tag, line);
	}
	IOLog("PVR: rgx bus %s: SLC_STATUS1 %016llx STATUS2 %016llx IDLE %08x JONES_IDLE %08x BIF_OUT_RD %08x WR_STALL %08x "
	    "%08x SLC_DBG %08x FAULT_STOP %08x MSLVCTRL1 %08x\n", tag, rgx64(0xe210), rgx64(0xe218), rd(R_RGX, 0xe230),
	    rd(R_RGX, 0x8328), rd(R_RGX, 0xf098), rd(R_RGX, 0x60c0), rd(R_RGX, 0x60e8), rd(R_RGX, 0xe260), rd(R_RGX, 0xe240),
	    rd(R_RGX, SP_CTRL1));
	bool word = data[1] == 0x600df00d;
	int res = !readOk ? -1 : (word || burst || landed) ? 1 : 0;
	IOLog("PVR: test %s: GPU read %s %08x; write %s, META reads back %08x, DRAM word %08x, burst %u/32, evicted "
	    "%u/2048; MMU_STATUS %llx FAULT1 %llx META %llx -> %s\n", tag, r ? "ok" : "TIMEOUT", v, w ? "issued" : "TIMEOUT",
	    back, data[1], burst, landed, rgx64(RGX_CR_MMU_STATUS), rgx64(RGX_CR_MMU_FAULT_STATUS1),
	    rgx64(RGX_CR_MMU_FAULT_STATUS_META), res > 0 ? "PASS" : res == 0 ? "FAIL (writes lost)" : "FAIL (no read)");
	return res;
}

/*
 * mp_pvr>=5: the candidate fixes for "GPU writes never reach DRAM", cumulative, the DMA test after each one; stops
 * at the first that passes. Order: cheapest and most likely first (analysis in mapple/gpu/powervr/PLAN.md section 7).
 */
void
PVRGPU::writeLadder(void)
{
	static const char *const names[] = {
		"0 as is (SPM MFG1, slp-prot cleared at once, SMC bus secure)",
		"1 slp-prot handshake again, GPUEB order (set 0xf, 0xf0000 with acks; clear 0xf0000, then 0xf)",
		"2 MFG1 through MFG_RPC 0x13f91070 (GPUEB __gpufreq_rpc_control) + EMISYS0 + slp-prot release",
		"3 HWAPM + merger light (GPUEB power-on steps 5, 7)",
		"4 ACE_CTRL at its reset value",
		"5 ACE_CTRL 0",
	};
	int res = -1, n;
	for (n = 0; n < (int)(sizeof(names) / sizeof(names[0])); n++) {
		IOLog("PVR: ladder %s\n", names[n]);
		switch (n) {
		case 1: slpProtCycle(); break;
		case 2: (void)mfg1OnRpc(); break;
		case 3: hwapmOn(); break;
		case 4: fAce = fAceReset; IOLog("PVR: ACE_CTRL reset value %llx\n", fAceReset); break;
		case 5: fAce = 0; break;
		default: break;
		}
		res = dmaProbe(names[n]);
		if (res > 0) {
			break;
		}
	}
	if (res > 0) {
		IOLog("PVR: RESULT: GPU writes reach DRAM after ladder step %s\n", names[n]);
	} else {
		IOLog("PVR: RESULT: GPU writes still lost after every ladder step (last test %d)\n", res);
	}
	diagDump(res > 0 ? "pass" : "fail");
}

/*
 * After MFG1: what __gpufreq_power_control does next on the AP path (gpufreq_mt6855.c, facts only):
 *   HW DCM: MFG_DCM_CON_0 0x13fbf010 bits 5:0 set, 6 clear, 15 set; MFG_ASYNC_CON 0x020 bits 23, 25 set;
 *           MFG_GLOBAL_CON 0x0b0 bits 8, 10, 21 clear, 13, 14 set; MFG_RPC_AO_CLK_CFG 0x13f91034 bit 0 clear;
 *   transaction merger "light": 0x8a0 = 0x8b0 = 0x1818f783, 0x700 = 0, 0x704 = 0x708 = 0xa0000020,
 *           0x70c = 0x00400400, 0x710..0x724 = 0;
 *   gpu_set_rgx_bus_secure() (in the stock gpueb.ko): SMC 0xc2000530 (MediaTek SiP) with x1 = 1.
 * (HWAPM, the shader-core MTCMOS automation at MFG_TOP 0xc00.., is left off: MFG2 stays down.)
 * And one step the AP path does not have (GPUEB does it on the stock phone): the GPU's sleep protection in
 * MFG_RPC, "MFG_GPU_EB_SPM_RPC_SLP_PROT" (gpufreq_mt6855.c dumps its status 0x13f91048). LK leaves its enable
 * 0x13f91040 = 0x000f000f; with it the GPU's first memory read (the MMU's page-catalogue fetch, RGX_CR_MMU_STATUS
 * PC_READS = 1) never returns. Writing 0x000f000f to 0x13f91044 clears it (0x1040 then reads 0, the status
 * 0xffffffff -> 0xfffafffa) and the stuck read completes (found by poke on 25 Nov 2026).
 */
void
PVRGPU::mfgTopInit(bool ebOrder)
{
	wr(R_TOP, 0x010, (rd(R_TOP, 0x010) | 0x3f | (1u << 15)) & ~(1u << 6));
	wr(R_TOP, 0x020, rd(R_TOP, 0x020) | (1u << 23) | (1u << 25));
	wr(R_TOP, 0x0b0, (rd(R_TOP, 0x0b0) & ~((1u << 8) | (1u << 10) | (1u << 21))) | (1u << 13) | (1u << 14));
	wr(R_RPC, MFG_RPC_AO_CLK_CFG, rd(R_RPC, MFG_RPC_AO_CLK_CFG) & ~1u);
	wr(R_TOP, 0x8a0, 0x1818f780);   /* merger off for now (light = ...783): single-word GPU writes were lost */
	wr(R_TOP, 0x8b0, 0x1818f780);
	wr(R_TOP, 0x700, 0);
	wr(R_TOP, 0x704, 0xa0000020);
	wr(R_TOP, 0x708, 0xa0000020);
	wr(R_TOP, 0x70c, 0x00400400);
	for (uint32_t o = 0x710; o <= 0x724; o += 4) {
		wr(R_TOP, o, 0);
	}
	if (ebOrder) {
		slpProtRelease();       /* (mfg1OnRpc did it already; again is harmless) */
	} else {
		uint32_t protEn = rd(R_RPC, MFG_RPC_SLP_PROT_EN), protSta = rd(R_RPC, MFG_RPC_SLP_PROT_STA);
		wr(R_RPC, MFG_RPC_SLP_PROT_CLR, 0x000f000f);
		IODelay(1);
		IOLog("PVR: MFG_RPC sleep protection: EN %08x STA %08x -> EN %08x STA %08x\n", protEn, protSta,
		    rd(R_RPC, MFG_RPC_SLP_PROT_EN), rd(R_RPC, MFG_RPC_SLP_PROT_STA));
	}
	register uint64_t x0 __asm__("x0") = 0xc2000530;
	register uint64_t x1 __asm__("x1") = 1;
	register uint64_t x2 __asm__("x2") = 0;
	register uint64_t x3 __asm__("x3") = 0;
	__asm__ volatile ("smc #0" : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3) : : "x4", "x5", "x6", "x7", "x8", "x9",
	    "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17", "memory");
	IOLog("PVR: MFG_TOP DCM %08x ASYNC %08x GLOBAL %08x merger %08x; SMC 0xc2000530(1) (rgx bus secure) -> %llx; "
	    "SYS_BUS_SECURE %08x\n", rd(R_TOP, 0x010), rd(R_TOP, 0x020), rd(R_TOP, 0x0b0), rd(R_TOP, 0x8a0), x0,
	    rd(R_RGX, RGX_CR_SYS_BUS_SECURE));
}

/*
 * The DDK's volcanic RGXResetSequence (rgxstartstop.c): SPU Mercer/Swift/Texas resets on, Jones soft resets on,
 * everything but the FW processor off again. RGX_CR_SOFT_RESET 0x0100 bits: PM 38, ISP 11, BIF_TEXAS 45,
 * BIF_JONES 44, SLC 43, GARTEN 37 (JONES_ALL); PIXEL 5, VERTEX 1, GEO_VERTEX 6, GEO_SHARED 7, COMPUTE 4, TDM 15
 * (EXTRA). MERCER_SOFT_RESET 0x0630 (SPU n Mercer m = bit 3n + m), TEXAS 0x0640, SWIFT 0x0650.
 */
#define RGX_CR_MERCER_SOFT_RESET        0x0630
#define RGX_CR_TEXAS_SOFT_RESET         0x0640
#define RGX_CR_SWIFT_SOFT_RESET         0x0650
#define SR_JONES_ALL    ((1ull << 38) | (1ull << 11) | (1ull << 45) | (1ull << 44) | (1ull << 43) | (1ull << 37))
#define SR_EXTRA        ((1ull << 5) | (1ull << 1) | (1ull << 6) | (1ull << 7) | (1ull << 4) | (1ull << 15))
#define SR_GARTEN       (1ull << 37)

void
PVRGPU::resetSequence(void)
{
	uint64_t m[3] = { 0, 0, 0 };
	for (int n = 0; n <= 20; n++) {
		for (int k = 0; k < 3; k++) {
			m[k] |= 1ull << (3 * n + k);
		}
	}
	wr64(RGX_CR_MERCER_SOFT_RESET, m[0]);
	(void)rgx64(RGX_CR_MERCER_SOFT_RESET);
	wr64(RGX_CR_MERCER_SOFT_RESET, m[0] | m[1]);
	(void)rgx64(RGX_CR_MERCER_SOFT_RESET);
	wr64(RGX_CR_MERCER_SOFT_RESET, m[0] | m[1] | m[2]);
	(void)rgx64(RGX_CR_MERCER_SOFT_RESET);
	wr(R_RGX, RGX_CR_SWIFT_SOFT_RESET, 0xffffffff);
	(void)rd(R_RGX, RGX_CR_SWIFT_SOFT_RESET);
	wr(R_RGX, RGX_CR_TEXAS_SOFT_RESET, 0xffffffff);
	(void)rd(R_RGX, RGX_CR_TEXAS_SOFT_RESET);
	wr64(RGX_CR_SOFT_RESET, SR_JONES_ALL);
	(void)rgx64(RGX_CR_SOFT_RESET);
	wr64(RGX_CR_SOFT_RESET, SR_JONES_ALL | SR_EXTRA);
	(void)rgx64(RGX_CR_SOFT_RESET);
	wr64(RGX_CR_SOFT_RESET, SR_EXTRA | SR_GARTEN);
	(void)rgx64(RGX_CR_SOFT_RESET);
	wr64(RGX_CR_SOFT_RESET, SR_GARTEN);
	(void)rgx64(RGX_CR_SOFT_RESET);
	wr(R_RGX, RGX_CR_TEXAS_SOFT_RESET, 0);
	(void)rd(R_RGX, RGX_CR_TEXAS_SOFT_RESET);
	wr(R_RGX, RGX_CR_SWIFT_SOFT_RESET, 0);
	(void)rd(R_RGX, RGX_CR_SWIFT_SOFT_RESET);
	wr64(RGX_CR_MERCER_SOFT_RESET, m[0] | m[1]);
	(void)rgx64(RGX_CR_MERCER_SOFT_RESET);
	wr64(RGX_CR_MERCER_SOFT_RESET, m[0]);
	(void)rgx64(RGX_CR_MERCER_SOFT_RESET);
	wr64(RGX_CR_MERCER_SOFT_RESET, 0);
	(void)rgx64(RGX_CR_MERCER_SOFT_RESET);
}

void
PVRGPU::readId(void)
{
	uint64_t id = rgx64(RGX_CR_CORE_ID);
	unsigned b = (unsigned)(id >> 48), v = (unsigned)(id >> 32) & 0xffff;
	unsigned n = (unsigned)(id >> 16) & 0xffff, c = (unsigned)id & 0xffff;
	IOLog("PVR: RGX_CR_CORE_ID %016llx: BVNC %u.%u.%u.%u%s\n", id, b, v, n, c,
	    (b == 35 && n == 408 && c == 101) ? " (BXM-8-256, as the stock DDK's config_kernel_user_mt6855.h)" : "");
	IOLog("PVR: CLK_CTRL0 %016llx CLK_STATUS0 %016llx SOFT_RESET %016llx SYS_BUS_SECURE %08x\n",
	    rgx64(RGX_CR_CLK_CTRL0), rgx64(RGX_CR_CLK_STATUS0), rgx64(RGX_CR_SOFT_RESET), rd(R_RGX, RGX_CR_SYS_BUS_SECURE));
	setProperty("BVNC", id, 64);
}

/*
 * mp_pvr=8 (after the 29 Nov 2026 session: GPUEB mailbox works; after GPUEB's power-on the MIU MPU write-violation
 * registers held 00000204 00000000 0000c3a5 00004000 00000001 0000004c, and GPUEB's shared status stayed 0).
 * MIU MPU (stock DT miu_mpu@10352000, "mediatek,common-miumpu"): write-violation set 0x1c0.. (0x1c0 control/status,
 * clear = write 1 then 0), read set 0x3c0..; the stock emi-mpu-hook-v1.ko reads 0x1d0 / 0x3d0 as the error case,
 * 0x1d8 / 0x3d8 as "srinfo", 0x1e4 + 0x1e8[3:0] / 0x3e4 + 0x3e8 as the 20-bit AXI id, and calls an id the GPU's when
 * port (id & 7) is 6 with (id >> 3) & 0x7f80 == 0x2000, or port 7 with (id >> 3) & 0xff81 == 0x2001. EMI CEN
 * (0x10219000) 0x1f0 / 0x1f8 / 0x1fc: the EMI MPU violation (0x1fc & 0x600000 = "the violation is in the MIU MPU").
 * MIU KP (0x10350000): dump 0x200..0x22c, clear 0x20 = 1 then 0.
 */
#define MIU_MPU_PA      0x10352000ull
#define MIU_KP_PA       0x10350000ull
#define EMI_CEN_PA      0x10219000ull

void
PVRGPU::miuDump(const char *when)
{
	static bool once;
	if (!once) {
		IOLog("PVR: first MIU/EMI violation read\n");
		IOSleep(200);
		once = true;
	}
	uint32_t w[11], r[11], kp[8];
	for (int i = 0; i < 11; i++) {
		w[i] = phys32(MIU_MPU_PA + 0x1c0 + 4 * i);
		r[i] = phys32(MIU_MPU_PA + 0x3c0 + 4 * i);
	}
	for (int i = 0; i < 8; i++) {
		kp[i] = phys32(MIU_KP_PA + 0x200 + 4 * (i < 4 ? i : i + 4));
	}
	uint32_t idw = (w[9] & 0xffff) | (w[10] & 0xf) << 16, idr = (r[9] & 0xffff) | (r[10] & 0xf) << 16;
	IOLog("PVR: miu %s: W 1c0.. %08x %08x %08x %08x err %x %08x sr %x %08x %08x id %05x (port %u%s)\n", when, w[0], w[1],
	    w[2], w[3], w[4], w[5], w[6], w[7], w[8], idw, idw & 7,
	    ((idw & 7) == 6 && ((idw >> 3) & 0x7f80) == 0x2000) || ((idw & 7) == 7 && ((idw >> 3) & 0xff81) == 0x2001) ?
	    ", GPU" : "");
	IOLog("PVR: miu %s: R 3c0.. %08x %08x %08x %08x err %x %08x sr %x %08x %08x id %05x; KP 200.. %08x %08x %08x %08x "
	    "220.. %08x %08x %08x %08x; EMI CEN 1f0 %08x 1f8 %08x 1fc %08x\n", when, r[0], r[1], r[2], r[3], r[4], r[5],
	    r[6], r[7], r[8], idr, kp[0], kp[1], kp[2], kp[3], kp[4], kp[5], kp[6], kp[7], phys32(EMI_CEN_PA + 0x1f0),
	    phys32(EMI_CEN_PA + 0x1f8), phys32(EMI_CEN_PA + 0x1fc));
}

/* The stock DT clear lists (emimpu clear / clear_hp, miu_mpu clear, miu_kp clear). */
void
PVRGPU::miuClear(void)
{
	vm_offset_t m = ioPage(MIU_MPU_PA), k = ioPage(MIU_KP_PA), e = ioPage(EMI_CEN_PA);
	if (!m || !k || !e) {
		return;
	}
	static bool once;
	if (!once) {
		IOLog("PVR: first violation clear\n");
		IOSleep(200);
		once = true;
	}
	phys32w(m + 0x1c0, 1);
	phys32w(m + 0x1c0, 0);
	phys32w(m + 0x3c0, 1);
	phys32w(m + 0x3c0, 0);
	phys32w(k + 0x20, 1);
	phys32w(k + 0x20, 0);
	phys32w(e + 0x1f0, 0x80000000);
	for (int i = 0; i < 16; i++) {
		phys32w(e + 0x160 + 4 * i, 0xffffffff);
		phys32w(e + 0x200 + 4 * i, 3);
	}
	phys32w(e + 0x1fc, 0x40000000);
}

/* Non-zero words of a register window, as off=value, at most 40 per call (region setup of the MPUs). */
void
PVRGPU::cfgDump(const char *name, uint64_t pa, uint32_t len)
{
	char line[480];
	int o = 0, n = 0;
	IOLog("PVR: reading %s %llx..+%x\n", name, pa, len);
	IOSleep(200);           /* let the USB link send the line before a possible bus error */
	for (uint32_t off = 0; off < len && n < 40; off += 4) {
		uint32_t v = phys32(pa + off);
		if (v != 0) {
			o += snprintf(line + o, sizeof(line) - o, " %x=%x", off, v);
			n++;
		}
		if (o > (int)sizeof(line) - 24) {
			break;
		}
	}
	line[o] = 0;
	IOLog("PVR: cfg %s %llx (+%x, %d non-zero shown):%s\n", name, pa, len, n, line);
}

/* One gpufreq command whose answer comes back in the mailbox (u.freq / u.return_value = word 2). */
bool
PVRGPU::ebCmd(uint32_t cmd, uint32_t arg, int32_t *ret)
{
	uint32_t msg[8] = { cmd, 0, arg, 0, 0, 0, 0, 0 }, rep[8];
	bool ok = ebIpi(msg, rep, 200000);
	*ret = (int32_t)rep[2];
	return ok;
}

/*
 * DVFS through GPUEB (gpufreq_ipi.h): CMD_GET_FREQ_BY_IDX (1) for the top and bottom OPPs, then
 * CMD_FIX_TARGET_OPPIDX (14) to the lowest OPP (36: 390 MHz / 0.625 V in gpufreq_mt6855.h), then the real PLL and
 * VGPU read back (the shared status memory stays 0 while GPUEB cannot write our RAM).
 */
void
PVRGPU::ebDvfs(void)
{
	int32_t f0 = 0, f36 = 0, r = 0;
	(void)ebCmd(1, 0, &f0);
	(void)ebCmd(1, 36, &f36);
	bool ok = ebCmd(14, 36, &r);
	IODelay(2000);
	uint8_t vg = 0;
	(void)mtk_spmi_read(SPMI_SID_MT6363, MT6363_VBUCK5_VOSEL, &vg);
	uint32_t c1 = rd(R_PLL, MFGPLL_CON1);
	fClockKhz = (uint32_t)((26000ull * (c1 & 0x3fffff) >> 14) >> ((c1 >> 24) & 7));
	IOLog("PVR: GPUEB DVFS: OPP0 %d kHz, OPP36 %d kHz; fix OPP36 %s (ret %d); now MFGPLL CON1 %08x = %u kHz, CLK_CFG "
	    "%08x, VGPU VOSEL 0x%02x = %u uV\n", f0, f36, ok ? "answered" : "NO REPLY", r, c1, fClockKhz,
	    rd(R_RPC, MFG_RPC_AO_CLK_CFG), vg, VGPU_UV(vg));
}

/*
 * Test pages from different parts of DRAM (physical-mask allocations) plus one in the kernel image's own data,
 * mapped at FW heap VA + 0x80000 + 4 KiB k: dmaProbe writes 128 bytes to each before its SLC eviction pass and
 * reports which pages got them. Tells an address-range MPU from a master-wide block.
 */
static uint8_t gPvrStaticPage[0x2000] __attribute__((aligned(0x1000)));
extern "C" uint64_t kvtophys(vm_offset_t va);

void
PVRGPU::sweepSetup(void)
{
	static const uint64_t masks[] = { 0x7ffff000ull, 0xbffff000ull, 0xfffff000ull, 0x13ffff000ull, 0x1bffff000ull,
		0xffffff000ull };
	if (!dmaSetup() || fSweepN) {
		return;
	}
	for (unsigned i = 0; i < sizeof(masks) / sizeof(masks[0]) && fSweepN < SWEEP_MAX - 1; i++) {
		IOBufferMemoryDescriptor *b = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task,
		    kIODirectionInOut | kIOMemoryPhysicallyContiguous, 0x1000, masks[i]);
		if (b == NULL) {
			continue;
		}
		IOByteCount len = 0;
		fSweepMem[fSweepN] = b;
		fSweepPA[fSweepN] = b->getPhysicalSegment(0, &len, kIOMemoryMapperNone);
		fSweepVA[fSweepN] = (volatile uint32_t *)b->getBytesNoCopy();
		fSweepN++;
	}
	fSweepVA[fSweepN] = (volatile uint32_t *)gPvrStaticPage;
	fSweepPA[fSweepN] = kvtophys((vm_offset_t)gPvrStaticPage);
	if (fSweepPA[fSweepN] != 0) {
		fSweepN++;
	}
	uint64_t *pt = (uint64_t *)(fFwVA + 0x2000);
	for (uint32_t k = 0; k < fSweepN; k++) {
		bzero((void *)fSweepVA[k], 0x1000);
		pvrCache((const void *)fSweepVA[k], 0x1000);
		pt[((FW_HEAP_VA >> 12) & 0x1ff) + 128 + k] = (fSweepPA[k] & ~0xfffull) | 4 | 1;
	}
	pvrCache(pt, 0x1000);
}

void
PVRGPU::smcBusSecure(uint64_t arg)
{
	register uint64_t x0 __asm__("x0") = 0xc2000530;
	register uint64_t x1 __asm__("x1") = arg;
	register uint64_t x2 __asm__("x2") = 0;
	register uint64_t x3 __asm__("x3") = 0;
	__asm__ volatile ("smc #0" : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3) : : "x4", "x5", "x6", "x7", "x8", "x9",
	    "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17", "memory");
	IOLog("PVR: SMC 0xc2000530(%llu) -> %llx, SYS_BUS_SECURE %08x\n", arg, x0, rd(R_RGX, RGX_CR_SYS_BUS_SECURE));
}

/*
 * 29 Nov 2026 (boot-pvr20): after the write test RGX_CR_SLC_STATUS1 shows no outstanding writes, and
 * SLC_STATUS2[63:48] says the SLC is 512 KiB, not 128: the 256 KiB eviction pass cannot evict anything, so the
 * cached-policy tests never proved writes lost. Here: (a) META segment 6 with the SLC-bypass policy (OUTA1 = ctx 7,
 * slc policy 1: the DDK's uncached FWIF), a word + a 128-byte line, CPU check; (b) back to the cached policy and
 * 2 MiB of eviction writes (4x the SLC) through 512 more PTEs.
 */
void
PVRGPU::slcProbe(void)
{
	const uint64_t evSize = 0x200000;
	IOBufferMemoryDescriptor *ev = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task,
	    kIODirectionInOut | kIOMemoryPhysicallyContiguous, evSize + 0x1000, 0x000000fffffff000ull);
	if (ev == NULL || dmaProbe("10 base") < 0) {
		IOLog("PVR: slc: no memory or no GPU read\n");
		return;
	}
	IOByteCount len = 0;
	uint64_t evPA = ev->getPhysicalSegment(0, &len, kIOMemoryMapperNone);
	uint8_t *evVA = (uint8_t *)ev->getBytesNoCopy();
	uint64_t *pt2 = (uint64_t *)evVA;                       /* its first page: a second PT, VA + 2 MiB */
	volatile uint32_t *evd = (volatile uint32_t *)(evVA + 0x1000);
	bzero(evVA, evSize + 0x1000);
	for (uint32_t i = 0; i < 512; i++) {
		pt2[i] = (evPA + 0x1000 + 0x1000ull * i) | 0x3c00000000000000ull | 1;
	}
	pvrCache(evVA, evSize + 0x1000);
	uint64_t *pd = (uint64_t *)(fFwVA + 0x1000);
	pd[((FW_HEAP_VA >> 21) & 0x1ff) + 1] = evPA | 1;
	pvrCache(pd, 0x1000);
	volatile uint32_t *data = (volatile uint32_t *)(fFwVA + 0x4000);

	/* (a) SLC bypass */
	uint32_t o1 = 0, back = 0;
	(void)metaRead(META_CR_MMCU_SEG_OUTA1(6), &o1);
	bool ok = metaWrite(META_CR_MMCU_SEG_OUTA1(6), (uint32_t)((SEG_TOP(0, 1, 7) | FW_HEAP_VA) >> 32));
	uint32_t o1b = 0;
	(void)metaRead(META_CR_MMCU_SEG_OUTA1(6), &o1b);
	ok = metaWrite(FW_META_UNCACHED + 0x200, 0xa5a50001) && ok;
	for (uint32_t i = 0; i < 32; i++) {
		ok = metaWrite(FW_META_UNCACHED + 0x280 + 4 * i, 0xa5a50100 | i) && ok;
	}
	(void)metaRead(FW_META_UNCACHED + 0x200, &back);
	IODelay(1000);
	pvrCache((const void *)data, 0x1000);
	uint32_t line = 0;
	for (uint32_t i = 0; i < 32; i++) {
		line += data[0xa0 + i] == (0xa5a50100 | i);
	}
	IOLog("PVR: slc (a) bypass: OUTA1 %08x -> %08x, writes %s, META reads back %08x, DRAM word %08x, line %u/32 -> %s\n",
	    o1, o1b, ok ? "ok" : "TIMEOUT", back, data[0x80], line, (data[0x80] == 0xa5a50001 || line) ? "PASS" : "FAIL");

	/* (b) cached again, then 2 MiB of eviction writes (one word per 128-byte line, 16384 lines) */
	ok = metaWrite(META_CR_MMCU_SEG_OUTA1(6), o1);
	ok = metaWrite(FW_META_UNCACHED + 0x300, 0xcace0001) && ok;
	uint32_t i;
	for (i = 0; i < evSize / 128 && ok; i++) {
		ok = metaWrite(FW_META_UNCACHED + 0x200000 + 128 * i, 0xe1000000 | i);
	}
	IODelay(2000);
	pvrCache((const void *)data, 0x1000);
	pvrCache((const void *)evd, evSize);
	uint32_t landed = 0, first = 0xffffffff;
	for (uint32_t j = 0; j < evSize / 128; j++) {
		if (evd[32 * j] == (0xe1000000 | j)) {
			landed++;
			if (first == 0xffffffff) {
				first = j;
			}
		}
	}
	IOLog("PVR: slc (b) 2 MiB eviction: %u writes %s, %u/%u lines in DRAM (first %u), word %08x -> %s; SLC_STATUS1 %016llx\n",
	    i, ok ? "ok" : "TIMEOUT", landed, (uint32_t)(evSize / 128), first, data[0xc0],
	    (landed || data[0xc0] == 0xcace0001) ? "PASS" : "FAIL", rgx64(0xe210));
}

/* After dmaProbe set the GPU up: a word and a 128-byte line through the SLC-bypass policy, CPU check. */
int
PVRGPU::bypassTest(const char *tag)
{
	volatile uint32_t *data = (volatile uint32_t *)(fFwVA + 0x4000);
	static uint32_t seq;
	seq++;
	data[0x80] = 0;
	for (uint32_t i = 0; i < 32; i++) {
		data[0xa0 + i] = 0;
	}
	pvrCache((const void *)data, 0x1000);
	uint32_t o1 = 0, back = 0;
	(void)metaRead(META_CR_MMCU_SEG_OUTA1(6), &o1);
	bool ok = metaWrite(META_CR_MMCU_SEG_OUTA1(6), (uint32_t)((SEG_TOP(0, 1, 7) | FW_HEAP_VA) >> 32));
	ok = metaWrite(FW_META_UNCACHED + 0x200, 0xb7000000 | seq) && ok;
	for (uint32_t i = 0; i < 32; i++) {
		ok = metaWrite(FW_META_UNCACHED + 0x280 + 4 * i, 0xb7100000 | seq << 8 | i) && ok;
	}
	(void)metaRead(FW_META_UNCACHED + 0x200, &back);
	(void)metaWrite(META_CR_MMCU_SEG_OUTA1(6), o1);
	IODelay(1000);
	pvrCache((const void *)data, 0x1000);
	uint32_t line = 0;
	for (uint32_t i = 0; i < 32; i++) {
		line += data[0xa0 + i] == (0xb7100000 | seq << 8 | i);
	}
	int res = (data[0x80] == (0xb7000000 | seq) || line) ? 1 : 0;
	IOLog("PVR: bypass %s: writes %s, META reads %08x, DRAM word %08x, line %u/32; slp-prot sta %08x, MFG2 %08x, "
	    "SLC_STATUS1 %llx -> %s\n", tag, ok ? "ok" : "TIMEOUT", back, data[0x80], line, rd(R_RPC, MFG_RPC_SLP_PROT_STA),
	    rd(R_SPM, SPM_MFG2_PWR_CON), rgx64(0xe210), res ? "PASS" : "FAIL");
	return res;
}

/*
 * 30 Nov 2026: the km's run pvrkm5 booted the real firmware, and the firmware's writes reached the CPU. Every
 * PVRGPU write test so far wrote through the META *slave port* (host debug access into META's address space),
 * never from code running on META. Here META itself stores: a 6-instruction core-mode (non-MINIM) program,
 * hand-encoded from binutils 2.30's include/opcode/metag.h tables (ENC_ALU address-unit MOVT/ADD with 16-bit
 * immediates, ENC_GET_SET "SETD [A0.2],A0.3" with immediate offset 0, ENC_BRANCH "B ." = 0xa0000000):
 *   MOVT A0.3,#0x5a5a ; ADD A0.3,A0.3,#0x7e57 ; MOVT A0.2,#0xc000 ; ADD A0.2,A0.2,#0x0300 ; SETD [A0.2],A0.3 ; B .
 * at META 0xc0000400 (data page + 0x400 through segment 6), started as the DDK's RGXStartFirmware does (JTAG
 * privilege, PC through TXUXXRXDT/RQ, T0ENABLE). Segment 6 uses the SLC-bypass policy, so the store must reach DRAM
 * at data page + 0x300. Control: the same write through the slave port, to + 0x304.
 */
#define META_TXUXXRXDT          0x0480fff0u
#define META_TXUXXRXRQ          0x0480fff8u
#define META_T0ENABLE           0x04800000u
#define META_PC0                0x5u            /* META_CR_CORE_REG(0, 0, TXUPC_ID) */
#define MI_ADDR_IMM(op, d, v)   ((op) | ((uint32_t)(d) << 19) | ((uint32_t)(v) << 3))

bool
PVRGPU::metaCoreReg(uint32_t reg, uint32_t *v, bool write)
{
	if (write && !metaWrite(META_TXUXXRXDT, *v)) {
		return false;
	}
	if (!metaWrite(META_TXUXXRXRQ, reg | (write ? 0 : 0x10000u))) {
		return false;
	}
	uint32_t rq = 0;
	for (int i = 0; i < 1000; i++) {
		if (metaRead(META_TXUXXRXRQ, &rq) && (rq & 0x80000000u)) {
			return write || metaRead(META_TXUXXRXDT, v);
		}
	}
	return false;
}

void
PVRGPU::metaCoreStore(void)
{
	static const uint32_t prog[6] = {
		MI_ADDR_IMM(0x82000005u, 3, 0x5a5a),    /* MOVT A0.3,#0x5a5a */
		MI_ADDR_IMM(0x82000000u, 3, 0x7e57),    /* ADD  A0.3,A0.3,#0x7e57 */
		MI_ADDR_IMM(0x82000005u, 2, 0xc000),    /* MOVT A0.2,#0xc000 */
		MI_ADDR_IMM(0x82000000u, 2, 0x0300),    /* ADD  A0.2,A0.2,#0x300 */
		0xb6000000u | (3u << 19) | (2u << 14) | (3u << 5) | (3u << 1),  /* SETD [A0.2],A0.3 */
		0xa0000000u,                            /* B . */
	};
	volatile uint32_t *data = (volatile uint32_t *)(fFwVA + 0x4000);
	for (int i = 0; i < 6; i++) {
		data[0x100 + i] = prog[i];
	}
	data[0xc0] = 0;
	data[0xc1] = 0;
	pvrCache((const void *)data, 0x1000);
	uint32_t o1 = 0;
	(void)metaRead(META_CR_MMCU_SEG_OUTA1(6), &o1);
	bool ok = metaWrite(META_CR_MMCU_SEG_OUTA1(6), (uint32_t)((SEG_TOP(0, 1, 7) | FW_HEAP_VA) >> 32));
	ok = metaWrite(META_CR_SYSC_JTAG_THREAD, 4) && ok;
	uint32_t pc = FW_META_UNCACHED + 0x400, pcBack = 0, en = 1, st = 0;
	bool pcOk = metaCoreReg(META_PC0, &pc, true);
	(void)metaCoreReg(META_PC0, &pcBack, false);
	ok = metaWrite(META_T0ENABLE, en) && ok;
	IODelay(2000);
	uint32_t pcRun = 0;
	(void)metaRead(META_T0ENABLE, &st);
	bool pcRunOk = metaCoreReg(META_PC0, &pcRun, false);
	(void)metaWrite(META_T0ENABLE, 0);
	uint32_t spBack = 0;
	(void)metaWrite(FW_META_UNCACHED + 0x304, 0x51a7e001);       /* control: slave-port write, same policy */
	(void)metaRead(FW_META_UNCACHED + 0x300, &spBack);
	IODelay(1000);
	pvrCache((const void *)data, 0x1000);
	bool core = data[0xc0] == 0x5a5a7e57, sp = data[0xc1] == 0x51a7e001;
	IOLog("PVR: meta-core store: setup %s, PC set %s (reads %08x), T0ENABLE %08x, PC while running %s %08x (want "
	    "%08x); DRAM +0x300 %08x (META store %s), +0x304 %08x (slave-port write %s); META reads +0x300 as %08x\n",
	    ok ? "ok" : "TIMEOUT", pcOk ? "ok" : "TIMEOUT", pcBack, st, pcRunOk ? "ok" : "TIMEOUT", pcRun,
	    FW_META_UNCACHED + 0x414, data[0xc0], core ? "LANDED" : "lost", data[0xc1], sp ? "LANDED" : "lost", spBack);
	IOLog("PVR: RESULT: %s\n", core && !sp ? "META core stores reach DRAM, slave-port writes do not: the test path was "
	    "the problem" : core && sp ? "both reach DRAM now" : !core && pcRun == FW_META_UNCACHED + 0x414 ?
	    "the program ran (PC at the loop) but its store was lost too" : "inconclusive: the program did not run as expected");
	(void)metaWrite(META_CR_MMCU_SEG_OUTA1(6), o1);
}

/*
 * Do the lost writes land somewhere else? The GPU writes a two-word signature (SLC bypass) at data page + 0x200,
 * then every page XNU manages is searched for it at that page offset (and the data page's aliases with one
 * address bit flipped are reported separately).
 */
extern "C" boolean_t pmap_valid_page(ppnum_t pn);
void
PVRGPU::aliasScan(void)
{
	const uint32_t s0 = 0x9d6a3c51, s1 = 0x51c3a6d9;
	uint64_t x = fFwPA + 0x4000;
	uint32_t o1 = 0;
	(void)metaRead(META_CR_MMCU_SEG_OUTA1(6), &o1);
	bool ok = metaWrite(META_CR_MMCU_SEG_OUTA1(6), (uint32_t)((SEG_TOP(0, 1, 7) | FW_HEAP_VA) >> 32));
	ok = metaWrite(FW_META_UNCACHED + 0x200, s0) && ok;
	ok = metaWrite(FW_META_UNCACHED + 0x204, s1) && ok;
	(void)metaWrite(META_CR_MMCU_SEG_OUTA1(6), o1);
	IODelay(1000);
	uint32_t hits = 0, valid = 0;
	char line[300];
	int o = 0;
	for (ppnum_t pn = 0x40000; pn < 0x240000; pn++) {             /* PA 1 GiB .. 9 GiB */
		if (!pmap_valid_page(pn)) {
			continue;
		}
		valid++;
		addr64_t pa = ((addr64_t)pn << 12) + 0x200;
		if (ml_phys_read_word_64(pa) == s0 && ml_phys_read_word_64(pa + 4) == s1) {
			hits++;
			if (o < (int)sizeof(line) - 24) {
				o += snprintf(line + o, sizeof(line) - o, " %llx", (uint64_t)pa - 0x200);
			}
		}
	}
	line[o] = 0;
	IOLog("PVR: alias: signature written via GPU to %llx (%s): found in %u of %u valid pages:%s (data page itself %s)\n",
	    x, ok ? "ok" : "TIMEOUT", hits, valid, line, ml_phys_read_word_64(x + 0x200) == s0 ? "HAS it" : "lacks it");
}

/* MFG2 (shader-core domain; normally HWAPM's) on through SPM, as scpsys: no bus protection in its table. */
bool
PVRGPU::mfg2On(void)
{
	uint32_t v = rd(R_SPM, SPM_MFG2_PWR_CON), before = v;
	v |= PWR_ON;
	wr(R_SPM, SPM_MFG2_PWR_CON, v);
	v |= PWR_ON_2ND;
	wr(R_SPM, SPM_MFG2_PWR_CON, v);
	bool ack = waitBits(R_SPM, SPM_MFG2_PWR_CON, PWR_ACK_MASK, PWR_ACK_MASK, 2000);
	if (ack) {
		IODelay(100);
		v &= ~PWR_CLK_DIS;
		wr(R_SPM, SPM_MFG2_PWR_CON, v);
		v &= ~PWR_ISO;
		wr(R_SPM, SPM_MFG2_PWR_CON, v);
		v |= PWR_RST_B;
		wr(R_SPM, SPM_MFG2_PWR_CON, v);
		v &= ~PWR_SRAM_PDN;
		wr(R_SPM, SPM_MFG2_PWR_CON, v);
		(void)waitBits(R_SPM, SPM_MFG2_PWR_CON, PWR_SRAM_PDN_ACK, 0, 2000);
	}
	IOLog("PVR: MFG2: %08x -> %08x (%s)\n", before, rd(R_SPM, SPM_MFG2_PWR_CON), ack ? "on" : "NO ACK");
	return ack;
}

/* Rewrite every test PTE (data page, the 256 KiB, the sweep pages) with flags | valid. */
void
PVRGPU::setPteFlags(uint64_t flags)
{
	uint64_t *pt = (uint64_t *)(fFwVA + 0x2000);
	const uint32_t b = (FW_HEAP_VA >> 12) & 0x1ff;
	pt[b] = (fFwPA + 0x4000) | flags | 1;
	for (uint32_t i = 0; i < 64; i++) {
		pt[b + 16 + i] = (fFwPA + 0x10000 + 0x1000ull * i) | flags | 1;
	}
	for (uint32_t k = 0; k < fSweepN; k++) {
		pt[b + 128 + k] = (fSweepPA[k] & ~0xfffull) | flags | 1;
	}
	pvrCache(pt, 0x1000);
}

void
PVRGPU::session8Thread(void *arg, wait_result_t)
{
	uint32_t delayMs = 40000;
	PE_parse_boot_argn("mp_pvr_delay", &delayMs, sizeof(delayMs));
	IOLog("PVR: session %u in %u ms\n", ((PVRGPU *)arg)->fLevel, delayMs);
	IOSleep(delayMs);
	((PVRGPU *)arg)->session8();
	IOLog("PVR: session done\n");
}

void
PVRGPU::session8(void)
{
	miuDump("at boot");
	miuClear();
	miuDump("cleared");
	bool eb = ebPowerOn();
	miuDump("after GPUEB init + power on");
	if (eb) {
		gPVRGPUOn = true;
		dumpState("GPUEB power on");
		ebDvfs();
	} else {
		IOLog("PVR: GPUEB path failed: our own power-on (as mp_pvr=6)\n");
		fLevel = 6;
		if (!powerUp()) {
			return;
		}
	}
	readId();
	sweepSetup();
	if (fLevel == 13) {
		setPteFlags(0x3c00000000000000ull);
		(void)dmaProbe("13 setup");
		metaCoreStore();
		return;
	}
	if (fLevel == 12) {
		/* the other registers gpufreq_mt6855.c dumps for GPU bus trouble, before and after a lost write */
		static const struct { const char *n; uint64_t pa; uint32_t len; } w[] = {
			{ "NTH_EMI_MPU 0", 0x10351000ull, 0x200 }, { "NTH_EMI_MPU 1", 0x10351200ull, 0x200 },
			{ "NTH_EMI_MPU 2", 0x10351400ull, 0x200 }, { "NTH_EMI_MPU 3", 0x10351600ull, 0x200 },
			{ "FMEM_AO_DBG", 0x10042000ull, 0x80 }, { "INFRA_AO_DBG", 0x10023000ull, 0x80 },
			{ "INFRA_AO1_DBG", 0x1002b000ull, 0x80 }, { "NTH_EMICFG_AO", 0x10270200ull, 0x80 },
		};
		setPteFlags(0x3c00000000000000ull);
		(void)dmaProbe("12 setup");
		for (unsigned i = 0; i < sizeof(w) / sizeof(w[0]); i++) {
			cfgDump(w[i].n, w[i].pa, w[i].len);
		}
		(void)bypassTest("12 after GPUEB power-on");
		for (unsigned i = 0; i < sizeof(w) / sizeof(w[0]); i++) {
			cfgDump(w[i].n, w[i].pa, w[i].len);
		}
		aliasScan();
		cfgDump("MFG 13fbb000 (GPUEB fdvfs)", 0x13fbb000ull, 0x100);
		cfgDump("MFG 13fde000 (GPUEB fdvfs)", 0x13fde000ull, 0x100);
		return;
	}
	if (fLevel == 11) {
		setPteFlags(0x3c00000000000000ull);
		(void)dmaProbe("11 setup");
		(void)bypassTest("11.0 after GPUEB power-on");
		bool m2 = mfg2On();
		slpProtCycle();
		if (bypassTest(m2 ? "11.1 MFG2 on + slp-prot cycle" : "11.1 MFG2 FAILED") <= 0) {
			(void)dmaProbe("11.2 fresh reset with MFG2 on");
			(void)bypassTest("11.2 fresh reset with MFG2 on");
		}
		diagDump("11");
		return;
	}
	if (fLevel == 10) {
		setPteFlags(0x3c00000000000000ull);
		slcProbe();
		return;
	}
	if (fLevel == 9) {
		/* one test with the DDK PTE, then the MFG register windows (non-zero words) for offline comparison */
		setPteFlags(0x3c00000000000000ull);
		(void)dmaProbe("9 status");
		cfgDump("MFG_RPC", 0x13f91000ull, 0x100);
		cfgDump("MFG_RPC lo", 0x13f90000ull, 0x100);
		cfgDump("MFG_TOP", 0x13fbf000ull, 0x100);
		cfgDump("MFG_TOP 8xx", 0x13fbf800ull, 0x100);
		cfgDump("MFG_TOP cxx", 0x13fbfc00ull, 0x80);
		cfgDump("NTH_EMICFG 8xx", 0x1021c800ull, 0x80);
		return;
	}
	/*
	 * 29 Nov 2026 (boot-pvr18): writes lost at every physical address (6 DRAM pages and one in the kernel image),
	 * with no MIU/EMI MPU violation and no MMU fault; SMC 0xc2000530(0) panics (dropped). Left: the AxCACHE of
	 * the GPU's own transactions. The DDK's RGXDerivePTEProt8 puts AXCACHE = WBRWALLOC (bits 61:58 = 0xf) in every
	 * PTE and sets CC only for coherent allocations; ours had AXCACHE 0 = device non-bufferable, CC set.
	 */
	struct { const char *name; uint64_t pte; } steps[] = {
		{ "8.0 GPUEB power-on, PTE CC, AXCACHE dev-nonbuf (as before) + address sweep", 4 },
		{ "8.1 PTE AXCACHE WBRWALLOC, no CC (the DDK's non-coherent PTE)", 0x3c00000000000000ull },
		{ "8.2 PTE AXCACHE WBRWALLOC + CC", 0x3c00000000000000ull | 4 },
		{ "8.3 PTE AXCACHE normal non-bufferable", 0x0800000000000000ull },
		{ "8.4 PTE AXCACHE device bufferable", 0x0400000000000000ull },
		{ "8.5 PTE WBRWALLOC, ACE_CTRL NONSECURE_PROT_MATCH (bit 14)", 0x3c00000000000000ull },
		{ "8.6 PTE WBRWALLOC, our MFG_RPC MFG1 + HWAPM on top", 0x3c00000000000000ull },
	};
	const int nsteps = (int)(sizeof(steps) / sizeof(steps[0]));
	int res = -1, n;
	for (n = 0; n < nsteps; n++) {
		IOLog("PVR: ladder %s\n", steps[n].name);
		setPteFlags(steps[n].pte);
		if (n == 5) {
			fAce |= 1ull << 14;
		} else if (n == 6) {
			fAce &= ~(1ull << 14);
			(void)mfg1OnRpc();
			hwapmOn();
		}
		miuClear();
		res = dmaProbe(steps[n].name);
		miuDump(steps[n].name);
		if (res > 0) {
			break;
		}
	}
	IOLog(res > 0 ? "PVR: RESULT: GPU writes reach DRAM after ladder step %s\n" :
	    "PVR: RESULT: GPU writes still lost (last %s)\n", steps[n < nsteps ? n : nsteps - 1].name);
	diagDump(res > 0 ? "pass" : "fail");
}

/* VGPU, AOC, MFG1 (SPM, or MFG_RPC with mp_pvr=6), MFG_TOP, the clock (mp_pvr>=3). */
bool
PVRGPU::powerUp(void)
{
	bool rail = vgpu(fLevel >= 2);
	if (!aoc(true)) {
		return false;
	}
	bool rpc = fLevel == 6 && mfg1OnRpc();
	if (fLevel == 6 && !rpc) {
		IOLog("PVR: MFG1 through MFG_RPC failed: SPM instead\n");
	}
	if (!rpc && !mfg1On()) {
		dumpState(rail ? "MFG1 failed with VGPU on" : "MFG1 failed (VGPU off or unknown)");
		(void)aoc(false);
		return false;
	}
	dumpState("MFG1 on");
	mfgTopInit(rpc);
	readId();
	if (fLevel >= 3 && clockOn()) {
		readId();
	}
	gPVRGPUOn = true;
	return true;
}

void
PVRGPU::powerDown(void)
{
	mfg1Off();
	(void)aoc(false);
	gPVRGPUOn = false;
	dumpState("after power-down");
}

#include "PVRGPUEB.inc"

bool
PVRGPU::start(IOService *provider)
{
	uint32_t on = 0, offAfter = 0;
	PE_parse_boot_argn("mp_pvr", &on, sizeof(on));
	uint32_t gpueb = 0;
	PE_parse_boot_argn("mp_gpueb", &gpueb, sizeof(gpueb));
	if (gpueb) {
		if (gpueb > 3 || on || !IOService::start(provider)) return false;
		gpueb_td.selected = gpueb == 3;
		thread_t thread;
		retain();
		setProperty("GPUEBFirmwareHandshake", "pending");
		if (kernel_thread_start(gpueb_start_thread, this, &thread) != KERN_SUCCESS) {
			release();
			return false;
		}
		thread_deallocate(thread);
		return true;
	}
	if (!on) {
		return false;
	}
	fLevel = on;
	fClockKhz = 26000;
	PE_parse_boot_argn("mp_pvr_off", &offAfter, sizeof(offAfter));
	if (!IOService::start(provider)) {
		return false;
	}
	for (int i = 0; i < R_COUNT; i++) {
		fMap[i] = provider->mapDeviceMemoryWithIndex(i);
		if (fMap[i] == NULL) {
			IOLog("PVR: no register range %d in the ADT node\n", i);
			return false;
		}
		fBase[i] = (vm_offset_t)fMap[i]->getVirtualAddress();
	}
	dumpState("at start");
	if (fLevel >= 8) {
		/*
		 * Run later, from a thread, once the USB link streams the log live: a bus error in one of the new register
		 * reads then still shows the last "PVR:" line (a panic before the link comes up loses the whole log).
		 */
		gPVRGPU = this;
		thread_t th;
		if (kernel_thread_start(session8Thread, this, &th) == KERN_SUCCESS) {
			thread_deallocate(th);
		}
		registerService();
		return true;
	} else if (fLevel == 7) {
		/* GPUEB powers the GPU (VGPU, MTCMOS, clock, MFG_TOP, SYS_BUS_SECURE): then only our test */
		if (ebPowerOn()) {
			gPVRGPUOn = true;
			dumpState("GPUEB power on");
			readId();
			int res = dmaProbe("after GPUEB CMD_POWER_CONTROL");
			diagDump(res > 0 ? "gpueb pass" : "gpueb fail");
			if (res <= 0) {
				writeLadder();
			}
		} else {
			IOLog("PVR: GPUEB path failed: our own power-on (as mp_pvr=6) instead\n");
			fLevel = 6;
		}
	}
	if (!gPVRGPUOn) {
		if (!powerUp()) {
			return false;
		}
		if (fLevel == 4) {
			(void)dmaProbe("mp_pvr=4");
		} else if (fLevel >= 5) {
			writeLadder();
		}
	}
	gPVRGPU = this;
	if (offAfter) {
		powerDown();
	}
	registerService();
	return true;
}

int
pvrgpu_get_info(struct pvrgpu_info *info)
{
	if (gpueb_td.selected) {
		auto &dev = gpueb_td;
		if (!dev.online || !info || !dev.rgx) return -1;
		info->regs_pa = dev.rgx->getPhysicalAddress();
		info->regs_size = dev.rgx->getLength();
		info->regs_va = dev.rgx->getVirtualAddress();
		info->irq = 0x10d; /* devonn's verified RGX provider interrupt */
		info->clock_khz = dev.khz;
		info->trusted_pa = dev.assignment.fw_base;
		info->trusted_size = dev.assignment.fw_size;
		return 0;
	}
	PVRGPU *g = gPVRGPU;
	if (g == NULL || !gPVRGPUOn || info == NULL) {
		return -1;
	}
	info->trusted_pa = 0;
	info->trusted_size = 0;
	info->regs_pa = 0x13000000;
	info->regs_size = 0x100000;
	info->regs_va = (uintptr_t)g->rgxBase();
	info->irq = 0x10d;
	info->clock_khz = g->fClockKhz;
	return 0;
}

int
pvrgpu_set_power(int on)
{
	if (gpueb_td.selected) {
		auto &dev = gpueb_td;
		if (!dev.online) return -1;
		IOLockLock(dev.lock);
		bool ok = (on || !dev.running) && gpueb_power_locked(on != 0);
		IOLockUnlock(dev.lock);
		return ok ? 0 : -1;
	}
	PVRGPU *g = gPVRGPU;
	if (g == NULL) {
		return -1;
	}
	if (on && !gPVRGPUOn) {
		return g->powerUp() ? 0 : -1;
	}
	if (!on && gPVRGPUOn) {
		g->powerDown();
	}
	return 0;
}

#endif /* MT6781 */
