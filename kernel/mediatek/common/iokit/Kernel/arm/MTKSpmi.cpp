/*
 * MT6855 (devonn): the SoC's SPMI master, the AP's path to its PMICs (MT6363 main PMIC, MT6369, MT6685).
 * Matches /arm-io/spmi ("mediatek,mt6855-spmi"): reg 0 = PMIF (0x1c804000), reg 1 = SPMI-MST (0x1c801000).
 * On by default (bus checked on devonn 25 Nov 2026); the boot-arg mi_spmi=0 switches it off. The ADT node:
 * device/motorola/devonn/adt.py (DEVONN_ADT_SPMI).
 *
 * Sources: the stock DT (spmi@1c804000: reg-names "pmif" / "spmimst", interrupts rcs_irq = EINT 222 level high on
 * the pinctrl's EINT, pmif_irq = GIC SPI 0x1f0; pmic@4 mediatek,mt6363, second_pmic@5 mediatek,mt6369) and the
 * Motorola devonn kernel (kernel-mtk android-14-release-u1tos34.1-157-5-13, drivers/spmi/spmi-mtk-pmif-core.c, GPL;
 * only register offsets and the command format are taken from it): "mediatek,mt6855-spmi" uses its mt6xxx table,
 * the AP's software interface is SWINF channel 2 (soc_chan = 2, channel n at 0x800 + 0x40 n):
 *   ACC 0x880 = command, WDATA 0x884, RDATA 0x894, VLD_CLR 0x8a4, STA 0x8a8 (FSM = STA bits 3:1; 0 idle,
 *   6 = waiting for valid-clear after a read).
 *   command = opcode << 30 | write << 29 | sid << 24 | (bytes - 1) << 16 | addr, opcode 3 = extended register
 *   long (16-bit address), the one the PMIC regmaps use.
 * LK sets up the PMIF, its clocks and the SPMI-MST; this driver only uses channel 2, as Linux does. Each access is
 * polled (a few microseconds); the PMIF interrupt and the PMICs' RCS interrupt (EINT 222, SPMI-MST
 * SLV_x_EINT bytes per slave) are not used yet.
 *
 * Writes go only to the registers of gSpmiWritable below (refused and logged otherwise) and are read back.
 * Regulator voltage/enable registers are in it only where a driver asked for them (Wi-Fi), never written here.
 *
 * Children of the node (e.g. "mt6363-keys") are published as MiOSDTNub nubs (MT6358PMIC.h). C API and slave ids:
 * MTKSpmi.h. Link command "spmi SID ADDR [N]" (bsd/dev/usb_link.c) reads through it.
 */
#include <pexpert/arm64/board_config.h>

#if defined(MT6781)
#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOLocks.h>
#include <pexpert/pexpert.h>

#include "MTKSpmi.h"
#include "MT6358PMIC.h"         /* MiOSDTNub */
#include <sys/sysctl.h>

extern "C" void mt6855_cpufreq_start(void);                 /* osfmk/arm64/mt6855_cpufreq.c */
extern "C" void mtk_scp_start(void);                        /* bsd/dev/mtk_scp.c: the sensor hub, mt6855_scp.c here */
extern "C" void mtk_cam_start(void);                        /* bsd/dev/mtk_cam.c: the cameras, devonn_cam.c here */
extern "C" void mt6855_therm_start(void);                   /* bsd/dev/mt6855_thermal.c: temperatures (mi_therm55) */
extern "C" void mtk_torch_start(void);                      /* bsd/dev/mtk_torch.c: the flash LED as a torch (AW36515 here) */
extern "C" void mt6855_cpufreq_status(char *s, size_t len);

/* sysctl kern.mios_cpufreqhw: the MT6855 CPU governor's state (MT6855 only: it starts here) */
static int
sysctl_mios_cpufreqhw(__unused struct sysctl_oid *oidp, __unused void *arg1, __unused int arg2, struct sysctl_req *req)
{
	char s[224];
	mt6855_cpufreq_status(s, sizeof(s));
	return SYSCTL_OUT(req, s, strlen(s) + 1);
}
SYSCTL_PROC(_kern, OID_AUTO, mios_cpufreqhw, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 0,
    sysctl_mios_cpufreqhw, "A", "MT6855 cpufreq-hw governor");

