/*
 * the built-in touch screen HID service (MiOSHID.cpp). Board
 * drivers that own a touch controller subclass it and call touch() with
 * panel pixel coordinates (viva: hid/GT9896.cpp).
 */
#ifndef _IOKIT_ARM_HID_MIOSHIDTOUCH_H
#define _IOKIT_ARM_HID_MIOSHIDTOUCH_H

#include "IOHIDEventService.h"
#include "IOHIDUsageTables.h"
#include "../MiOSLetterbox.h"

/*
 * Touch screen: digitizer collection events with finger children,
 * coordinates normalized to 0..1 like IOHIDEventDriver produces for
 * absolute digitizers.
 */
#define MIOS_TOUCH_FINGERS 10
/*
 * Contacts that start this close to a panel edge (pixels, ~3 mm) carry
 * kIOHIDDigitizerEventFromEdgeTip for their whole life, as Apple's touch
 * firmware reports them. UIKit derives UITouch's edge type from that bit
 * (_UIEventHIDTouchEdgeTypeForHIDEvent); without it there is no home or
 * app-switcher gesture.
 */
#define MIOS_TOUCH_EDGE_PX 48
class MiOSHIDTouch : public IOHIDEventService {
	OSDeclareDefaultStructors(MiOSHIDTouch);
public:
	virtual bool start(IOService *provider) APPLE_KEXT_OVERRIDE;
	void touch(int finger, bool down, int x, int y);
	IOReturn setProperties(OSObject *properties) APPLE_KEXT_OVERRIDE;
	bool testWakeTap(void);
	bool testSwipe(int x0, int y0, int x1, int y1, unsigned milliseconds);
	virtual bool supportsWakeTap(void) const { return false; }
protected:
	virtual UInt32 getPrimaryUsagePage() APPLE_KEXT_OVERRIDE { return kHIDPage_Digitizer; }
	virtual UInt32 getPrimaryUsage() APPLE_KEXT_OVERRIDE { return kHIDUsage_Dig_TouchScreen; }
	virtual UInt32 getProductID() APPLE_KEXT_OVERRIDE { return 2; }
protected:
	IOLock *fLock;
	SInt32 fDetectionMode;
	bool fWakeContact[MIOS_TOUCH_FINGERS];
	int fWakeX[MIOS_TOUCH_FINGERS], fWakeY[MIOS_TOUCH_FINGERS];
	uint64_t fWakeUntil[MIOS_TOUCH_FINGERS];
	int fLogicalW, fLogicalH, fOffX, fOffY;
	struct mios_lb fLb;		/* mi_fb_letterbox: the picture on the panel, w 0 = off */
	bool fDown[MIOS_TOUCH_FINGERS];
	bool fEdge[MIOS_TOUCH_FINGERS];
	IOFixed fX[MIOS_TOUCH_FINGERS];
	IOFixed fY[MIOS_TOUCH_FINGERS];
};

#endif /* _IOKIT_ARM_HID_MIOSHIDTOUCH_H */
