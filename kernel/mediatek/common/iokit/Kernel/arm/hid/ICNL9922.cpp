/*
 * Mapple (MT6855, moto g power 5G 2023 "devonn"): the touch half of the Chipone ICNL9922 TDDI as the built-in touch
 * screen. Matches the ADT node 'touch' ("chipone,icnl9922"); a MappleHIDTouch, like ILI7807S.cpp.
 *
 * Wiring (devonn-touch.dtsi, Motorola kernel-mtk MMI-T3TDS33.16-78-2-2): SPI3's pins GPIO73 CLK, 74 CS, 75 MOSI,
 * 76 MISO, driven by hand here as GPIOs (mode 0, MSB first; the driver Android runs uses SPI3 at 6 MHz, mode 0);
 * interrupt GPIO22 = EINT 22, falling edge (MTKEINT.cpp's multi-block layout); reset GPIO3, left high.
 *
 * The chip has no flash. Its firmware (vendor/firmware/ICNL9922.bin, 78088 bytes, single section) goes into its SRAM
 * at every power-up. At start the chip is asked for its firmware ID over TCS; 0x9922 means a firmware already runs and
 * is kept. Otherwise a thread waits for the root file system, reads FW_PATH and downloads it as Motorola's
 * chipone_tddi_fhd_mmi does (cts_update_firmware, cts_sram_writesb_check_crc_retry, cts_enter_normal_mode):
 *   program mode: CC 33 55 5A, 5 ms, CURRENT_MODE (0x30011) & 7 == 2; HW ID (0x30000) & ~0xf == 0x990220;
 *   the file to SRAM 0 (writes 60 A2 A1 A0 data..., reads 61 A2 A1 A0, data after one more byte), read back;
 *   the boot block at 0x1fff0: 5A 55 33 CC, 0, CRC-32 (0x04C11DB7, MSB first, init 0) of the file, its size;
 *   BOOT_MODE (0x30010) = 3 (SRAM), 30 ms, then the firmware ID over TCS.
 *
 * TCS (cts_tcs.c): a 7-byte header <addr F1 read / F0 write, cmd LE16, length LE16, CRC-16 LE16 of the first five>;
 * cmd = 1 << 14 (read) or 1 << 13 (write) | class << 8 | id; CRC-16 poly 0x8005, MSB first, init 0. A command: header
 * (and for a write the data and its CRC-16) in one chip-select frame, 100 us, then length + 5 bytes in a second:
 * data, error code, cmd, CRC-16 of all before it. The touch report (TP_DATA_COORDINATES, 1/3) is one full-duplex
 * frame of 117 bytes clocked in while the header goes out: vkey, count, then 10 x <id, x LE16, y LE16, pressure,
 * event (1 down, 2 move, 3 stay, 4 up)>, ..., CRC-16 of the first 115 in the last two. No acknowledge needed.
 *
 * Boot-args: mp_cts_touch=0 leaves the chip alone (mp_touch=0 only drops the stand-in touch screen); mp_touchlog=1 logs every landing and lifting; mp_cts_fw=0 never
 * downloads (only uses a running firmware).
 * ADT: spi-gpios <mosi miso clk cs>, reset-gpios <rst>, interrupts/interrupt-parent (MTKEINT, <22 falling>),
 * panel-size <w h>. GPIO registers through the gpio node's reg (MTKIO.cpp), same layout as MT6781's.
 *
 * Protocol facts from Motorola's chipone_tddi_fhd_mmi (GPL), read, not copied.
 */
#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOInterruptEventSource.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <kern/clock.h>
#include <pexpert/pexpert.h>
#include <sys/proc.h>
#include <sys/vnode.h>
#include <sys/fcntl.h>

#include "MappleHIDTouch.h"

/*
 * Set by bsd_init once the root is mounted (after kernproc's file descriptor table and its locks exist). The loader
 * must not call vnode_open before: with cpus=8 it ran on another core while bsd_init was still early and panicked in
 * namei on kernproc's uninitialised dirs lock ("Taking non-sleepable RW lock with preemption enabled").
 */