#define PMIF_INIT_DONE          0x000
#define PMIF_INF_EN             0x024
#define PMIF_ARB_EN             0x150
#define PMIF_SWINF_ACC          0x880   /* channel 2 */
#define PMIF_SWINF_WDATA        0x884
#define PMIF_SWINF_RDATA        0x894
#define PMIF_SWINF_VLD_CLR      0x8a4
#define PMIF_SWINF_STA          0x8a8

#define SWINF_FSM(x)            (((x) >> 1) & 7)
#define SWINF_IDLE              0
#define SWINF_WFVLDCLR          6

#define SPMI_CMD_EXT_LONG       3u
#define SPMI_CMD(wr, sid, len, addr) \
	((SPMI_CMD_EXT_LONG << 30) | ((wr) ? (1u << 29) : 0) | ((sid) << 24) | (((len) - 1) << 16) | (addr))

#define SPMIMST_SLV_3_0_EINT    0x020   /* RCS interrupt status, one byte per slave */
#define SPMIMST_SLV_7_4_EINT    0x024
#define SPMIMST_DBG             0x0fc

/* MT6363 (include/linux/mfd/mt6363/registers.h, mtk-spmi-pmic.c) */
#define MT6363_HWCID_L          0x008
#define MT6363_SWCID_H          0x00b
#define MT6363_TOPSTATUS        0x01e
#define MT6363_TOP_INT_STATUS1  0x04e
#define MT6363_PSC_TOP_INT_CON0 0x90f   /* +1 SET, +2 CLR; bit 0 pwrkey, 1 homekey, 2 homekey_2, 3 pwrkey_r, 4 homekey_r */
#define MT6363_PSC_TOP_INT_STATUS0 0x91b /* write 1 to clear */

/* SET / CLR / write-1-to-clear registers: written whole, only the value's 1 bits act (no read-modify-write). */
#define SPMI_W_BITS             0xffff

