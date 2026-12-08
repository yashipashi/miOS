/* Exercise the production DDK address translator with modelled PMR pages. */
#include "../../../kernel/mediatek/common/gpu/pvr/xnu/sysconfig_xnu.c"
#include <assert.h>

static uint64_t pages[4];
static unsigned shift = 12, pinned;
static IMG_BOOL page_valid = IMG_TRUE;
static IMG_UINT32 translated;
static int lock_error;

void PVRXnuLogf(const char *fmt, ...)
{
    (void)fmt;
}
IMG_UINT32 PMR_GetLog2Contiguity(const PMR *pmr)
{
    (void)pmr;
    return shift;
}
PVRSRV_ERROR PMR_LogicalSize(const PMR *pmr, IMG_DEVMEM_SIZE_T *n)
{
    (void)pmr;
    *n = 4ull << shift;
    return PVRSRV_OK;
}
PVRSRV_ERROR PMRLockSysPhysAddresses(PMR *pmr)
{
    (void)pmr;
    if (lock_error)
        return PVRSRV_ERROR_INVALID_PARAMS;
    assert(!pinned++);
    return PVRSRV_OK;
}
PVRSRV_ERROR PMRUnlockSysPhysAddresses(PMR *pmr)
{
    (void)pmr;
    assert(pinned-- == 1);
    return PVRSRV_OK;
}
PVRSRV_ERROR PMR_DevPhysAddr(const PMR *pmr, IMG_UINT32 native_shift, IMG_UINT32 count,
                             IMG_DEVMEM_OFFSET_T logical, IMG_DEV_PHYADDR *pa, IMG_BOOL *valid)
{
    (void)pmr;
    assert(pinned && shift == native_shift && count == 1);
    assert((logical & ((1ull << shift) - 1)) == 0 && (logical >> shift) < 4);
    ++translated;
    pa->uiAddr = pages[logical >> shift];
    *valid = page_valid;
    return PVRSRV_OK;
}
int main(void)
{
    DEVMEM_IMPORT import = {0};
    DEVMEM_MEMDESC desc = {0};
    uint64_t base = 0;
    import.hPMR = (IMG_HANDLE)&desc;
    desc.psImport = &import;
    desc.uiOffset = 0x480;
    desc.uiAllocSize = 0x2800;
    g_sPlatform.trusted_pa = 0x100000;
    g_sPlatform.trusted_size = 0x4000;
    for (unsigned i = 0; i < 4; i++)
        pages[i] = g_sPlatform.trusted_pa + (i << shift);
    assert(XnuTDPhysical("test", &desc, IMG_FALSE, &base) == PVRSRV_OK);
    assert(base == 0x100480 && translated == 3 && !pinned);
    assert(XnuTDPhysical("test", NULL, IMG_TRUE, &base) == PVRSRV_OK && base == 0);
    assert(XnuTDPhysical("test", NULL, IMG_FALSE, &base) != PVRSRV_OK);
    /* A hole inside the allowed heap is still forbidden. */
    pages[1] += 0x1000;
    assert(XnuTDPhysical("test", &desc, IMG_FALSE, &base) != PVRSRV_OK && !pinned);
    pages[1] -= 0x1000;
    /* Last byte of this suballocation crosses the grant. */
    g_sPlatform.trusted_size = 0x2c7f;
    assert(XnuTDPhysical("test", &desc, IMG_FALSE, &base) != PVRSRV_OK && !pinned);
    g_sPlatform.trusted_size = 0x4000;
    page_valid = IMG_FALSE;
    assert(XnuTDPhysical("test", &desc, IMG_FALSE, &base) != PVRSRV_OK && !pinned);
    page_valid = IMG_TRUE;
    desc.uiOffset = 0x3f00;
    assert(XnuTDPhysical("test", &desc, IMG_FALSE, &base) != PVRSRV_OK);
    desc.uiOffset = 0x480;
    lock_error = 1;
    assert(XnuTDPhysical("test", &desc, IMG_FALSE, &base) != PVRSRV_OK && !pinned);
    return 0;
}