extern "C" vnode_t rootvnode;
#include "../MTKIO.h"

#define GPIO_DIR_SET    0x004
#define GPIO_DIR_CLR    0x008
#define GPIO_DOUT_SET   0x104
#define GPIO_DOUT_CLR   0x108
#define GPIO_DIN        0x200
#define GPIO_MODE       0x300                   /* four bits a pin, eight pins per 0x10 */

#define FW_PATH         "/usr/share/firmware/touch/ICNL9922.bin"
#define FW_MAX          0x20000
#define FW_WAIT_S       1200                    /* for the root file system */
#define XFER_MAX        4096                    /* SRAM bytes per program-mode frame */

#define PRG_WR          0x60
#define PRG_RD          0x61
#define REG_HWID        0x30000
#define REG_BOOT_MODE   0x30010
#define REG_CUR_MODE    0x30011
#define HWID_9922       0x990220
#define FWID_9922       0x9922
#define BOOT_BLOCK      0x1fff0

#define TCS_RD          0xF1
#define TCS_WR          0xF0
#define TCS_CMD(cls, id) ((uint16_t)((cls) << 8 | (id)))
#define CMD_FW_ID       TCS_CMD(0, 3)
#define CMD_FW_VER      TCS_CMD(0, 5)
#define CMD_XY_INFO     TCS_CMD(0, 7)
#define CMD_TOUCH       TCS_CMD(1, 3)

#define TOUCH_MAX       10
#define TOUCH_LEN       (2 + 7 * TOUCH_MAX)     /* 72 used of the 112 */
#define REPORT_LEN      117
#define BAD_LOGGED      20

class ICNL9922 : public MappleHIDTouch {
	OSDeclareDefaultStructors(ICNL9922);

public:
	virtual bool start(IOService *provider) APPLE_KEXT_OVERRIDE;
	virtual IOWorkLoop *getWorkLoop(void) const APPLE_KEXT_OVERRIDE;

protected:
	virtual OSString *getProduct() APPLE_KEXT_OVERRIDE { return OSString::withCString("ICNL9922"); }
	virtual UInt32 getVendorID() APPLE_KEXT_OVERRIDE { return 0x3a8d; }        /* Chipone (synthetic) */
	bool supportsWakeTap(void) const override { return true; }
	virtual UInt32 getProductID() APPLE_KEXT_OVERRIDE { return 0x9922; }

private:
	static void interruptOccurred(OSObject *owner, IOInterruptEventSource *src, int count);
	static void loaderThread(void *arg, wait_result_t wr);
	void readReport(void);

	inline uint32_t rd(uint32_t off) { return *(volatile uint32_t *)(fGPIO + off); }
	inline void wr(uint32_t off, uint32_t v) { *(volatile uint32_t *)(fGPIO + off) = v; }
	inline void pinSet(uint32_t pin, bool high) { wr((high ? GPIO_DOUT_SET : GPIO_DOUT_CLR) + 0x10 * (pin / 32), 1u << (pin % 32)); }
	inline uint32_t pinGet(uint32_t pin) { return (rd(GPIO_DIN + 0x10 * (pin / 32)) >> (pin % 32)) & 1; }
	uint32_t pinMode(uint32_t pin, int func);
	void pinsByHand(void);
	void xfer(const uint8_t *tx, uint32_t txLen, uint8_t *rx, uint32_t len);

	bool tcsRead(uint16_t cmd, uint8_t *data, uint16_t len);
	bool fwId(uint16_t *id);
	bool prgEnter(void);
	void prgWrite(uint32_t addr, const uint8_t *src, uint32_t len);
	void prgRead(uint32_t addr, uint8_t *dst, uint32_t len);
	bool download(void);

