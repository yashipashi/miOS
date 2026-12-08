/* devonn's firmware-mediated platform callbacks. Only the GPUEB grants
 * firmware addresses. Check every PMR page used by the vendor's linear
 * layout before submitting its base to the secure GPU firmware. */
#include "pvr_trusted.h"
#include "devicemem_utils.h"
#include "rgxfwutils.h"
#include "pmr.h"

static PVRSRV_ERROR XnuTDPhysical(const char *role, DEVMEM_MEMDESC *mem, IMG_BOOL optional, uint64_t *base)
{
    *base = 0;
    if (!mem) {
        if (!optional)
            PVRXnuLogf("GPUEB: FW %s missing required allocation", role);
        return optional ? PVRSRV_OK : PVRSRV_ERROR_INVALID_PARAMS;
    }
    if (!mem->psImport || !mem->psImport->hPMR || !mem->uiAllocSize) {
        PVRXnuLogf("GPUEB: FW %s missing PMR or size", role);
        return PVRSRV_ERROR_INVALID_PARAMS;
    }
    PMR *pmr = mem->psImport->hPMR;
    IMG_DEVMEM_SIZE_T pmr_size = 0;
    const unsigned shift = PMR_GetLog2Contiguity(pmr);
    PVRXnuLogf("GPUEB: FW %s allocation=%llu offset=%llu PMR-granule-shift=%u", role,
               (unsigned long long)mem->uiAllocSize, (unsigned long long)mem->uiOffset, shift);
    if (shift < 12 || shift > 32 || PMR_LogicalSize(pmr, &pmr_size) != PVRSRV_OK ||
        mem->uiOffset > pmr_size || mem->uiAllocSize > pmr_size - mem->uiOffset) {
        PVRXnuLogf("GPUEB: FW %s invalid allocation bounds; PMR size=%llu", role,
                   (unsigned long long)pmr_size);
        return PVRSRV_ERROR_INVALID_PARAMS;
    }
    const uint64_t granule = (uint64_t)1 << shift;
    PVRSRV_ERROR error = PMRLockSysPhysAddresses(pmr);
    if (error != PVRSRV_OK) {
        PVRXnuLogf("GPUEB: FW %s unable to pin pages (%u)", role, error);
        return error;
    }
    for (uint64_t done = 0; done < mem->uiAllocSize;) {
        /* Firmware memdescs are cache-line-aligned suballocations of an
		 * import. Translate the native PMR granule, then select the bytes
		 * belonging to this memdesc within that granule. */
        uint64_t logical = mem->uiOffset + done, in_page = logical & (granule - 1);
        uint64_t bytes = MIN(granule - in_page, mem->uiAllocSize - done);
        IMG_DEV_PHYADDR page = {0};
        IMG_BOOL valid = IMG_FALSE;
        error = PMR_DevPhysAddr(pmr, shift, 1, logical - in_page, &page, &valid);
        if (error != PVRSRV_OK) {
            PVRXnuLogf("GPUEB: FW %s page translation at byte %llu failed (%u)", role,
                       (unsigned long long)done, error);
            break;
        }
        uint64_t pa = page.uiAddr + in_page;
        if (!done)
            *base = pa;
        const int in_heap = page.uiAddr <= UINT64_MAX - in_page &&
                            pxk_td_contains(g_sPlatform.trusted_pa, g_sPlatform.trusted_size, pa, bytes);
        const int linear = done <= UINT64_MAX - *base && pa == *base + done;
        if (!valid || !in_heap || !linear) {
            PVRXnuLogf("GPUEB: FW %s rejected at byte %llu, valid=%u in-grant=%u contiguous=%u", role,
                       (unsigned long long)done, (unsigned)valid, in_heap, linear);
            error = PVRSRV_ERROR_INVALID_PARAMS;
            break;
        }
        done += bytes;
    }
    PVRSRV_ERROR unlocked = PMRUnlockSysPhysAddresses(pmr);
    return error == PVRSRV_OK ? unlocked : error;
}

static void XnuTDPowerFeatures(struct pxk_td_power *power, PVRSRV_RGXDEV_INFO *dev)
{
    _Static_assert(RGX_FEATURE_WITH_VALUES_MAX_IDX == PXK_TD_FEATURE_VALUES, "devonn feature table size");
    _Static_assert(ARRAY_SIZE(dev->aui64MMUPageSizeRangeValue) == PXK_TD_MMU_RANGES, "devonn MMU ranges");
    power->features.errata = dev->sDevFeatureCfg.ui64ErnsBrns;
    power->features.features = dev->sDevFeatureCfg.ui64Features;
    power->features.max_dust_count = dev->sDevFeatureCfg.ui32MAXDMCount;
    for (unsigned i = 0; i < PXK_TD_FEATURE_VALUES; i++)
        power->features.values[i] = dev->sDevFeatureCfg.ui32FeaturesValues[i];
    for (unsigned i = 0; i < PXK_TD_MMU_RANGES; i++)
        power->mmu_ranges[i] = dev->aui64MMUPageSizeRangeValue[i];
}