/* Writable registers: sid, address, mask of the bits a caller may change (an update outside it is refused). */
struct SpmiWritable {
	uint8_t  sid;
	uint16_t addr;
	uint16_t last;          /* 0: just addr; SPMI_W_BITS: a SET/CLR/W1C register; else the range addr..last */
	uint8_t  mask;          /* SPMI_W_BITS entries: the bits a write may set */
	const char *what;
};
static const SpmiWritable gSpmiWritable[] = {
	/* MT6363 keys (MT6363Keys.cpp): PSC interrupt enables (CON0, SET, CLR) and status (W1C) */
	{ SPMI_SID_MT6363, MT6363_PSC_TOP_INT_CON0, 0, 0x3f, "psc int con0" },
	{ SPMI_SID_MT6363, MT6363_PSC_TOP_INT_CON0 + 1, SPMI_W_BITS, 0x3f, "psc int set" },
	{ SPMI_SID_MT6363, MT6363_PSC_TOP_INT_CON0 + 2, SPMI_W_BITS, 0x3f, "psc int clr" },
	{ SPMI_SID_MT6363, MT6363_PSC_TOP_INT_STATUS0, SPMI_W_BITS, 0x3f, "psc int status" },
	/* GPU (PVRGPU.cpp, mi_pvr=2 and up): VGPU = MT6363 VBUCK5 (mt6363-regulator.h): its enable bit
	 * (RG_BUCK_VBUCK5_EN 0x240 bit 5) and its voltage (RG_BUCK_VBUCK5_VOSEL 0x251, 0 V + 6.25 mV/step, linear range
	 * 0..191; LK leaves 0x60 = 0.60 V). PVRGPU writes only 0x64 = 0.625 V there (gpufreq_mt6855.h OPP 36, 390 MHz). */
	{ SPMI_SID_MT6363, 0x240, 0, 0x20, "VGPU (VBUCK5) en" },
	{ SPMI_SID_MT6363, 0x251, 0, 0xff, "VGPU (VBUCK5) vosel" },
	/* Devonn audio clock and MTKAIF serial codec interface (MT6369 and MT6685). */
	{ SPMI_SID_MT6369, 0x00c7, 0, 0x38, "clock pad" },
	{ SPMI_SID_MT6369, 0x00ca, 0, 0x3f, "MOSI pads" },
	{ SPMI_SID_MT6369, 0x00cd, 0, 0x07, "sync pad" },
	{ SPMI_SID_MT6369, 0x00d0, 0, 0x3f, "MISO pads" },
	{ SPMI_SID_MT6369, 0x23bc, 0, 0x10, "protocol" },
	{ SPMI_SID_MT6369, 0x23bd, 0, 0x02, "protocol clock" },
	{ SPMI_SID_MT6369, 0x23d3, 0, 0x13, "TX FIFO" },
	{ SPMI_SID_MT6369, 0x2514, 0, 0x01, "26 MHz clock" },
	{ SPMI_SID_MT6369, 0x25a0, 0, 0x30, "analog bias and ADC clock" },
	{ SPMI_SID_MT6369, 0x230c, 0, 0x66, "audio gates" },
	{ SPMI_SID_MT6369, 0x23d0, 0, 0xff, "data lane 0" },
	{ SPMI_SID_MT6369, 0x23d1, 0, 0xff, "data lane 1" },
	{ SPMI_SID_MT6685, 0x079e, 0, 0x04, "audio clock output" },
	{ SPMI_SID_MT6369, 0x250e, 0, 0x0e, "ADC clock source" },
	{ SPMI_SID_MT6369, 0x25a2, 0, 0x25, "encoder local supply" },
	{ SPMI_SID_MT6369, 0x2519, 0, 0x71, "handset mic bias" },
	{ SPMI_SID_MT6369, 0x2508, 0, 0xc7, "left mic preamp" },
	{ SPMI_SID_MT6369, 0x2509, 0, 0x77, "left ADC and gain" },
	{ SPMI_SID_MT6369, 0x238f, 0, 0xb5, "capture clocks" },
	{ SPMI_SID_MT6369, 0x2388, 0, 0x01, "codec AFE enable" },
	{ SPMI_SID_MT6369, 0x238a, 0, 0x84, "analog mic source" },
	{ SPMI_SID_MT6369, 0x238b, 0, 0x01, "uplink samples" },
	{ SPMI_SID_MT6369, 0x23de, 0, 0x0f, "uplink channel assignment" },
	/* Wi-Fi (asked for by the CONNSYS bring-up; addresses from its MT6855 notes, not checked here) */
	{ SPMI_SID_MT6363, 0x1bcd, 0, 0xff, "VRFIO18 en" },
	{ SPMI_SID_MT6363, 0x1f2c, 0, 0xff, "VRFIO18 vosel" },
	{ SPMI_SID_MT6363, 0x1d07, 0, 0xff, "VCN13 en" },
	{ SPMI_SID_MT6369, 0x1c3f, 0, 0xff, "VCN33_1 en" },
	{ SPMI_SID_MT6369, 0x1db1, 0, 0xff, "VCN33_1 vosel" },
	{ SPMI_SID_MT6369, 0x1c4d, 0, 0xff, "VCN33_2 en" },
	{ SPMI_SID_MT6369, 0x1db5, 0, 0xff, "VCN33_2 vosel" },
	{ SPMI_SID_MT6685, 0x039e, 0, 0xff, "MT6685 protect key L" },
	{ SPMI_SID_MT6685, 0x039f, 0, 0xff, "MT6685 protect key H" },
	{ SPMI_SID_MT6685, 0x1c92, 0, 0xff, "MT6685 clock buffer" },
	/* Wi-Fi: the rails' RC6-9 / HW0 OP_EN, OP_CFG, OP_MODE registers (stock mt6855.c consys_hw_vcn18/vcn33/vcn28
	 * control, via the Wi-Fi bring-up's notes; not checked here) */
	{ SPMI_SID_MT6363, 0x1bd2, 0x1bda, 0xff, "VRFIO18 RC/HW0 op" },
	{ SPMI_SID_MT6363, 0x1d14, 0x1d1c, 0xff, "VCN13 RC/HW0 op" },
	{ SPMI_SID_MT6369, 0x1c44, 0x1c4c, 0xff, "VCN33_1 RC/HW0 op" },
	{ SPMI_SID_MT6369, 0x1c52, 0x1c5a, 0xff, "VCN33_2 RC/HW0 op" },
};

