/*
 * MT6855 (devonn): the SPMI master (PMIF + SPMI-MST) and its PMICs. See MTKSpmi.cpp for the hardware.
 *
 * Slave ids on this phone (stock DT /soc/spmi@1c804000): 4 = MT6363 (main PMIC: bucks, LDOs, keys, RTC),
 * 5 = MT6369 (second PMIC: LDOs, audio, accdet), 9 = MT6685 (clock buffer / RTC, Wi-Fi notes). Registers are 8 bits
 * wide at 16-bit addresses.
 *
 * C API (BSD code; all may sleep briefly, thread context only, never from a primary interrupt):
 *   int mtk_spmi_read(uint32_t sid, uint32_t addr, uint8_t *value);
 *   int mtk_spmi_write(uint32_t sid, uint32_t addr, uint8_t value);                    whole register
 *   int mtk_spmi_update(uint32_t sid, uint32_t addr, uint8_t mask, uint8_t value);     read-modify-write of `mask`
 *   int mtk_spmi_ready(void);                                                          1 once the bus works
 * Return 0 on success, -1 no SPMI driver (not matched, mi_spmi=0 or the bus failed its self test), -2 bus
 * error/timeout, -3 write refused (not in the allowlist, MTKSpmi.cpp gSpmiWritable). Writes are read back.
 */
#ifndef _IOKIT_ARM_MTKSPMI_H
#define _IOKIT_ARM_MTKSPMI_H

#include <stdint.h>

#define SPMI_SID_MT6363         4
#define SPMI_SID_MT6369         5
#define SPMI_SID_MT6685         9

#ifdef __cplusplus
extern "C" {
#endif
int mtk_spmi_read(uint32_t sid, uint32_t addr, uint8_t *value);
int mtk_spmi_write(uint32_t sid, uint32_t addr, uint8_t value);
int mtk_spmi_update(uint32_t sid, uint32_t addr, uint8_t mask, uint8_t value);
int mtk_spmi_ready(void);
#ifdef __cplusplus
}

#include <IOKit/IOService.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOLocks.h>

class MTKSpmi : public IOService {
	OSDeclareDefaultStructors(MTKSpmi);
public:
	virtual bool start(IOService *provider) APPLE_KEXT_OVERRIDE;
	/* 1..4 consecutive registers (extended-long reads of up to 2 bytes each). */
	IOReturn read(uint32_t sid, uint32_t addr, uint8_t *buf, uint32_t len = 1);
	/* Allowlisted registers only; read back. */
	IOReturn write(uint32_t sid, uint32_t addr, uint8_t value);
	IOReturn update(uint32_t sid, uint32_t addr, uint8_t mask, uint8_t value);
	static bool writeAllowed(uint32_t sid, uint32_t addr, uint8_t mask, uint8_t value);
	static bool isBitwise(uint32_t sid, uint32_t addr);
	/* The started instance, waiting for it if needed (NULL after ~5 s or when the driver is off). */
	static MTKSpmi *wait(void);

private:
	bool waitState(uint32_t state);
	IOReturn writeLocked(uint32_t sid, uint32_t addr, uint8_t value);
	inline uint32_t rd32(uint32_t off) { return *(volatile uint32_t *)(fRegs + off); }
	inline void wr32(uint32_t off, uint32_t v) { *(volatile uint32_t *)(fRegs + off) = v; }

	IOMemoryMap *fMap;
	IOMemoryMap *fMstMap;
	vm_offset_t  fRegs;
	vm_offset_t  fMst;
	IOLock      *fLock;
	uint32_t     fTimeouts;
};
#endif /* __cplusplus */

#endif /* _IOKIT_ARM_MTKSPMI_H */
