/*
 * MT6855 (devonn): the MT6363 PMIC's key inputs (PWRKEY = side power button, HOMEKEY = volume down; stock DT
 * mt6363keys: power linux,keycodes 0x74 KEY_POWER, home 0x72 KEY_VOLUMEDOWN) as an HID button service.
 * Matches /arm-io/spmi/mt6363-keys ("mediatek,mt6363-keys"), a MappleDTNub child of MTKSpmi (../MTKSpmi.cpp).
 *
 * Polled: TOPSTATUS (MT6363 0x1e) is read over SPMI every "poll-ms" (default 30 ms) on this service's work loop;
 * a key is down while its debounced bit is 0. The bits come from the ADT ("key-bits" = <pwrkey_bit homekey_bit>,
 * default 1 and 3: the MT6358/MT6366 TOPSTATUS layout, PWRKEY_DEB bit 1, CHRDET bit 2 (MT6363 registers.h),
 * HOMEKEY_DEB bit 3). Any other TOPSTATUS change is logged once, which is how a wrong bit shows up.
 * A press shorter than one poll is caught by the PSC interrupt status (PSC_TOP_INT_STATUS0 0x91b, bit 0 pwrkey,
 * 1 homekey, 3 pwrkey_r, 4 homekey_r; its CON0 enables at 0x90f are set at start through the SET register 0x910 so
 * the status latches; LK leaves 0x09 = pwrkey + pwrkey_r, it reads 0x1b after), read and cleared at each poll: both edges latched and the key up now = a tap.
 * The interrupt path (the PMIC's RCS interrupt via SPMI-MST to EINT 222, TOP_INT_STATUS1, RCS_INT_DONE) is not used
 * yet: the EINT line stays masked, so enabling the PSC bits only makes the status latch.
 *
 * Measured 25 Nov 2026: TOPSTATUS 0x1e with both keys released, no event in a minute of polling. A real press is
 * not checked yet: expect "MT6363 KEYS: key 0x30 down/up" (power) and "key 0xea" (volume down) in the log; an
 * "unmapped bits" line instead means key-bits is wrong.
 *
 * ADT "keymap" = <key usage> pairs (key 0 = PWRKEY, 1 = HOMEKEY; HID consumer page), default power 0x30,
 * volume down 0xea. The events are consumer-control keyboard events as MT6358Keys.cpp / MTKKeypad.cpp send.
 */
#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOTimerEventSource.h>

#include "IOHIDEventService.h"
#include "IOHIDEvent.h"
#include "IOHIDUsageTables.h"
#include "../MTKSpmi.h"

extern "C" uint64_t mach_absolute_time(void);

#define MT6363_TOPSTATUS                0x01e
#define MT6363_PSC_TOP_INT_CON0_SET     0x910
#define MT6363_PSC_TOP_INT_STATUS0      0x91b

#define PMIC_KEYS       2
static const uint8_t kKeyPressIrq[PMIC_KEYS] = { 1u << 0, 1u << 1 };
static const uint8_t kKeyReleaseIrq[PMIC_KEYS] = { 1u << 3, 1u << 4 };

class MT6363Keys : public IOHIDEventService {
	OSDeclareDefaultStructors(MT6363Keys);

public:
	virtual bool start(IOService *provider) APPLE_KEXT_OVERRIDE;
	virtual void free(void) APPLE_KEXT_OVERRIDE;
	virtual IOWorkLoop *getWorkLoop(void) const APPLE_KEXT_OVERRIDE;

protected:
	virtual UInt32 getPrimaryUsagePage() APPLE_KEXT_OVERRIDE { return kHIDPage_Consumer; }
	virtual UInt32 getPrimaryUsage() APPLE_KEXT_OVERRIDE { return kHIDUsage_Csmr_ConsumerControl; }
	virtual UInt32 getProductID() APPLE_KEXT_OVERRIDE { return 0x6363; }
	virtual OSString *getProduct() APPLE_KEXT_OVERRIDE { return OSString::withCString("MT6363 keys"); }

private:
	static void timerFired(OSObject *owner, IOTimerEventSource *sender);
	void poll(void);
	void send(unsigned int key, bool down);

	MTKSpmi            *fSpmi;
	IOWorkLoop         *fWorkLoop;
	IOTimerEventSource *fTimer;
	UInt32              fUsage[PMIC_KEYS];
	uint8_t             fBit[PMIC_KEYS];
	bool                fDown[PMIC_KEYS];
	bool                fLatch;         /* PSC status latching enabled */
	uint8_t             fTop;
	uint8_t             fLogged;        /* unmapped TOPSTATUS bits already logged */
	uint32_t            fPollMs;
	uint32_t            fErrors;
	uint32_t            fEvents;
};

OSDefineMetaClassAndStructors(MT6363Keys, IOHIDEventService);

IOWorkLoop *
MT6363Keys::getWorkLoop(void) const
{
	return fWorkLoop;
}