	IOWorkLoop *fWorkLoop;
	IOInterruptEventSource *fInterrupt;
	IOMemoryMap *fGPIOMap;
	vm_offset_t fGPIO;
	uint32_t fMO, fMI, fCLK, fCS, fRST, fINT;
	uint32_t fResX, fResY, fPanelW, fPanelH;
	uint32_t fLog, fAllowFw, fBad, fReports;
	bool fReady;
	bool fEarly;    /* sample MISO before the clock rises (the chip shifts on the rising edge) */
	bool fWasDown[TOUCH_MAX];
	uint8_t *fFw;
	uint32_t fFwLen;
	uint8_t fBuf[XFER_MAX + 8];
};

OSDefineMetaClassAndStructors(ICNL9922, MappleHIDTouch);

static uint32_t
dtU32(IOService *provider, const char *key, unsigned int index, uint32_t dflt)
{
	OSData *d = OSDynamicCast(OSData, provider->getProperty(key));
	return (d != NULL && d->getLength() >= 4 * (index + 1)) ? ((const uint32_t *)d->getBytesNoCopy())[index] : dflt;
}

/* CRC-16 poly 0x8005, MSB first, init 0, no final xor (cts_crc16) */
static uint16_t
crc16(const uint8_t *p, uint32_t n)
{
	uint16_t crc = 0;
	while (n--) {
		crc ^= (uint16_t)(*p++ << 8);
		for (int b = 0; b < 8; b++) {
			crc = (crc & 0x8000) ? (uint16_t)(crc << 1 ^ 0x8005) : (uint16_t)(crc << 1);
		}
	}
	return crc;
}

/* CRC-32 poly 0x04C11DB7, MSB first, init 0, no final xor (cts_crc32) */
static uint32_t
crc32msb(const uint8_t *p, uint32_t n)
{
	uint32_t crc = 0;
	while (n--) {
		crc ^= (uint32_t)*p++ << 24;
		for (int b = 0; b < 8; b++) {
			crc = (crc & 0x80000000u) ? (crc << 1 ^ 0x04C11DB7u) : (crc << 1);
		}
	}
	return crc;
}

IOWorkLoop *
ICNL9922::getWorkLoop(void) const
{
	return fWorkLoop;
}

/* Sets pin's mode, returns the one it had. */
uint32_t
ICNL9922::pinMode(uint32_t pin, int func)
{
	uint32_t reg = GPIO_MODE + 0x10 * (pin / 8), shift = (pin % 8) * 4;
	uint32_t old = (rd(reg) >> shift) & 0xf;
	if (func >= 0) {
		wr(reg, (rd(reg) & ~(0xfu << shift)) | ((uint32_t)func << shift));
	}
	return old;
}

/* Levels first, then directions, then mode 0 (GPIO) taken from SPI3's function 2. INT: input, GPIO (EINT 22). */
void
ICNL9922::pinsByHand(void)
{
	uint32_t was[4] = { pinMode(fCLK, -1), pinMode(fCS, -1), pinMode(fMO, -1), pinMode(fMI, -1) };
	pinSet(fCS, true);
	pinSet(fCLK, false);
	pinSet(fMO, false);
	wr(GPIO_DIR_SET + 0x10 * (fCS / 32), 1u << (fCS % 32));
	wr(GPIO_DIR_SET + 0x10 * (fCLK / 32), 1u << (fCLK % 32));
	wr(GPIO_DIR_SET + 0x10 * (fMO / 32), 1u << (fMO % 32));
	wr(GPIO_DIR_CLR + 0x10 * (fMI / 32), 1u << (fMI % 32));
	wr(GPIO_DIR_CLR + 0x10 * (fINT / 32), 1u << (fINT % 32));
	pinMode(fCS, 0);
	pinMode(fCLK, 0);
	pinMode(fMO, 0);
	pinMode(fMI, 0);
	uint32_t intWas = pinMode(fINT, 0);
	IOLog("CTS: pins clk %u cs %u mosi %u miso %u had modes %u %u %u %u, int %u mode %u level %u, rst %u level %u\n",
	    fCLK, fCS, fMO, fMI, was[0], was[1], was[2], was[3], fINT, intWas, pinGet(fINT), fRST, pinGet(fRST));
}