OSDefineMetaClassAndStructors(MTKSpmi, IOService);

static MTKSpmi *gMTKSpmi;
extern "C" int mios_rtc_read(uint64_t *secs);
static bool gMTKSpmiOff;

bool
MTKSpmi::start(IOService *provider)
{
	uint32_t on = 1;
	PE_parse_boot_argn("mi_spmi", &on, sizeof(on));
	if (!on) {
		gMTKSpmiOff = true;
		IOLog("SPMI: off (mi_spmi=0)\n");
		return false;
	}
	if (!IOService::start(provider)) {
		return false;
	}
	fLock = IOLockAlloc();
	fMap = provider->mapDeviceMemoryWithIndex(0);
	fMstMap = provider->mapDeviceMemoryWithIndex(1);
	if (fLock == NULL || fMap == NULL || fMstMap == NULL) {
		IOLog("SPMI: cannot map registers\n");
		gMTKSpmiOff = true;
		return false;
	}
	fRegs = (vm_offset_t)fMap->getVirtualAddress();
	fMst = (vm_offset_t)fMstMap->getVirtualAddress();
	volatile uint32_t *mst = (volatile uint32_t *)fMst;

	IOLog("SPMI: pmif init_done 0x%x inf_en 0x%x arb_en 0x%x swinf2 sta 0x%x, mst dbg 0x%x eint 0x%08x 0x%08x\n",
	    rd32(PMIF_INIT_DONE), rd32(PMIF_INF_EN), rd32(PMIF_ARB_EN), rd32(PMIF_SWINF_STA),
	    mst[SPMIMST_DBG / 4], mst[SPMIMST_SLV_3_0_EINT / 4], mst[SPMIMST_SLV_7_4_EINT / 4]);

	/* Self test: the chip ids of the three slaves (HWCID_L/H, SWCID_L/H at 0x8..0xb). Measured 25 Nov 2026:
	 * MT6363 0x6330, MT6369 0x6921, MT6685 0x8530; PMIF init_done 1, inf_en/arb_en 0xfd5f, channel 2 idle 0x8441. */
	static const struct { uint8_t sid; const char *name; } slaves[] = {
		{ SPMI_SID_MT6363, "MT6363" }, { SPMI_SID_MT6369, "MT6369" }, { SPMI_SID_MT6685, "MT6685" },
	};
	bool mainOK = false;
	for (unsigned int i = 0; i < sizeof(slaves) / sizeof(slaves[0]); i++) {
		uint8_t id[4] = { 0 };
		IOReturn ret = read(slaves[i].sid, MT6363_HWCID_L, id, 4);
		IOLog("SPMI: sid %u (%s): hwcid 0x%02x%02x swcid 0x%02x%02x (%d)\n", slaves[i].sid, slaves[i].name,
		    id[1], id[0], id[3], id[2], ret);
		if (slaves[i].sid == SPMI_SID_MT6363 && ret == kIOReturnSuccess && id[1] == 0x63) {
			mainOK = true;
		}
	}
	uint8_t top = 0, topint = 0, con = 0, sta = 0;
	read(SPMI_SID_MT6363, MT6363_TOPSTATUS, &top);
	read(SPMI_SID_MT6363, MT6363_TOP_INT_STATUS1, &topint);
	read(SPMI_SID_MT6363, MT6363_PSC_TOP_INT_CON0, &con);
	read(SPMI_SID_MT6363, MT6363_PSC_TOP_INT_STATUS0, &sta);
	IOLog("SPMI: MT6363 topstatus 0x%02x top_int_status1 0x%02x psc con0 0x%02x status0 0x%02x, %u timeouts\n",
	    top, topint, con, sta, fTimeouts);
	if (!mainOK) {
		IOLog("SPMI: MT6363 not found, not publishing the bus\n");
		gMTKSpmiOff = true;
		return false;
	}
	gMTKSpmi = this;
	uint64_t utc = 0;
	if (mios_rtc_read(&utc) == 0) {
		IOLog("RTC: MT6685 calendar %llu s since 1970 (UTC)\n", utc);
		publishResource("IORTC");
	}
	registerService();
	MiOSDTNub::publishChildren(this, provider);
	mt6855_cpufreq_start();         /* CPU frequency (cpufreq-hw): MT6855 only, as this driver is */
	mtk_scp_start();                /* the sensor hub on the SCP (mi_sensor_steps; MTKPwrap starts it on the MT6781) */
	mtk_cam_start();                /* the cameras (mi_cam_steps; MTKPwrap starts them on the MT6781) */
	mt6855_therm_start();           /* temperatures, read only (mi_therm55) */
	mtk_torch_start();              /* the torch (mi_torch_steps; mtk_audio.c starts it on the MT6781) */
	return true;
}

