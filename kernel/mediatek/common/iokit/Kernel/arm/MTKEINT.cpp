/*
 * MT6781: MediaTek external interrupt controller (EINT, 0x1000b000)
 * as an IOKit interrupt controller cascaded under the GIC (MappleGIC.cpp).
 * Matches /arm-io/eint ("mediatek,mt6781-eint"); its own interrupt is GIC
 * SPI 186 (level high), taken in primary interrupt context.
 *
 * Children use interrupt-parent = the eint phandle and interrupts =
 * <EINT flags> (Linux IRQ_TYPE_*: 1 rising, 2 falling, 4 high, 8 low; both
 * edges are not supported). EINT n is bit n % 32 of the register at
 * offset + 4 * (n / 32). Register layout and handling as Linux
 * drivers/pinctrl/mediatek/mtk-eint.c (Xiaomi viva-r-oss): MT6781 has 151
 * AP EINTs; sens 1 = level, pol 1 = high/rising, mask 1 = masked, ack
 * clears the latched status, dom_en routes the line to the AP.
 *
 * Only lines a driver registers are touched (Linux additionally sets every
 * dom_en bit at probe). EINT lines that are GPIO pins must already be in
 * their EINT mode: on viva the PMIC's EINT 144 is pin 202 (EINT only) and
 * the touch's EINT 13 is GPIO13 mode 0.
 *
 * MT6855 (devonn, "mediatek,mt6983-eint" in its DT, the same node here): the lines are split over up to four
 * register blocks (reg entries 0..3: eint-w, eint-e, eint-s, eint-c), each with the layout above; EINT n is bit
 * idx % 32 of block inst, (inst, idx) from the ADT's eint-pins (triples <eint inst idx>, the live DT's
 * mediatek,pins without the debounce cell). One GIC line (SPI 239) for all blocks.
 */
#include <pexpert/arm64/board_config.h>

#if defined(MT6781)
#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOInterruptController.h>
#include <IOKit/IOInterrupts.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOMemoryDescriptor.h>

#define EINT_STA                0x000
#define EINT_ACK                0x040
#define EINT_MASK               0x080
#define EINT_MASK_SET           0x0c0
#define EINT_MASK_CLR           0x100
#define EINT_SENS_SET           0x180
#define EINT_SENS_CLR           0x1c0
#define EINT_POL_SET            0x340
#define EINT_POL_CLR            0x380
#define EINT_DOM_EN             0x400

#define EINT_AP_NUM             151             /* MT6781 */
#define EINT_MAX                256             /* lines of the multi-block layout */
#define EINT_BLOCKS             4
#define EINT_MAXU(a, b)         ((a) > (b) ? (a) : (b))

#define IRQ_TYPE_EDGE_RISING    1
#define IRQ_TYPE_EDGE_FALLING   2
#define IRQ_TYPE_LEVEL_HIGH     4
#define IRQ_TYPE_LEVEL_LOW      8

class MTKEINT : public IOInterruptController {
	OSDeclareDefaultStructors(MTKEINT);

public:
	virtual bool start(IOService *provider) APPLE_KEXT_OVERRIDE;

	virtual IOReturn registerInterrupt(IOService *nub, int source, void *target,
	    IOInterruptHandler handler, void *refCon) APPLE_KEXT_OVERRIDE;
	virtual IOReturn getInterruptType(IOService *nub, int source, int *interruptType) APPLE_KEXT_OVERRIDE;
	virtual IOReturn handleInterrupt(void *refCon, IOService *nub, int source) APPLE_KEXT_OVERRIDE;

	virtual int  getVectorType(IOInterruptVectorNumber vectorNumber, IOInterruptVector *vector) APPLE_KEXT_OVERRIDE;
	virtual void disableVectorHard(IOInterruptVectorNumber vectorNumber, IOInterruptVector *vector) APPLE_KEXT_OVERRIDE;
	virtual void enableVector(IOInterruptVectorNumber vectorNumber, IOInterruptVector *vector) APPLE_KEXT_OVERRIDE;

private:
	bool spec(IOService *nub, int source, uint32_t *eint, uint32_t *flags);
	/* An EINT's block and bit index: itself in block 0 on MT6781, the eint-pins table on the multi-block layout. */
	inline vm_offset_t blk(uint32_t eint) { return fRegs[fInst[eint]]; }
	inline uint32_t idx(uint32_t eint) { return fIdx[eint]; }
	inline uint32_t rdl(uint32_t base, uint32_t eint) { return *(volatile uint32_t *)(blk(eint) + base + 4 * (idx(eint) / 32)); }
	inline void wrl(uint32_t base, uint32_t eint, uint32_t v) { *(volatile uint32_t *)(blk(eint) + base + 4 * (idx(eint) / 32)) = v; }
	inline uint32_t bitl(uint32_t eint) { return 1u << (idx(eint) % 32); }
	inline uint32_t rdb(unsigned b, uint32_t off) { return *(volatile uint32_t *)(fRegs[b] + off); }