/*
 * One chip-select frame: txLen bytes of tx then zeros, len bytes in all; rx NULL keeps nothing. MOSI is set while the
 * clock is low. MISO: sampled just before the clock rises (fEarly, the default) -- sampled after the rise, every read
 * came back one bit late (V1 on the phone: CUR_MODE 2 read as 4, HWID 0x990220 as 0x320540, i.e. the whole stream
 * shifted left by one bit), so by the time a GPIO read lands the chip has already moved to the next bit.
 */
void
ICNL9922::xfer(const uint8_t *tx, uint32_t txLen, uint8_t *rx, uint32_t len)
{
	pinSet(fCS, false);
	(void)pinGet(fMI);
	for (uint32_t i = 0; i < len; i++) {
		uint8_t out = i < txLen ? tx[i] : 0, in = 0;
		for (int bit = 7; bit >= 0; bit--) {
			pinSet(fMO, (out >> bit) & 1);
			if (fEarly) {
				in = (uint8_t)(in << 1 | pinGet(fMI));
				pinSet(fCLK, true);
			} else {
				pinSet(fCLK, true);
				in = (uint8_t)(in << 1 | pinGet(fMI));
			}
			pinSet(fCLK, false);
		}
		if (rx != NULL) {
			rx[i] = in;
		}
	}
	pinSet(fCS, true);
	(void)pinGet(fMI);
}

/* TCS read: header frame, 100 us, then len + 5 bytes (data, ecode, cmd, crc). */
bool
ICNL9922::tcsRead(uint16_t cmd, uint8_t *data, uint16_t len)
{
	uint8_t h[7];
	uint16_t c = (uint16_t)(1u << 14 | cmd);
	h[0] = TCS_RD;
	h[1] = (uint8_t)c;
	h[2] = (uint8_t)(c >> 8);
	h[3] = (uint8_t)len;
	h[4] = (uint8_t)(len >> 8);
	uint16_t hc = crc16(h, 5);
	h[5] = (uint8_t)hc;
	h[6] = (uint8_t)(hc >> 8);
	if (len + 5u > sizeof(fBuf)) {
		return false;
	}
	xfer(h, sizeof(h), NULL, sizeof(h));
	IODelay(100);
	uint32_t n = len + 5u;
	xfer(NULL, 0, fBuf, n);
	uint16_t got = (uint16_t)(fBuf[n - 2] | fBuf[n - 1] << 8);
	if (crc16(fBuf, n - 2) != got || fBuf[len] != 0) {
		return false;
	}
	memcpy(data, fBuf, len);
	return true;
}

bool
ICNL9922::fwId(uint16_t *id)
{
	uint8_t d[4];
	if (!tcsRead(CMD_FW_ID, d, sizeof(d))) {
		return false;
	}
	*id = (uint16_t)(d[0] | d[1] << 8);
	return true;
}

void
ICNL9922::prgWrite(uint32_t addr, const uint8_t *src, uint32_t len)
{
	while (len) {
		uint32_t n = MIN(len, (uint32_t)XFER_MAX);
		fBuf[0] = PRG_WR;
		fBuf[1] = (uint8_t)(addr >> 16);
		fBuf[2] = (uint8_t)(addr >> 8);
		fBuf[3] = (uint8_t)addr;
		memcpy(fBuf + 4, src, n);
		xfer(fBuf, n + 4, NULL, n + 4);
		addr += n;
		src += n;
		len -= n;
	}
}

void
ICNL9922::prgRead(uint32_t addr, uint8_t *dst, uint32_t len)
{
	while (len) {
		uint32_t n = MIN(len, (uint32_t)XFER_MAX);
		uint8_t h[4] = { PRG_RD, (uint8_t)(addr >> 16), (uint8_t)(addr >> 8), (uint8_t)addr };
		xfer(h, sizeof(h), fBuf, n + 5);
		memcpy(dst, fBuf + 5, n);
		addr += n;
		dst += n;
		len -= n;
	}
}

