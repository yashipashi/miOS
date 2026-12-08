/*
 * pvrsrvkm on XNU: OS functions (services/server/include/osfunc.h, services/shared/include/lock.h) on the pxk_*
 * primitives (pvr_xnu_os.h). The XNU counterpart of the DDK's services/server/env/linux/osfunc.c.
 * Written for this port; the interface and its documented semantics are Imagination's (Dual MIT/GPLv2).
 */
#include "img_defs.h"
#include "img_types.h"
#include "pvr_debug.h"
#include "pvrsrv_error.h"
#include "allocmem.h"
#include "lock.h"
#include "osfunc.h"
#include "pvrsrv.h"
#include "physheap.h"
#include "pvrsrv_memallocflags.h"

#include "pvr_xnu_os.h"
#include "pvr_xnu.h"

/* ------------------------------------------------------------------ atomics */

IMG_INT32 OSAtomicRead(const ATOMIC_T *pCounter)
{
	return __atomic_load_n(&pCounter->counter, __ATOMIC_SEQ_CST);
}
void OSAtomicWrite(ATOMIC_T *pCounter, IMG_INT32 v)
{
	__atomic_store_n(&pCounter->counter, v, __ATOMIC_SEQ_CST);
}
IMG_INT32 OSAtomicIncrement(ATOMIC_T *pCounter)
{
	return __atomic_add_fetch(&pCounter->counter, 1, __ATOMIC_SEQ_CST);
}
IMG_INT32 OSAtomicDecrement(ATOMIC_T *pCounter)
{
	return __atomic_sub_fetch(&pCounter->counter, 1, __ATOMIC_SEQ_CST);
}
IMG_INT32 OSAtomicAdd(ATOMIC_T *pCounter, IMG_INT32 v)
{
	return __atomic_add_fetch(&pCounter->counter, v, __ATOMIC_SEQ_CST);
}
IMG_INT32 OSAtomicSubtract(ATOMIC_T *pCounter, IMG_INT32 v)
{
	return __atomic_sub_fetch(&pCounter->counter, v, __ATOMIC_SEQ_CST);
}
/* Add v unless the value is t; returns the old value (as the Linux env's atomic_add_unless based macro). */
IMG_INT32 OSAtomicAddUnless(ATOMIC_T *pCounter, IMG_INT32 v, IMG_INT32 t)
{
	IMG_INT32 c = OSAtomicRead(pCounter);
	while (c != t) {
		if (__atomic_compare_exchange_n(&pCounter->counter, &c, c + v, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) {
			break;
		}
	}
	return c;
}
IMG_INT32 OSAtomicSubtractUnless(ATOMIC_T *pCounter, IMG_INT32 v, IMG_INT32 t)
{
	return OSAtomicAddUnless(pCounter, -v, t);
}
IMG_INT32 OSAtomicCompareExchange(ATOMIC_T *pCounter, IMG_INT32 oldv, IMG_INT32 newv)
{
	__atomic_compare_exchange_n(&pCounter->counter, &oldv, newv, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
	return oldv;    /* the value found */
}
IMG_INT32 OSAtomicExchange(ATOMIC_T *pCounter, IMG_INT32 iNewVal)
{
	return __atomic_exchange_n(&pCounter->counter, iNewVal, __ATOMIC_SEQ_CST);
}
IMG_INT32 OSAtomicOr(ATOMIC_T *pCounter, IMG_INT32 iVal)
{
	return __atomic_or_fetch(&pCounter->counter, iVal, __ATOMIC_SEQ_CST);
}

/* ------------------------------------------------------------------ locks */

PVRSRV_ERROR OSLockCreate(POS_LOCK *phLock)
{
	*phLock = (POS_LOCK)pxk_mutex_alloc();
	return *phLock ? PVRSRV_OK : PVRSRV_ERROR_OUT_OF_MEMORY;
}
PVRSRV_ERROR OSLockDestroy(POS_LOCK hLock)
{
	if (hLock) {
		pxk_mutex_free(hLock);
	}
	return PVRSRV_OK;
}
void OSLockAcquire(POS_LOCK hLock)
{
	pxk_mutex_lock(hLock);
}
IMG_BOOL OSTryLockAcquire(POS_LOCK hLock)
{
	return pxk_mutex_trylock(hLock) ? IMG_TRUE : IMG_FALSE;
}
void OSLockRelease(POS_LOCK hLock)
{
	pxk_mutex_unlock(hLock);
}
IMG_BOOL OSLockIsLocked(POS_LOCK hLock)
{
	return pxk_mutex_owned(hLock) ? IMG_TRUE : IMG_FALSE;
}

PVRSRV_ERROR OSWRLockCreate(POSWR_LOCK *ppsLock)
{
	*ppsLock = (POSWR_LOCK)pxk_rw_alloc();
	return *ppsLock ? PVRSRV_OK : PVRSRV_ERROR_OUT_OF_MEMORY;
}
void OSWRLockDestroy(POSWR_LOCK psLock)
{
	if (psLock) {
		pxk_rw_free(psLock);
	}
}
void OSWRLockAcquireRead(POSWR_LOCK psLock)
{
	pxk_rw_lock_shared(psLock);
}
void OSWRLockReleaseRead(POSWR_LOCK psLock)
{
	pxk_rw_unlock_shared(psLock);
}
void OSWRLockAcquireWrite(POSWR_LOCK psLock)
{
	pxk_rw_lock_excl(psLock);
}
void OSWRLockReleaseWrite(POSWR_LOCK psLock)
{
	pxk_rw_unlock_excl(psLock);
}

/* ------------------------------------------------------------------ strings, arithmetic */

IMG_INT32 OSVSNPrintf(IMG_CHAR *pStr, size_t ui32Size, const IMG_CHAR *pszFormat, va_list vaArgs)
{
	return vsnprintf(pStr, ui32Size, pszFormat, vaArgs);
}
IMG_INT32 OSSNPrintf(IMG_CHAR *pStr, size_t ui32Size, const IMG_CHAR *pszFormat, ...)
{
	va_list ap;
	IMG_INT32 n;
	va_start(ap, pszFormat);
	n = vsnprintf(pStr, ui32Size, pszFormat, ap);
	va_end(ap);
	return n;
}
size_t OSStringLength(const IMG_CHAR *pStr)
{
	size_t n = 0;
	while (pStr[n]) {
		n++;
	}
	return n;
}
size_t OSStringNLength(const IMG_CHAR *pStr, size_t uiCount)
{
	size_t n = 0;
	while (n < uiCount && pStr[n]) {
		n++;
	}
	return n;
}
IMG_INT32 OSStringNCompare(const IMG_CHAR *pStr1, const IMG_CHAR *pStr2, size_t uiSize)
{
	for (size_t i = 0; i < uiSize; i++) {
		unsigned char a = (unsigned char)pStr1[i], b = (unsigned char)pStr2[i];
		if (a != b) {
			return a < b ? -1 : 1;
		}
		if (a == 0) {
			break;
		}
	}
	return 0;
}
size_t OSStringLCat(IMG_CHAR *pszDest, const IMG_CHAR *pszSrc, size_t uDstSize)
{
	size_t d = OSStringNLength(pszDest, uDstSize), s = OSStringLength(pszSrc);
	if (d < uDstSize) {
		size_t n = s < uDstSize - d - 1 ? s : uDstSize - d - 1;
		for (size_t i = 0; i < n; i++) {
			pszDest[d + i] = pszSrc[i];
		}
		pszDest[d + n] = 0;
	}
	return d + s;
}
/* Only used by the AppHint/debug parsers for "%u"-style single numbers; enough for the km's callers. */
IMG_UINT32 OSVSScanf(const IMG_CHAR *pStr, const IMG_CHAR *pszFormat, ...)
{
	va_list ap;
	IMG_UINT32 matched = 0;
	va_start(ap, pszFormat);
	while (*pszFormat && *pStr) {
		if (*pszFormat == '%') {
			int base = 10;
			IMG_UINT64 v = 0;
			int any = 0, l = 0;
			pszFormat++;
			while (*pszFormat == 'l' || *pszFormat == 'h') {
				l += *pszFormat == 'l';
				pszFormat++;
			}
			if (*pszFormat == 'x' || *pszFormat == 'X') {
				base = 16;
			}
			if (base == 16 && pStr[0] == '0' && (pStr[1] == 'x' || pStr[1] == 'X')) {
				pStr += 2;
			}
			for (;; pStr++) {
				int c = *pStr, dv;
				if (c >= '0' && c <= '9') {
					dv = c - '0';
				} else if (base == 16 && c >= 'a' && c <= 'f') {
					dv = c - 'a' + 10;
				} else if (base == 16 && c >= 'A' && c <= 'F') {
					dv = c - 'A' + 10;
				} else {
					break;
				}
				v = v * (IMG_UINT64)base + (IMG_UINT64)dv;
				any = 1;
			}
			if (!any) {
				break;
			}
			if (l >= 2) {
				*va_arg(ap, IMG_UINT64 *) = v;
			} else {
				*va_arg(ap, IMG_UINT32 *) = (IMG_UINT32)v;
			}
			matched++;
			pszFormat++;
		} else if (*pszFormat++ != *pStr++) {
			break;
		}
	}
	va_end(ap);
	return matched;
}
IMG_UINT64 OSDivide64r64(IMG_UINT64 ui64Divident, IMG_UINT32 ui32Divisor, IMG_UINT32 *pui32Remainder)
{
	*pui32Remainder = (IMG_UINT32)(ui64Divident % ui32Divisor);
	return ui64Divident / ui32Divisor;
}
IMG_UINT32 OSDivide64(IMG_UINT64 ui64Divident, IMG_UINT32 ui32Divisor, IMG_UINT32 *pui32Remainder)
{
	*pui32Remainder = (IMG_UINT32)(ui64Divident % ui32Divisor);
	return (IMG_UINT32)(ui64Divident / ui32Divisor);
}

/* ------------------------------------------------------------------ time */

IMG_UINT64 OSClockns64(void)
{
	return pxk_time_ns();
}
IMG_UINT64 OSClockus64(void)
{
	return pxk_time_ns() / 1000;
}
IMG_UINT32 OSClockus(void)
{
	return (IMG_UINT32)(pxk_time_ns() / 1000);
}
IMG_UINT32 OSClockms(void)
{
	return (IMG_UINT32)(pxk_time_ns() / 1000000);
}
PVRSRV_ERROR OSClockMonotonicns64(IMG_UINT64 *pui64Time)
{
	*pui64Time = pxk_time_ns();
	return PVRSRV_OK;
}
IMG_UINT64 OSClockMonotonicRawns64(void)
{
	return pxk_time_ns();
}
void OSWaitus(IMG_UINT32 ui32Timeus)
{
	pxk_delay_us(ui32Timeus);
}
void OSSleepms(IMG_UINT32 ui32Timems)
{
	pxk_sleep_ms(ui32Timems);
}
void OSReleaseThreadQuanta(void)
{
	pxk_yield();
}

/* ------------------------------------------------------------------ barriers, registers */

void OSWriteMemoryBarrier(void)
{
	__asm__ volatile ("dmb oshst" ::: "memory");
}
void OSReadMemoryBarrier(void)
{
	__asm__ volatile ("dmb oshld" ::: "memory");
}
void OSMemoryBarrier(void)
{
	__asm__ volatile ("dmb osh" ::: "memory");
}
IMG_UINT8 OSReadHWReg8(volatile void *pvLinRegBaseAddr, IMG_UINT32 ui32Offset)
{
	return *(volatile IMG_UINT8 *)((volatile IMG_BYTE *)pvLinRegBaseAddr + ui32Offset);
}
IMG_UINT16 OSReadHWReg16(volatile void *pvLinRegBaseAddr, IMG_UINT32 ui32Offset)
{
	return *(volatile IMG_UINT16 *)((volatile IMG_BYTE *)pvLinRegBaseAddr + ui32Offset);
}
IMG_UINT32 OSReadHWReg32(volatile void *pvLinRegBaseAddr, IMG_UINT32 ui32Offset)
{
	IMG_UINT32 v = *(volatile IMG_UINT32 *)((volatile IMG_BYTE *)pvLinRegBaseAddr + ui32Offset);
	__asm__ volatile ("dmb oshld" ::: "memory");
	return v;
}
/* Two 32-bit accesses, low word first, as the Linux env (the RGX bus is 32-bit for the AP). */
IMG_UINT64 OSReadHWReg64(volatile void *pvLinRegBaseAddr, IMG_UINT32 ui32Offset)
{
	IMG_UINT64 lo = OSReadHWReg32(pvLinRegBaseAddr, ui32Offset);
	IMG_UINT64 hi = OSReadHWReg32(pvLinRegBaseAddr, ui32Offset + 4);
	return hi << 32 | lo;
}
void OSWriteHWReg8(volatile void *pvLinRegBaseAddr, IMG_UINT32 ui32Offset, IMG_UINT8 ui8Value)
{
	__asm__ volatile ("dmb oshst" ::: "memory");
	*(volatile IMG_UINT8 *)((volatile IMG_BYTE *)pvLinRegBaseAddr + ui32Offset) = ui8Value;
}
void OSWriteHWReg16(volatile void *pvLinRegBaseAddr, IMG_UINT32 ui32Offset, IMG_UINT16 ui16Value)
{
	__asm__ volatile ("dmb oshst" ::: "memory");
	*(volatile IMG_UINT16 *)((volatile IMG_BYTE *)pvLinRegBaseAddr + ui32Offset) = ui16Value;
}
void OSWriteHWReg32(volatile void *pvLinRegBaseAddr, IMG_UINT32 ui32Offset, IMG_UINT32 ui32Value)
{
	__asm__ volatile ("dmb oshst" ::: "memory");
	*(volatile IMG_UINT32 *)((volatile IMG_BYTE *)pvLinRegBaseAddr + ui32Offset) = ui32Value;
}
void OSWriteHWReg64(volatile void *pvLinRegBaseAddr, IMG_UINT32 ui32Offset, IMG_UINT64 ui64Value)
{
	OSWriteHWReg32(pvLinRegBaseAddr, ui32Offset, (IMG_UINT32)ui64Value);
	OSWriteHWReg32(pvLinRegBaseAddr, ui32Offset + 4, (IMG_UINT32)(ui64Value >> 32));
}

/* ------------------------------------------------------------------ pages, mappings, caches */

size_t OSGetPageSize(void)
{
	return (size_t)1 << pxk_client_page_shift();
}
size_t OSGetPageShift(void)
{
	return pxk_client_page_shift();
}
size_t OSGetOrder(size_t uSize)
{
	size_t pages = (uSize + PAGE_SIZE - 1) >> PAGE_SHIFT, order = 0;
	while (((size_t)1 << order) < pages) {
		order++;
	}
	return order;
}
IMG_UINT64 OSGetRAMSize(void)
{
	return pxk_ram_size();
}

static enum pxk_cache
xnu_cache_mode(PVRSRV_MEMALLOCFLAGS_T uiFlags)
{
	switch (PVRSRV_CPU_CACHE_MODE(uiFlags)) {
	case PVRSRV_MEMALLOCFLAG_CPU_CACHE_COHERENT:
	case PVRSRV_MEMALLOCFLAG_CPU_CACHE_INCOHERENT:
		return PXK_CACHE_CACHED;
	default:
		return PXK_CACHE_WC;
	}
}
enum pxk_cache PVRXnuCacheMode(PVRSRV_MEMALLOCFLAGS_T uiFlags)
{
	return xnu_cache_mode(uiFlags);
}

void *OSMapPhysToLin(IMG_CPU_PHYADDR BasePAddr, size_t ui32Bytes, PVRSRV_MEMALLOCFLAGS_T uiFlags)
{
	/* Register banks come here with uncached flags; device memory for them, normal memory otherwise. */
	enum pxk_cache c = xnu_cache_mode(uiFlags);
	if (PVRXnuIsRegisterRange(BasePAddr.uiAddr, ui32Bytes)) {
		c = PXK_CACHE_UNCACHED;
	}
	return pxk_map_phys(BasePAddr.uiAddr, ui32Bytes, c);
}
IMG_BOOL OSUnMapPhysToLin(void *pvLinAddr, size_t ui32Bytes)
{
	return pxk_unmap_phys(pvLinAddr, ui32Bytes) == 0 ? IMG_TRUE : IMG_FALSE;
}

/* PG_HANDLE.u.pvHandle = the pxk contiguous-allocation cookie; it also records the kernel VA. */
typedef struct {
	void *cookie;
	void *va;
	IMG_UINT64 pa;
	size_t size;
} XNU_CONTIG;

PVRSRV_ERROR OSPhyContigPagesAlloc(PVRSRV_DEVICE_NODE *psDevNode, size_t uiSize, PG_HANDLE *psMemHandle,
    IMG_DEV_PHYADDR *psDevPAddr, IMG_PID uiPid)
{
	XNU_CONTIG *c = pxk_zalloc(sizeof(*c));
	PVR_UNREFERENCED_PARAMETER(uiPid);
	if (c == NULL) {
		return PVRSRV_ERROR_OUT_OF_MEMORY;
	}
	c->size = (uiSize + PAGE_SIZE - 1) & ~(size_t)(PAGE_SIZE - 1);
	c->va = pxk_contig_alloc(c->size, &c->pa, &c->cookie);
	if (c->va == NULL) {
		pxk_free(c);
		return PVRSRV_ERROR_OUT_OF_MEMORY;
	}
	psMemHandle->u.pvHandle = c;
	psMemHandle->uiOrder = (IMG_BYTE)OSGetOrder(c->size);
	/* MT6855: the GPU sees system physical addresses (40-bit), no translation. */
	psDevPAddr->uiAddr = c->pa;
	return PVRSRV_OK;
}
void OSPhyContigPagesFree(PVRSRV_DEVICE_NODE *psDevNode, PG_HANDLE *psMemHandle)
{
	XNU_CONTIG *c = psMemHandle->u.pvHandle;
	PVR_UNREFERENCED_PARAMETER(psDevNode);
	if (c) {
		pxk_contig_free(c->cookie);
		pxk_free(c);
		psMemHandle->u.pvHandle = NULL;
	}
}
PVRSRV_ERROR OSPhyContigPagesMap(PVRSRV_DEVICE_NODE *psDevNode, PG_HANDLE *psMemHandle, size_t uiSize,
    IMG_DEV_PHYADDR *psDevPAddr, void **pvPtr)
{
	XNU_CONTIG *c = psMemHandle->u.pvHandle;
	PVR_UNREFERENCED_PARAMETER(psDevNode);
	PVR_UNREFERENCED_PARAMETER(uiSize);
	PVR_UNREFERENCED_PARAMETER(psDevPAddr);
	*pvPtr = c->va;         /* permanently mapped (wired kernel memory) */
	return PVRSRV_OK;
}
void OSPhyContigPagesUnmap(PVRSRV_DEVICE_NODE *psDevNode, PG_HANDLE *psMemHandle, void *pvPtr)
{
	PVR_UNREFERENCED_PARAMETER(psDevNode);
	PVR_UNREFERENCED_PARAMETER(psMemHandle);
	PVR_UNREFERENCED_PARAMETER(pvPtr);
}
PVRSRV_ERROR OSPhyContigPagesClean(PVRSRV_DEVICE_NODE *psDevNode, PG_HANDLE *psMemHandle, IMG_UINT32 uiOffset,
    IMG_UINT32 uiLength)
{
	XNU_CONTIG *c = psMemHandle->u.pvHandle;
	PVR_UNREFERENCED_PARAMETER(psDevNode);
	pxk_dcache_clean((IMG_BYTE *)c->va + uiOffset, uiLength);
	return PVRSRV_OK;
}

void OSCPUCacheFlushRangeKM(PVRSRV_DEVICE_NODE *psDevNode, void *pvVirtStart, void *pvVirtEnd,
    IMG_CPU_PHYADDR sCPUPhysStart, IMG_CPU_PHYADDR sCPUPhysEnd)
{
	PVR_UNREFERENCED_PARAMETER(psDevNode);
	PVR_UNREFERENCED_PARAMETER(sCPUPhysStart);
	PVR_UNREFERENCED_PARAMETER(sCPUPhysEnd);
	pxk_dcache_flush(pvVirtStart, (size_t)((IMG_BYTE *)pvVirtEnd - (IMG_BYTE *)pvVirtStart));
}
void OSCPUCacheCleanRangeKM(PVRSRV_DEVICE_NODE *psDevNode, void *pvVirtStart, void *pvVirtEnd,
    IMG_CPU_PHYADDR sCPUPhysStart, IMG_CPU_PHYADDR sCPUPhysEnd)
{
	PVR_UNREFERENCED_PARAMETER(psDevNode);
	PVR_UNREFERENCED_PARAMETER(sCPUPhysStart);
	PVR_UNREFERENCED_PARAMETER(sCPUPhysEnd);
	pxk_dcache_clean(pvVirtStart, (size_t)((IMG_BYTE *)pvVirtEnd - (IMG_BYTE *)pvVirtStart));
}
void OSCPUCacheInvalidateRangeKM(PVRSRV_DEVICE_NODE *psDevNode, void *pvVirtStart, void *pvVirtEnd,
    IMG_CPU_PHYADDR sCPUPhysStart, IMG_CPU_PHYADDR sCPUPhysEnd)
{
	PVR_UNREFERENCED_PARAMETER(psDevNode);
	PVR_UNREFERENCED_PARAMETER(sCPUPhysStart);
	PVR_UNREFERENCED_PARAMETER(sCPUPhysEnd);
	pxk_dcache_invalidate(pvVirtStart, (size_t)((IMG_BYTE *)pvVirtEnd - (IMG_BYTE *)pvVirtStart));
}
/* arm64: set/way-free maintenance by VA (dc cvac/civac/ivac), as the Linux arm64 env. */
OS_CACHE_OP_ADDR_TYPE OSCPUCacheOpAddressType(PHYS_HEAP_TYPE ePhysHeapType)
{
	PVR_UNREFERENCED_PARAMETER(ePhysHeapType);
	return OS_CACHE_OP_ADDR_TYPE_VIRTUAL;
}
IMG_UINT32 OSCPUCacheAttributeSize(OS_CPU_CACHE_ATTRIBUTE eCacheAttribute)
{
	return eCacheAttribute == OS_CPU_CACHE_ATTRIBUTE_LINE_SIZE ? pxk_dcache_line() : 0;
}
/* Unaligned accesses to write-combined (Normal-NC) memory are fine; device memory is never handed out. */
IMG_BOOL OSIsWriteCombineUnalignedSafe(void)
{
	return IMG_TRUE;
}
PVRSRV_ERROR OSChangeSparseMemCPUAddrMap(void **psPageArray, IMG_UINT64 sCpuVAddrBase, IMG_CPU_PHYADDR sCpuPAHeapBase,
    IMG_UINT32 ui32AllocPageCount, IMG_UINT32 *pai32AllocIndices, IMG_UINT32 ui32FreePageCount,
    IMG_UINT32 *pai32FreeIndices, IMG_BOOL bIsLMA)
{
	/* Sparse CPU remapping of a live user mapping: not supported yet (no sparse PMRs are mapped). */
	PVR_UNREFERENCED_PARAMETER(psPageArray);
	PVR_UNREFERENCED_PARAMETER(sCpuVAddrBase);
	PVR_UNREFERENCED_PARAMETER(sCpuPAHeapBase);
	PVR_UNREFERENCED_PARAMETER(ui32AllocPageCount);
	PVR_UNREFERENCED_PARAMETER(pai32AllocIndices);
	PVR_UNREFERENCED_PARAMETER(ui32FreePageCount);
	PVR_UNREFERENCED_PARAMETER(pai32FreeIndices);
	PVR_UNREFERENCED_PARAMETER(bIsLMA);
	return PVRSRV_ERROR_NOT_IMPLEMENTED;
}

/* ------------------------------------------------------------------ processes */

IMG_PID OSGetCurrentProcessID(void)
{
	return pxk_in_interrupt() ? (IMG_PID)KERNEL_ID : (IMG_PID)pxk_pid();
}
IMG_PID OSGetCurrentVirtualProcessID(void)
{
	return OSGetCurrentProcessID();
}
uintptr_t OSGetCurrentThreadID(void)
{
	return pxk_in_interrupt() ? (uintptr_t)KERNEL_ID : (uintptr_t)pxk_tid();
}
IMG_PID OSGetCurrentClientProcessIDKM(void)
{
	return OSGetCurrentProcessID();
}
uintptr_t OSGetCurrentClientThreadIDKM(void)
{
	return OSGetCurrentThreadID();
}
IMG_CHAR *OSGetCurrentClientProcessNameKM(void)
{
	/* The DDK only prints it; one buffer per call site is good enough (Linux returns current->comm). */
	static IMG_CHAR name[32];
	pxk_proc_name(name, sizeof(name));
	return name;
}
IMG_UINT64 OSGetCurrentProcessVASpaceSize(void)
{
	return pxk_task_va_size();
}
uintptr_t OSAcquireCurrentPPIDResourceRefKM(void)
{
	return (uintptr_t)pxk_pid();
}
void OSReleasePPIDResourceRefKM(uintptr_t psPPIDResource)
{
	PVR_UNREFERENCED_PARAMETER(psPPIDResource);
}
PVRSRV_ERROR OSDebugSignalPID(IMG_UINT32 ui32PID)
{
	PVR_UNREFERENCED_PARAMETER(ui32PID);
	return PVRSRV_ERROR_NOT_SUPPORTED;
}

/* ------------------------------------------------------------------ user copies */

PVRSRV_ERROR OSCopyToUser(void *pvProcess, void __user *pvDest, const void *pvSrc, size_t ui32Bytes)
{
	PVR_UNREFERENCED_PARAMETER(pvProcess);
	if (ui32Bytes == 0) {
		return PVRSRV_OK;
	}
	return pxk_copyout(pvSrc, pvDest, ui32Bytes) == 0 ? PVRSRV_OK : PVRSRV_ERROR_FAILED_TO_COPY_VIRT_MEMORY;
}
PVRSRV_ERROR OSCopyFromUser(void *pvProcess, void *pvDest, const void __user *pvSrc, size_t ui32Bytes)
{
	PVR_UNREFERENCED_PARAMETER(pvProcess);
	if (ui32Bytes == 0) {
		return PVRSRV_OK;
	}
	return pxk_copyin(pvSrc, pvDest, ui32Bytes) == 0 ? PVRSRV_OK : PVRSRV_ERROR_FAILED_TO_COPY_VIRT_MEMORY;
}

/* ------------------------------------------------------------------ threads */

typedef struct _XNU_THREAD_ {
	PFN_THREAD pfnThread;
	PFN_THREAD_DEBUG_DUMP pfnDebugDump;
	void *hData;
	IMG_CHAR szName[32];
	IMG_BOOL bSupporting;
	void *lock;                     /* pxk mutex + cond: completion for OSThreadDestroy */
	void *cond;
	int done;
	struct _XNU_THREAD_ *next;
} XNU_THREAD;

static void *g_threads_lock;
static XNU_THREAD *g_threads;

static void
xnu_thread_main(void *arg)
{
	XNU_THREAD *t = arg;
	t->pfnThread(t->hData);
	pxk_mutex_lock(t->lock);
	t->done = 1;
	pxk_cond_broadcast(t->cond);
	pxk_mutex_unlock(t->lock);
}

PVRSRV_ERROR OSThreadCreatePriority(IMG_HANDLE *phThread, IMG_CHAR *pszThreadName, PFN_THREAD pfnThread,
    PFN_THREAD_DEBUG_DUMP pfnDebugDumpCB, IMG_BOOL bIsSupportingThread, void *hData, OS_THREAD_LEVEL eThreadPriority)
{
	XNU_THREAD *t = pxk_zalloc(sizeof(*t));
	enum pxk_prio prio = PXK_PRIO_NORMAL;
	if (t == NULL) {
		return PVRSRV_ERROR_OUT_OF_MEMORY;
	}
	t->pfnThread = pfnThread;
	t->pfnDebugDump = pfnDebugDumpCB;
	t->hData = hData;
	t->bSupporting = bIsSupportingThread;
	OSStringLCopy(t->szName, pszThreadName ? pszThreadName : "pvr", sizeof(t->szName));
	t->lock = pxk_mutex_alloc();
	t->cond = pxk_cond_alloc();
	if (t->lock == NULL || t->cond == NULL) {
		goto fail;
	}
	if (eThreadPriority == OS_THREAD_HIGHEST_PRIORITY || eThreadPriority == OS_THREAD_HIGH_PRIORITY) {
		prio = PXK_PRIO_HIGH;
	} else if (eThreadPriority == OS_THREAD_LOW_PRIORITY || eThreadPriority == OS_THREAD_LOWEST_PRIORITY) {
		prio = PXK_PRIO_LOW;
	}
	pxk_mutex_lock(g_threads_lock);
	t->next = g_threads;
	g_threads = t;
	pxk_mutex_unlock(g_threads_lock);
	if (pxk_thread_start(xnu_thread_main, t, prio) != 0) {
		XNU_THREAD **pp;
		pxk_mutex_lock(g_threads_lock);
		for (pp = &g_threads; *pp; pp = &(*pp)->next) {
			if (*pp == t) {
				*pp = t->next;
				break;
			}
		}
		pxk_mutex_unlock(g_threads_lock);
		goto fail;
	}
	*phThread = t;
	return PVRSRV_OK;
fail:
	if (t->lock) {
		pxk_mutex_free(t->lock);
	}
	if (t->cond) {
		pxk_cond_free(t->cond);
	}
	pxk_free(t);
	return PVRSRV_ERROR_OUT_OF_MEMORY;
}
PVRSRV_ERROR OSThreadCreate(IMG_HANDLE *phThread, IMG_CHAR *pszThreadName, PFN_THREAD pfnThread,
    PFN_THREAD_DEBUG_DUMP pfnDebugDumpCB, IMG_BOOL bIsSupportingThread, void *hData)
{
	return OSThreadCreatePriority(phThread, pszThreadName, pfnThread, pfnDebugDumpCB, bIsSupportingThread, hData,
	           OS_THREAD_NOSET_PRIORITY);
}
/* Waits for the thread function to return (the caller has told it to stop), then frees the handle. */
PVRSRV_ERROR OSThreadDestroy(IMG_HANDLE hThread)
{
	XNU_THREAD *t = hThread, **pp;
	if (t == NULL) {
		return PVRSRV_ERROR_INVALID_PARAMS;
	}
	pxk_mutex_lock(t->lock);
	while (!t->done) {
		if (pxk_cond_wait(t->cond, t->lock, 10 * 1000 * 1000)) {
			pxk_mutex_unlock(t->lock);
			PVR_DPF((PVR_DBG_ERROR, "%s: thread '%s' did not exit", __func__, t->szName));
			return PVRSRV_ERROR_RETRY;
		}
	}
	pxk_mutex_unlock(t->lock);
	pxk_mutex_lock(g_threads_lock);
	for (pp = &g_threads; *pp; pp = &(*pp)->next) {
		if (*pp == t) {
			*pp = t->next;
			break;
		}
	}
	pxk_mutex_unlock(g_threads_lock);
	pxk_mutex_free(t->lock);
	pxk_cond_free(t->cond);
	pxk_free(t);
	return PVRSRV_OK;
}
void OSThreadDumpInfo(DUMPDEBUG_PRINTF_FUNC *pfnDumpDebugPrintf, void *pvDumpDebugFile)
{
	XNU_THREAD *t;
	PVR_DUMPDEBUG_LOG("Thread info:");
	pxk_mutex_lock(g_threads_lock);
	for (t = g_threads; t; t = t->next) {
		PVR_DUMPDEBUG_LOG("  %s (%s)%s", t->szName, t->bSupporting ? "supporting" : "core",
		    t->done ? " exited" : "");
		if (t->pfnDebugDump) {
			t->pfnDebugDump(pfnDumpDebugPrintf, pvDumpDebugFile);
		}
	}
	pxk_mutex_unlock(g_threads_lock);
}

/* ------------------------------------------------------------------ MISR (deferred interrupt work) */

PVRSRV_ERROR OSInstallMISR(IMG_HANDLE *hMISRData, PFN_MISR pfnMISR, void *hData, const IMG_CHAR *pszMisrName)
{
	PVR_UNREFERENCED_PARAMETER(pszMisrName);
	*hMISRData = pxk_work_alloc(pfnMISR, hData);
	return *hMISRData ? PVRSRV_OK : PVRSRV_ERROR_OUT_OF_MEMORY;
}
PVRSRV_ERROR OSUninstallMISR(IMG_HANDLE hMISRData)
{
	if (hMISRData) {
		pxk_work_free(hMISRData);
	}
	return PVRSRV_OK;
}
PVRSRV_ERROR OSScheduleMISR(IMG_HANDLE hMISRData)
{
	pxk_work_schedule(hMISRData);
	return PVRSRV_OK;
}

/* ------------------------------------------------------------------ misc */

void OSDumpStack(void)
{
	pxk_backtrace();
}
void OSPanic(void)
{
	pxk_panic("pvrsrvkm: OSPanic");
}
void OSDumpVersionInfo(DUMPDEBUG_PRINTF_FUNC *pfnDumpDebugPrintf, void *pvDumpDebugFile)
{
	PVR_DUMPDEBUG_LOG("OS kernel info: XNU (mapple), devonn MT6855");
}

/* Called once from PVRSRVCommonDriverInit. */
PVRSRV_ERROR OSInitEnvData(void)
{
	return PVRSRV_OK;
}
void OSDeInitEnvData(void)
{
}

/* Before anything else in the km: the locks the OS layer itself needs. */
PVRSRV_ERROR PVRXnuOSFuncInit(void)
{
	if (g_threads_lock == NULL) {
		g_threads_lock = pxk_mutex_alloc();
	}
	return g_threads_lock ? PVRSRV_OK : PVRSRV_ERROR_OUT_OF_MEMORY;
}