/* ~10 ms. */
bool
MTKSpmi::waitState(uint32_t state)
{
	for (int i = 0; i < 10000; i++) {
		if (SWINF_FSM(rd32(PMIF_SWINF_STA)) == state) {
			return true;
		}
		IODelay(1);
	}
	fTimeouts++;
	return false;
}

/* One extended-long read returns at most 2 valid bytes here (a 4-byte read of the MT6363's 0x8..0xb gave
 * 30 63 00 00, byte by byte 30 63 30 63): longer reads are split. */
IOReturn
MTKSpmi::read(uint32_t sid, uint32_t addr, uint8_t *buf, uint32_t len)
{
	if (buf == NULL || sid > 15 || addr > 0xffff || addr + len > 0x10000 || len < 1 || len > 4) {
		return kIOReturnBadArgument;
	}
	IOReturn ret = kIOReturnSuccess;
	IOLockLock(fLock);
	for (uint32_t done = 0; done < len && ret == kIOReturnSuccess; done += 2) {
		uint32_t n = len - done > 2 ? 2 : len - done;
		ret = kIOReturnTimeout;
		if (SWINF_FSM(rd32(PMIF_SWINF_STA)) == SWINF_WFVLDCLR) {
			wr32(PMIF_SWINF_VLD_CLR, 1);    /* a previous read left it waiting */
		}
		if (waitState(SWINF_IDLE)) {
			wr32(PMIF_SWINF_ACC, SPMI_CMD(false, sid, n, addr + done));
			if (waitState(SWINF_WFVLDCLR)) {
				uint32_t data = rd32(PMIF_SWINF_RDATA);
				for (uint32_t i = 0; i < n; i++) {
					buf[done + i] = (uint8_t)(data >> (8 * i));
				}
				wr32(PMIF_SWINF_VLD_CLR, 1);
				ret = kIOReturnSuccess;
			}
		}
	}
	IOLockUnlock(fLock);
	return ret;
}

bool
MTKSpmi::writeAllowed(uint32_t sid, uint32_t addr, uint8_t mask, uint8_t value)
{
	for (unsigned int i = 0; i < sizeof(gSpmiWritable) / sizeof(gSpmiWritable[0]); i++) {
		const SpmiWritable *w = &gSpmiWritable[i];
		uint32_t last = w->last && w->last != SPMI_W_BITS ? w->last : w->addr;
		if (w->sid != sid || addr < w->addr || addr > last) {
			continue;
		}
		if (w->last == SPMI_W_BITS) {
			return mask == 0xff && (value & ~w->mask) == 0;
		}
		return (mask & ~w->mask) == 0;
	}
	return false;
}

/* fLock held. */
IOReturn
MTKSpmi::writeLocked(uint32_t sid, uint32_t addr, uint8_t value)
{
	if (SWINF_FSM(rd32(PMIF_SWINF_STA)) == SWINF_WFVLDCLR) {
		wr32(PMIF_SWINF_VLD_CLR, 1);
	}
	if (!waitState(SWINF_IDLE)) {
		return kIOReturnTimeout;
	}
	wr32(PMIF_SWINF_WDATA, value);
	wr32(PMIF_SWINF_ACC, SPMI_CMD(true, sid, 1, addr));
	return waitState(SWINF_IDLE) ? kIOReturnSuccess : kIOReturnTimeout;
}