bool
ICNL9922::prgEnter(void)
{
	static const uint8_t magic[4] = { 0xCC, 0x33, 0x55, 0x5A };
	uint8_t mode = 0, hw[4] = { 0 };

	for (int tries = 0; tries < 6; tries++) {
		if (tries == 3) {
			fEarly = !fEarly;       /* the other MISO sampling point for the last three tries */
		}
		xfer(magic, sizeof(magic), NULL, sizeof(magic));
		IOSleep(5);
		prgRead(REG_CUR_MODE, &mode, 1);
		prgRead(REG_HWID, hw, sizeof(hw));
		uint32_t hwid = (uint32_t)(hw[0] | hw[1] << 8 | hw[2] << 16 | (uint32_t)hw[3] << 24) & 0xfffffff0u;
		IOLog("CTS: program mode try %d (MISO %s): mode %u, hwid 0x%06x\n", tries, fEarly ? "early" : "late",
		    mode & 7, hwid);
		if ((mode & 7) == 2 && hwid == HWID_9922) {
			return true;
		}
		IOSleep(10);
	}
	return false;
}

bool
ICNL9922::download(void)
{
	if (!prgEnter()) {
		IOLog("CTS: no program mode\n");
		return false;
	}
	uint64_t t0 = mach_absolute_time();
	prgWrite(0, fFw, fFwLen);
	/* read back and compare */
	uint8_t chk[256];
	uint32_t bad = 0;
	for (uint32_t off = 0; off < fFwLen; off += sizeof(chk)) {
		uint32_t n = MIN((uint32_t)sizeof(chk), fFwLen - off);
		prgRead(off, chk, n);
		if (memcmp(chk, fFw + off, n) != 0) {
			if (bad++ < 4) {
				IOLog("CTS: SRAM mismatch at 0x%x: %02x%02x%02x%02x != %02x%02x%02x%02x\n", off,
				    chk[0], chk[1], chk[2], chk[3], fFw[off], fFw[off + 1], fFw[off + 2], fFw[off + 3]);
			}
		}
	}
	uint64_t ns;
	absolutetime_to_nanoseconds(mach_absolute_time() - t0, &ns);
	IOLog("CTS: firmware %u bytes to SRAM and back in %llu ms, %u bad blocks\n", fFwLen, ns / NSEC_PER_MSEC, bad);
	if (bad) {
		return false;
	}
	uint32_t crc = crc32msb(fFw, fFwLen);
	uint8_t blk[16] = { 0x5A, 0x55, 0x33, 0xCC, 0, 0, 0, 0,
		            (uint8_t)crc, (uint8_t)(crc >> 8), (uint8_t)(crc >> 16), (uint8_t)(crc >> 24),
		            (uint8_t)fFwLen, (uint8_t)(fFwLen >> 8), (uint8_t)(fFwLen >> 16), (uint8_t)(fFwLen >> 24) };
	prgWrite(BOOT_BLOCK, blk, sizeof(blk));
	uint8_t sram = 3;
	prgWrite(REG_BOOT_MODE, &sram, 1);
	IOSleep(30);
	for (int tries = 0; tries < 10; tries++) {
		uint16_t id = 0;
		if (fwId(&id) && id == FWID_9922) {
			IOLog("CTS: firmware runs (crc 0x%08x)\n", crc);
			return true;
		}
		IOSleep(20);
	}
	IOLog("CTS: firmware sent but no firmware ID\n");
	return false;
}