	IOMemoryMap *fMap[EINT_BLOCKS];
	vm_offset_t  fRegs[EINT_BLOCKS];
	unsigned     fBlocks;
	uint32_t     fLines;
	uint8_t      fInst[EINT_MAX];
	uint8_t      fIdx[EINT_MAX];
	int16_t      fEint[EINT_BLOCKS][EINT_MAX];  /* (block, bit) -> EINT, -1 none */
	uint32_t     fBits[EINT_BLOCKS];            /* bits in use per block (1 + highest idx) */
	uint8_t      fType[EINT_MAX];
	uint32_t     fStray;
};

OSDefineMetaClassAndStructors(MTKEINT, IOInterruptController);

bool
MTKEINT::start(IOService *provider)
{
	if (!IOInterruptController::start(provider)) {
		return false;
	}
	for (unsigned b = 0; b < EINT_BLOCKS; b++) {
		for (unsigned i = 0; i < EINT_MAX; i++) {
			fEint[b][i] = -1;
		}
	}
	OSData *pins = OSDynamicCast(OSData, provider->getProperty("eint-pins"));
	if (pins == NULL) {
		/* MT6781: one block, EINT n = bit n. */
		fBlocks = 1;
		fLines = EINT_AP_NUM;
		for (uint32_t e = 0; e < fLines; e++) {
			fInst[e] = 0;
			fIdx[e] = (uint8_t)e;
			fEint[0][e] = (int16_t)e;
		}
		fBits[0] = EINT_AP_NUM;
	} else {
		const uint32_t *t = (const uint32_t *)pins->getBytesNoCopy();
		unsigned n = pins->getLength() / (3 * sizeof(uint32_t));
		fLines = 0;
		fBlocks = 0;
		for (unsigned i = 0; i < n; i++) {
			uint32_t e = t[3 * i], inst = t[3 * i + 1], ix = t[3 * i + 2];
			if (e >= EINT_MAX || inst >= EINT_BLOCKS || ix >= EINT_MAX) {
				continue;
			}
			fInst[e] = (uint8_t)inst;
			fIdx[e] = (uint8_t)ix;
			fEint[inst][ix] = (int16_t)e;
			fLines = EINT_MAXU(fLines, e + 1);
			fBlocks = EINT_MAXU(fBlocks, inst + 1);
			fBits[inst] = EINT_MAXU(fBits[inst], ix + 1);
		}
	}
	for (unsigned b = 0; b < fBlocks; b++) {
		fMap[b] = provider->mapDeviceMemoryWithIndex(b);
		if (fMap[b] == NULL) {
			IOLog("EINT: cannot map register block %u\n", b);
			return false;
		}
		fRegs[b] = (vm_offset_t)fMap[b]->getVirtualAddress();
	}

	vectors = IONewZero(IOInterruptVector, fLines);
	if (vectors == NULL) {
		return false;
	}
	for (unsigned int i = 0; i < fLines; i++) {
		vectors[i].interruptLock = IOLockAlloc();
		if (vectors[i].interruptLock == NULL) {
			return false;
		}
	}

	const OSSymbol *name = IODTInterruptControllerName(provider);
	if (name == NULL) {
		return false;
	}
	getPlatform()->registerInterruptController((OSSymbol *)name, this);

	/* Our line into the GIC: primary interrupt context, dispatched below. */
	IOReturn ret = provider->registerInterrupt(0, this,
	    OSMemberFunctionCast(IOInterruptAction, this, &MTKEINT::handleInterrupt), NULL);
	if (ret == kIOReturnSuccess) {
		ret = provider->enableInterrupt(0);
	}
	IOLog("EINT: %s, %u lines in %u block(s), parent interrupt %s (0x%x); block 0 mask %08x %08x\n",
	    name->getCStringNoCopy(), fLines, fBlocks, ret == kIOReturnSuccess ? "on" : "FAILED", ret,
	    rdb(0, EINT_MASK), rdb(0, EINT_MASK + 4));
	name->release();
	registerService();
	return ret == kIOReturnSuccess;
}

bool
MTKEINT::spec(IOService *nub, int source, uint32_t *eint, uint32_t *flags)
{
	OSArray *specs = OSDynamicCast(OSArray, nub->getProperty(gIOInterruptSpecifiersKey));
	OSData *data = specs ? OSDynamicCast(OSData, specs->getObject((unsigned int)source)) : NULL;

	if (data == NULL || data->getLength() < 2 * sizeof(uint32_t)) {
		return false;
	}
	const uint32_t *cells = (const uint32_t *)data->getBytesNoCopy();
	*eint = cells[0];
	*flags = cells[1];
	if (*eint >= fLines || fEint[fInst[*eint]][fIdx[*eint]] != (int16_t)*eint) {
		return false;
	}
	uint32_t type = *flags & 0xf;
	if (type != IRQ_TYPE_EDGE_RISING && type != IRQ_TYPE_EDGE_FALLING &&
	    type != IRQ_TYPE_LEVEL_HIGH && type != IRQ_TYPE_LEVEL_LOW) {
		IOLog("EINT: %s EINT %u: unsupported type 0x%x\n", nub->getName(), *eint, *flags);
		return false;
	}
	return true;
}