bool
MTKSpmi::isBitwise(uint32_t sid, uint32_t addr)
{
	for (unsigned int i = 0; i < sizeof(gSpmiWritable) / sizeof(gSpmiWritable[0]); i++) {
		if (gSpmiWritable[i].sid == sid && gSpmiWritable[i].addr == addr && gSpmiWritable[i].last == SPMI_W_BITS) {
			return true;
		}
	}
	return false;
}

IOReturn
MTKSpmi::write(uint32_t sid, uint32_t addr, uint8_t value)
{
	return update(sid, addr, 0xff, value);
}

IOReturn
MTKSpmi::update(uint32_t sid, uint32_t addr, uint8_t mask, uint8_t value)
{
	if (sid > 15 || addr > 0xffff || !writeAllowed(sid, addr, mask, value)) {
		IOLog("SPMI: refused write sid %u 0x%04x mask 0x%02x <- 0x%02x\n", sid, addr, mask, value);
		return kIOReturnNotPermitted;
	}
	uint8_t old = 0, now = 0;
	IOReturn ret = kIOReturnSuccess;
	if (mask != 0xff && !isBitwise(sid, addr)) {
		ret = read(sid, addr, &old);
	}
	if (ret != kIOReturnSuccess) {
		return ret;
	}
	uint8_t v = (uint8_t)((old & ~mask) | (value & mask));
	IOLockLock(fLock);
	ret = writeLocked(sid, addr, v);
	IOLockUnlock(fLock);
	/* status registers (write 1 to clear) do not read back what was written */
	/* SET/CLR/W1C registers and the MT6685's protection key (write-only) do not read back what was written */
	bool noReadback = isBitwise(sid, addr) || (sid == SPMI_SID_MT6685 && (addr == 0x039e || addr == 0x039f));
	if (ret == kIOReturnSuccess && noReadback) {
		read(sid, addr, &now);
		IOLog("SPMI: wrote sid %u 0x%04x <- 0x%02x (reads 0x%02x)\n", sid, addr, v, now);
	} else if (ret == kIOReturnSuccess) {
		if (read(sid, addr, &now) != kIOReturnSuccess || ((now ^ v) & mask) != 0) {
			ret = kIOReturnIOError;
		}
	}
	if (ret != kIOReturnSuccess) {
		IOLog("SPMI: write sid %u 0x%04x 0x%02x -> 0x%02x (reads 0x%02x) FAILED (%d)\n", sid, addr, old, v, now,
		    ret);
	}
	return ret;
}

MTKSpmi *
MTKSpmi::wait(void)
{
	static bool waited;     /* only the first caller waits for a driver that never comes (no node) */
	for (int i = 0; i < 100 && gMTKSpmi == NULL && !gMTKSpmiOff && !waited; i++) {
		IOSleep(50);
	}
	waited = true;
	return gMTKSpmi;
}

extern "C" int
mtk_spmi_ready(void)
{
	return gMTKSpmi != NULL;
}

extern "C" int
mtk_spmi_read(uint32_t sid, uint32_t addr, uint8_t *value)
{
	MTKSpmi *s = MTKSpmi::wait();
	if (s == NULL) {
		return -1;
	}
	return s->read(sid, addr, value, 1) == kIOReturnSuccess ? 0 : -2;
}

extern "C" int
mtk_spmi_update(uint32_t sid, uint32_t addr, uint8_t mask, uint8_t value)
{
	MTKSpmi *s = MTKSpmi::wait();
	if (s == NULL) {
		return -1;
	}
	IOReturn ret = s->update(sid, addr, mask, value);
	return ret == kIOReturnSuccess ? 0 : ret == kIOReturnNotPermitted ? -3 : -2;
}

extern "C" int
mtk_spmi_write(uint32_t sid, uint32_t addr, uint8_t value)
{
	return mtk_spmi_update(sid, addr, 0xff, value);
}

#else /* !MT6781 */
#include <stdint.h>
extern "C" int mtk_spmi_read(uint32_t, uint32_t, uint8_t *) { return -1; }
extern "C" int mtk_spmi_write(uint32_t, uint32_t, uint8_t) { return -1; }
extern "C" int mtk_spmi_update(uint32_t, uint32_t, uint8_t, uint8_t) { return -1; }
extern "C" int mtk_spmi_ready(void) { return 0; }
#endif