/* Waits for the root file system, reads the firmware, downloads it, then turns the interrupt on. */
void
ICNL9922::loaderThread(void *arg, wait_result_t wr __unused)
{
	ICNL9922 *self = (ICNL9922 *)arg;
	bool ok = self->fReady;

	if (!ok && self->fAllowFw) {
		vfs_context_t ctx = vfs_context_kernel();
		vnode_t vp = NULLVP;
		int err = ENOENT;
		for (int s = 0; s < FW_WAIT_S; s++) {
			if (__atomic_load_n(&rootvnode, __ATOMIC_ACQUIRE) == NULLVP) {
				IOSleep(1000);
				continue;
			}
			err = vnode_open(FW_PATH, FREAD, 0, 0, &vp, ctx);
			if (err == 0) {
				break;
			}
			IOSleep(1000);
		}
		if (err != 0) {
			IOLog("CTS: no %s (%d)\n", FW_PATH, err);
		} else {
			/* the size is what a read of up to FW_MAX bytes leaves unread */
			if ((self->fFw = (uint8_t *)IOMalloc(FW_MAX)) != NULL) {
				int resid = 0;
				err = vn_rdwr(UIO_READ, vp, (caddr_t)self->fFw, FW_MAX, 0, UIO_SYSSPACE, IO_NODELOCKED,
				    vfs_context_ucred(ctx), &resid, vfs_context_proc(ctx));
				uint32_t n = (err == 0 && resid >= 0 && resid < FW_MAX) ? (uint32_t)(FW_MAX - resid) : 0;
				self->fFwLen = n > 0x102 ? n : 0;
			}
			vnode_close(vp, FREAD, ctx);
			IOLog("CTS: %s: %u bytes\n", FW_PATH, self->fFwLen);
			for (int tries = 0; tries < 3 && self->fFwLen && !ok; tries++) {
				ok = self->download();
			}
		}
	}
	if (ok) {
		uint8_t xy[10], ver[4];
		if (self->tcsRead(CMD_XY_INFO, xy, sizeof(xy))) {
			uint32_t rx = (uint32_t)(xy[0] | xy[1] << 8), ry = (uint32_t)(xy[2] | xy[3] << 8);
			if (rx && ry) {
				self->fResX = rx;
				self->fResY = ry;
			}
		}
		if (self->tcsRead(CMD_FW_VER, ver, sizeof(ver))) {
			IOLog("CTS: firmware version %04x lib %04x\n", ver[0] | ver[1] << 8, ver[2] | ver[3] << 8);
		}
		IOLog("CTS: touch on, resolution %ux%u to panel %ux%u\n", self->fResX, self->fResY, self->fPanelW, self->fPanelH);
		self->fReady = true;
		self->fInterrupt->enable();
	} else {
		IOLog("CTS: touch stays off\n");
	}
	self->release();
}

bool
ICNL9922::start(IOService *provider)
{
	uint32_t on = 1;
	PE_parse_boot_argn("mp_cts_touch", &on, sizeof(on));
	if (!on) {
		return false;
	}
	PE_parse_boot_argn_alias("mp_touchlog", "touchlog", &fLog, sizeof(fLog));
	fAllowFw = 1;
	PE_parse_boot_argn("mp_cts_fw", &fAllowFw, sizeof(fAllowFw));
	uint32_t late = 0;      /* mp_cts_late=1: sample MISO after the rising edge, as before V1 */
	PE_parse_boot_argn("mp_cts_late", &late, sizeof(late));
	fEarly = !late;
	fMO = dtU32(provider, "spi-gpios", 0, 75);
	fMI = dtU32(provider, "spi-gpios", 1, 76);
	fCLK = dtU32(provider, "spi-gpios", 2, 73);
	fCS = dtU32(provider, "spi-gpios", 3, 74);
	fRST = dtU32(provider, "reset-gpios", 0, 3);
	fINT = dtU32(provider, "interrupts", 0, 22);    /* EINT 22 is GPIO22 */
	fPanelW = dtU32(provider, "panel-size", 0, 1080);
	fPanelH = dtU32(provider, "panel-size", 1, 2400);
	fResX = fPanelW;
	fResY = fPanelH;

	MTKGPIO *gpio = MTKGPIO::wait();
	fWorkLoop = IOWorkLoop::workLoop();
	if (gpio != NULL) {
		fGPIOMap = gpio->getProvider()->mapDeviceMemoryWithIndex(0);
	}
	if (fGPIOMap == NULL || fWorkLoop == NULL) {
		IOLog("CTS: no GPIO registers or work loop\n");
		return false;
	}
	fGPIO = (vm_offset_t)fGPIOMap->getVirtualAddress();
	pinsByHand();

	uint16_t id = 0;
	bool idOK = fwId(&id);
	fReady = idOK && id == FWID_9922;
	IOLog("CTS: ICNL9922: firmware ID %s 0x%04x: %s\n", idOK ? "read" : "unreadable", id,
	    fReady ? "a firmware runs" : fAllowFw ? "firmware to download once the root is mounted" : "mp_cts_fw=0: off");

	if (!MappleHIDTouch::start(provider)) {
		return false;
	}
	fInterrupt = IOInterruptEventSource::interruptEventSource(this, &ICNL9922::interruptOccurred, provider, 0);
	if (fInterrupt == NULL || fWorkLoop->addEventSource(fInterrupt) != kIOReturnSuccess) {
		IOLog("CTS: no interrupt\n");
		return false;
	}
	thread_t t;
	retain();
	if (kernel_thread_start(&ICNL9922::loaderThread, this, &t) != KERN_SUCCESS) {
		release();
		return false;
	}
	thread_deallocate(t);
	return true;
}