static PVRSRV_ERROR XnuTDSendFWImage(IMG_HANDLE context, PVRSRV_TD_FW_PARAMS *params)
{
    PVRSRV_DEVICE_CONFIG *cfg = context;
    if (!cfg || !cfg->psDevNode || !cfg->psDevNode->pvDevice || !params || !params->pvFirmware ||
        !params->ui32FirmwareSize) {
        PVRXnuLogf("GPUEB: DDK did not supply the firmware image or device context");
        return PVRSRV_ERROR_INVALID_PARAMS;
    }
    PVRSRV_RGXDEV_INFO *dev = cfg->psDevNode->pvDevice;
    struct pxk_td_image packet = {0};
    packet.boot.code_va = params->uFWP.sMeta.sFWCodeDevVAddr.uiAddr;
    packet.boot.data_va = params->uFWP.sMeta.sFWDataDevVAddr.uiAddr;
    packet.boot.core_code_va = params->uFWP.sMeta.sFWCorememCodeDevVAddr.uiAddr;
    packet.boot.core_code_fw = params->uFWP.sMeta.sFWCorememCodeFWAddr.ui32Addr;
    packet.boot.core_code_size = params->uFWP.sMeta.uiFWCorememCodeSize;
    packet.boot.core_data_va = params->uFWP.sMeta.sFWCorememDataDevVAddr.uiAddr;
    packet.boot.core_data_fw = params->uFWP.sMeta.sFWCorememDataFWAddr.ui32Addr;
    packet.boot.threads = params->uFWP.sMeta.ui32NumThreads;
    packet.image_size = params->ui32FirmwareSize;
    XnuTDPowerFeatures(&packet.power, dev);
    /* Local aligned temporaries avoid taking an address of a packed u64. */
    uint64_t address[4];
    PVRSRV_ERROR e = XnuTDPhysical("code", dev->psRGXFWCodeMemDesc, IMG_FALSE, &address[0]);
    if (e == PVRSRV_OK)
        e = XnuTDPhysical("data", dev->psRGXFWDataMemDesc, IMG_FALSE, &address[1]);
    if (e == PVRSRV_OK)
        e = XnuTDPhysical("core-code", dev->psRGXFWCorememCodeMemDesc, packet.boot.core_code_size == 0,
                          &address[2]);
    if (e == PVRSRV_OK)
        e = XnuTDPhysical("core-data", dev->psRGXFWIfCorememDataStoreMemDesc, packet.boot.core_data_va == 0,
                          &address[3]);
    if (e != PVRSRV_OK)
        return e;
    packet.code_pa = address[0];
    packet.data_pa = address[1];
    packet.core_code_pa = address[2];
    packet.core_data_pa = address[3];
    return pvrgpu_td_image(&packet, params->pvFirmware) == 0 ? PVRSRV_OK : PVRSRV_ERROR_INIT_FAILURE;
}

static PVRSRV_ERROR XnuTDSetPowerParams(IMG_HANDLE context, PVRSRV_TD_POWER_PARAMS *params)
{
    PVRSRV_DEVICE_CONFIG *cfg = context;
    if (!cfg || !cfg->psDevNode || !cfg->psDevNode->pvDevice || !params || !params->sPCAddr.uiAddr)
        return PVRSRV_ERROR_INVALID_PARAMS;
    struct pxk_td_power power = {0};
    /* BXM uses META. The MIPS-only members of the DDK input are uninitialized. */
    power.page_catalog = params->sPCAddr.uiAddr;
    XnuTDPowerFeatures(&power, cfg->psDevNode->pvDevice);
    return pvrgpu_td_params(&power) == 0 ? PVRSRV_OK : PVRSRV_ERROR_DEVICE_POWER_CHANGE_FAILURE;
}
static PVRSRV_ERROR XnuTDStart(IMG_HANDLE unused)
{
    PVR_UNREFERENCED_PARAMETER(unused);
    return pvrgpu_td_start() == 0 ? PVRSRV_OK : PVRSRV_ERROR_DEVICE_POWER_CHANGE_FAILURE;
}
static PVRSRV_ERROR XnuTDStop(IMG_HANDLE unused)
{
    PVR_UNREFERENCED_PARAMETER(unused);
    return pvrgpu_td_stop() == 0 ? PVRSRV_OK : PVRSRV_ERROR_DEVICE_POWER_CHANGE_FAILURE;
}