bool
MT6363Keys::start(IOService *provider)
{
	fSpmi = OSDynamicCast(MTKSpmi, provider->getProvider());
	fWorkLoop = IOWorkLoop::workLoop();
	if (fSpmi == NULL || fWorkLoop == NULL || !IOHIDEventService::start(provider)) {
		IOLog("MT6363 KEYS: no SPMI\n");
		return false;
	}
	fUsage[0] = kHIDUsage_Csmr_Power;
	fUsage[1] = kHIDUsage_Csmr_VolumeDecrement;
	fBit[0] = 1;
	fBit[1] = 3;
	fPollMs = 30;
	OSData *d = OSDynamicCast(OSData, provider->getProperty("keymap"));
	if (d != NULL) {
		const uint32_t *cells = (const uint32_t *)d->getBytesNoCopy();
		for (unsigned int i = 0; i + 1 < d->getLength() / sizeof(uint32_t); i += 2) {
			if (cells[i] < PMIC_KEYS) {
				fUsage[cells[i]] = cells[i + 1];
			}
		}
	}
	d = OSDynamicCast(OSData, provider->getProperty("key-bits"));
	if (d != NULL && d->getLength() >= PMIC_KEYS * sizeof(uint32_t)) {
		const uint32_t *cells = (const uint32_t *)d->getBytesNoCopy();
		for (unsigned int k = 0; k < PMIC_KEYS; k++) {
			fBit[k] = (uint8_t)(cells[k] & 7);
		}
	}
	d = OSDynamicCast(OSData, provider->getProperty("poll-ms"));
	if (d != NULL && d->getLength() >= sizeof(uint32_t)) {
		fPollMs = *(const uint32_t *)d->getBytesNoCopy();
		fPollMs = fPollMs < 10 ? 10 : fPollMs > 200 ? 200 : fPollMs;
	}

	uint8_t sta = 0;
	IOReturn ret = fSpmi->read(SPMI_SID_MT6363, MT6363_TOPSTATUS, &fTop);
	if (ret != kIOReturnSuccess) {
		IOLog("MT6363 KEYS: cannot read TOPSTATUS (%d)\n", ret);
		return false;
	}
	for (unsigned int k = 0; k < PMIC_KEYS; k++) {
		fDown[k] = (fTop & (1u << fBit[k])) == 0;
	}
	/* let the PSC key status latch (interrupt line stays masked at the EINT), then clear what is there */
	uint8_t en = kKeyPressIrq[0] | kKeyPressIrq[1] | kKeyReleaseIrq[0] | kKeyReleaseIrq[1];
	fLatch = fSpmi->write(SPMI_SID_MT6363, MT6363_PSC_TOP_INT_CON0_SET, en) == kIOReturnSuccess &&
	    fSpmi->read(SPMI_SID_MT6363, MT6363_PSC_TOP_INT_STATUS0, &sta) == kIOReturnSuccess &&
	    fSpmi->write(SPMI_SID_MT6363, MT6363_PSC_TOP_INT_STATUS0, sta & en) == kIOReturnSuccess;
	IOLog("MT6363 KEYS: power -> 0x%x (bit %u), volume down -> 0x%x (bit %u), topstatus 0x%02x (%s, %s), "
	    "psc status 0x%02x, latch %s, polling every %u ms\n", (unsigned)fUsage[0], fBit[0], (unsigned)fUsage[1],
	    fBit[1], fTop, fDown[0] ? "power down" : "power up", fDown[1] ? "home down" : "home up", sta,
	    fLatch ? "on" : "off", fPollMs);

	fTimer = IOTimerEventSource::timerEventSource(this, &MT6363Keys::timerFired);
	if (fTimer == NULL || fWorkLoop->addEventSource(fTimer) != kIOReturnSuccess) {
		return false;
	}
	registerService();
	fTimer->setTimeoutMS(fPollMs);
	return true;
}

void
MT6363Keys::free(void)
{
	if (fTimer != NULL) {
		fTimer->cancelTimeout();
		if (fWorkLoop != NULL) {
			fWorkLoop->removeEventSource(fTimer);
		}
	}
	OSSafeReleaseNULL(fTimer);
	IOHIDEventService::free();
	OSSafeReleaseNULL(fWorkLoop);
}

void
MT6363Keys::timerFired(OSObject *owner, IOTimerEventSource *sender)
{
	MT6363Keys *self = OSDynamicCast(MT6363Keys, owner);
	if (self != NULL) {
		self->poll();
		sender->setTimeoutMS(self->fPollMs);
	}
}

void
MT6363Keys::send(unsigned int k, bool down)
{
	fDown[k] = down;
	fEvents++;
	IOLog("MT6363 KEYS: key 0x%x %s\n", (unsigned)fUsage[k], down ? "down" : "up");
	IOHIDEvent *event = IOHIDEvent::keyboardEvent(mach_absolute_time(), kHIDPage_Consumer, fUsage[k], down);
	if (event != NULL) {
		dispatchEvent(event);
		event->release();
	}
}

/* Work loop. */
void
MT6363Keys::poll(void)
{
	uint8_t top = 0, sta = 0;
	if (fSpmi->read(SPMI_SID_MT6363, MT6363_TOPSTATUS, &top) != kIOReturnSuccess) {
		if (fErrors++ < 5) {
			IOLog("MT6363 KEYS: TOPSTATUS read failed\n");
		}
		return;
	}
	if (fLatch && fSpmi->read(SPMI_SID_MT6363, MT6363_PSC_TOP_INT_STATUS0, &sta) == kIOReturnSuccess && sta != 0) {
		fSpmi->write(SPMI_SID_MT6363, MT6363_PSC_TOP_INT_STATUS0, sta & 0x3f);
	}
	uint8_t other = (uint8_t)((top ^ fTop) & ~((1u << fBit[0]) | (1u << fBit[1])) & ~fLogged);
	if (other) {
		fLogged |= other;
		IOLog("MT6363 KEYS: topstatus 0x%02x -> 0x%02x (unmapped bits 0x%02x), psc status 0x%02x\n", fTop, top,
		    other, sta);
	}
	fTop = top;
	for (unsigned int k = 0; k < PMIC_KEYS; k++) {
		bool down = (top & (1u << fBit[k])) == 0;
		if (down != fDown[k]) {
			send(k, down);
		} else if (!down && (sta & kKeyPressIrq[k]) && (sta & kKeyReleaseIrq[k])) {
			send(k, true);  /* pressed and released between two polls */
			send(k, false);
		}
	}
}