void
ICNL9922::interruptOccurred(OSObject *owner, IOInterruptEventSource *src __unused, int count __unused)
{
	ICNL9922 *self = OSDynamicCast(ICNL9922, owner);
	if (self != NULL && self->fReady) {
		self->readReport();
	}
}

/* Work loop: cts_tcs_get_touchinfo + cts_plat_process_touch_msg. */
void
ICNL9922::readReport(void)
{
	uint8_t h[7] = { TCS_RD, 0, 0, (uint8_t)REPORT_LEN, 0, 0, 0 };
	uint16_t c = (uint16_t)(1u << 14 | CMD_TOUCH);
	h[1] = (uint8_t)c;
	h[2] = (uint8_t)(c >> 8);
	uint16_t hc = crc16(h, 5);
	h[5] = (uint8_t)hc;
	h[6] = (uint8_t)(hc >> 8);
	uint8_t *r = fBuf;
	xfer(h, sizeof(h), r, REPORT_LEN);
	fReports++;
	if (crc16(r, REPORT_LEN - 2) != (uint16_t)(r[REPORT_LEN - 2] | r[REPORT_LEN - 1] << 8)) {
		if (fBad++ < BAD_LOGGED) {
			IOLog("CTS: report CRC bad: %02x %02x %02x %02x %02x %02x %02x %02x\n",
			    r[0], r[1], r[2], r[3], r[4], r[5], r[6], r[7]);
		}
		return;
	}
	uint32_t num = r[1];
	if (num > TOUCH_MAX) {
		return;
	}
	bool seen[TOUCH_MAX] = { false };
	for (uint32_t i = 0; i < num; i++) {
		const uint8_t *m = r + 2 + 7 * i;
		uint32_t id = m[0], x = (uint32_t)(m[1] | m[2] << 8), y = (uint32_t)(m[3] | m[4] << 8), ev = m[6];
		if (id >= TOUCH_MAX) {
			continue;
		}
		bool down = ev >= 1 && ev <= 3;
		int px = (int)((uint64_t)MIN(x, fResX - 1) * fPanelW / fResX);
		int py = (int)((uint64_t)MIN(y, fResY - 1) * fPanelH / fResY);
		if (fLog && down != fWasDown[id]) {
			IOLog("CTS: finger %u %s at %d,%d\n", id, down ? "down" : "up", px, py);
		}
		touch((int)id, down, px, py);
		fWasDown[id] = down;
		seen[id] = down;
	}
	/* fingers the report no longer lists are lifted */
	for (uint32_t id = 0; id < TOUCH_MAX; id++) {
		if (fWasDown[id] && !seen[id]) {
			touch((int)id, false, 0, 0);
			fWasDown[id] = false;
		}
	}
}