IOReturn
MTKEINT::getInterruptType(IOService *nub, int source, int *interruptType)
{
	uint32_t eint, flags;

	if (interruptType == NULL) {
		return kIOReturnBadArgument;
	}
	if (!spec(nub, source, &eint, &flags)) {
		return kIOReturnNoInterrupt;
	}
	*interruptType = (flags & (IRQ_TYPE_EDGE_RISING | IRQ_TYPE_EDGE_FALLING)) ? kIOInterruptTypeEdge : kIOInterruptTypeLevel;
	return kIOReturnSuccess;
}

IOReturn
MTKEINT::registerInterrupt(IOService *nub, int source, void *target,
    IOInterruptHandler handler, void *refCon)
{
	uint32_t eint, flags;

	if (!spec(nub, source, &eint, &flags)) {
		return kIOReturnNoInterrupt;
	}
	uint32_t bit = bitl(eint);
	bool edge = (flags & (IRQ_TYPE_EDGE_RISING | IRQ_TYPE_EDGE_FALLING)) != 0;
	bool high = (flags & (IRQ_TYPE_EDGE_RISING | IRQ_TYPE_LEVEL_HIGH)) != 0;
	fType[eint] = edge ? kIOInterruptTypeEdge : kIOInterruptTypeLevel;

	wrl(EINT_MASK_SET, eint, bit);
	wrl(high ? EINT_POL_SET : EINT_POL_CLR, eint, bit);
	wrl(edge ? EINT_SENS_CLR : EINT_SENS_SET, eint, bit);
	wrl(EINT_DOM_EN, eint, rdl(EINT_DOM_EN, eint) | bit);
	wrl(EINT_ACK, eint, bit);

	IOReturn ret = IOInterruptController::registerInterrupt(nub, source, target, handler, refCon);
	IOLog("EINT: %s interrupt %d -> EINT %u, block %u bit %u (%s %s) %s\n", nub->getName(), source, eint,
	    fInst[eint], fIdx[eint], edge ? "edge" : "level", high ? "high" : "low",
	    ret == kIOReturnSuccess ? "registered" : "refused");
	return ret;
}

/* Primary interrupt context (GIC SPI 186 on CPU 0). */
IOReturn
MTKEINT::handleInterrupt(void *refCon __unused, IOService *nub __unused, int source __unused)
{
	for (unsigned blkn = 0; blkn < fBlocks; blkn++)
	for (uint32_t base = 0; base < fBits[blkn]; base += 32) {
		uint32_t pending = rdb(blkn, EINT_STA + base / 8) & ~rdb(blkn, EINT_MASK + base / 8);
		while (pending) {
			uint32_t b = (uint32_t)__builtin_ctz(pending);
			pending &= pending - 1;
			int16_t e = (base + b < EINT_MAX) ? fEint[blkn][base + b] : -1;
			if (e < 0) {
				*(volatile uint32_t *)(fRegs[blkn] + EINT_MASK_SET + base / 8) = 1u << b;   /* nobody's: mask */
				*(volatile uint32_t *)(fRegs[blkn] + EINT_ACK + base / 8) = 1u << b;
				fStray++;
				continue;
			}
			uint32_t eint = (uint32_t)e;
			IOInterruptVector *vector = &vectors[eint];

			wrl(EINT_ACK, eint, 1u << b);
			vector->interruptActive = 1;
			OSMemoryBarrier();
			if (!vector->interruptRegistered) {
				fStray++;
				wrl(EINT_MASK_SET, eint, 1u << b);
			} else if (!vector->interruptDisabledSoft) {
				vector->handler(vector->target, vector->refCon, vector->nub, vector->source);
			} else {
				/* soft-disabled (an IOInterruptEventSource is servicing it): mask until re-enabled */
				vector->interruptDisabledHard = 1;
				disableVectorHard(eint, vector);
			}
			vector->interruptActive = 0;
		}
	}
	return kIOReturnSuccess;
}

int
MTKEINT::getVectorType(IOInterruptVectorNumber vectorNumber, IOInterruptVector *vector __unused)
{
	return fType[vectorNumber];
}

void
MTKEINT::disableVectorHard(IOInterruptVectorNumber vectorNumber, IOInterruptVector *vector __unused)
{
	wrl(EINT_MASK_SET, (uint32_t)vectorNumber, bitl((uint32_t)vectorNumber));
}

void
MTKEINT::enableVector(IOInterruptVectorNumber vectorNumber, IOInterruptVector *vector __unused)
{
	wrl(EINT_MASK_CLR, (uint32_t)vectorNumber, bitl((uint32_t)vectorNumber));
}
#endif /* MT6781 */
