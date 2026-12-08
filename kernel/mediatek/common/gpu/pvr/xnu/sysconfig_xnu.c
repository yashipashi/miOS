/*
 * pvrsrvkm on XNU: the system layer for devonn (MT6855, BXM-8-256), modelled on the DDK's
 * services/system/volcanic/rgx_nohw/sysconfig.c (Imagination, Dual MIT/GPLv2). Values that the stock MediaTek
 * system layer sets (facts only; that file is GPL-2.0 and not vendored): device name "RGX", no cache snooping,
 * active power management on, power off in the pre-power callback and on in the post-power callback.
 *
 * Differences from stock:
 *   - Physical memory: one heap for every usage (GPU local, CPU local, FW main/config/code/data). By default
 *     UMA (OS pages, physmem_osmem_xnu.c), as stock; with a carve-out (boot-arg mi_pvrkm_mb=N, PVRKM.cpp) an
 *     LMA heap over it instead, which gives physically contiguous GPU memory (simpler to debug).
 *   - Production devonn uses the trusted firmware assignment and callbacks.
 *     The host bridge model exercises the ordinary system-memory heap.
 */
#include "img_defs.h"
#include "img_types.h"
#include "pvrsrv_error.h"
#include "pvr_debug.h"
#include "allocmem.h"
#include "osfunc.h"
#include "pvrsrv.h"
#include "pvrsrv_device.h"
#include "syscommon.h"
#include "physheap.h"
#include "sysinfo.h"
#include "rgxdevice.h"

#include "pvr_xnu.h"

/* MT6855 mtk_mfgsys.h and the shipped devonn pvrsrvkm timing descriptor. */
#define RGX_XNU_CORE_CLOCK_SPEED        (480 * 1000 * 1000)
#define SYS_RGX_ACTIVE_POWER_LATENCY_MS (3)

static struct pxk_platform g_sPlatform;
static PHYS_HEAP_FUNCTIONS g_sPhysHeapFuncs;
static PHYS_HEAP_CONFIG g_asPhysHeaps[2];
static RGX_TIMING_INFORMATION g_sRGXTimingInfo;
static RGX_DATA g_sRGXData;
static PVRSRV_DEVICE_CONFIG g_sDevConfig;

/* The GPU sees system physical addresses directly (40-bit, no IOMMU in front of it on MT6855). */
static void
XnuCpuPAddrToDevPAddr(IMG_HANDLE hPrivData, IMG_UINT32 n, IMG_DEV_PHYADDR *psDevPAddr, IMG_CPU_PHYADDR *psCpuPAddr)
{
	PVR_UNREFERENCED_PARAMETER(hPrivData);
	for (IMG_UINT32 i = 0; i < n; i++) {
		psDevPAddr[i].uiAddr = psCpuPAddr[i].uiAddr;
	}
}
static void
XnuDevPAddrToCpuPAddr(IMG_HANDLE hPrivData, IMG_UINT32 n, IMG_CPU_PHYADDR *psCpuPAddr, IMG_DEV_PHYADDR *psDevPAddr)
{
	PVR_UNREFERENCED_PARAMETER(hPrivData);
	for (IMG_UINT32 i = 0; i < n; i++) {
		psCpuPAddr[i].uiAddr = psDevPAddr[i].uiAddr;
	}
}

IMG_BOOL PVRXnuIsRegisterRange(IMG_UINT64 pa, size_t len)
{
	return (pa >= g_sPlatform.reg_pa && pa + len <= g_sPlatform.reg_pa + g_sPlatform.reg_size) ? IMG_TRUE : IMG_FALSE;
}

static PVRSRV_ERROR
XnuPrePowerState(IMG_HANDLE hSysData, PVRSRV_SYS_POWER_STATE eNewPowerState,
    PVRSRV_SYS_POWER_STATE eCurrentPowerState, IMG_BOOL bForced)
{
	PVR_UNREFERENCED_PARAMETER(hSysData);
	PVR_UNREFERENCED_PARAMETER(bForced);
	if (eNewPowerState == PVRSRV_SYS_POWER_STATE_OFF && eCurrentPowerState == PVRSRV_SYS_POWER_STATE_ON) {
		if (pxk_gpu_power(0) != 0) {
			PVR_DPF((PVR_DBG_WARNING, "%s: power off refused, GPU left on", __func__));
			return PVRSRV_ERROR_DEVICE_POWER_CHANGE_FAILURE;
		}
	}
	return PVRSRV_OK;
}

static PVRSRV_ERROR
XnuPostPowerState(IMG_HANDLE hSysData, PVRSRV_SYS_POWER_STATE eNewPowerState,
    PVRSRV_SYS_POWER_STATE eCurrentPowerState, IMG_BOOL bForced)
{
	PVR_UNREFERENCED_PARAMETER(hSysData);
	PVR_UNREFERENCED_PARAMETER(bForced);
	if (eNewPowerState == PVRSRV_SYS_POWER_STATE_ON && eCurrentPowerState == PVRSRV_SYS_POWER_STATE_OFF) {
		if (pxk_gpu_power(1) != 0) {
			PVR_DPF((PVR_DBG_ERROR, "%s: GPU power on failed", __func__));
			return PVRSRV_ERROR_DEVICE_POWER_CHANGE_FAILURE;
		}
	}
	return PVRSRV_OK;
}

static IMG_UINT32
XnuClockFreqGet(IMG_HANDLE hSysData)
{
	PVR_UNREFERENCED_PARAMETER(hSysData);
	return g_sRGXTimingInfo.ui32CoreClockSpeed;
}

#if defined(SUPPORT_TRUSTED_DEVICE)
#include "sysconfig_trusted.inc"
#endif

PVRSRV_ERROR SysDevInit(void *pvOSDevice, PVRSRV_DEVICE_CONFIG **ppsDevConfig)
{
	if (pxk_platform_get(&g_sPlatform) != 0 || g_sPlatform.reg_va == NULL) {
		PVR_DPF((PVR_DBG_ERROR, "%s: no RGX platform (registers/carve-out)", __func__));
		return PVRSRV_ERROR_INIT_FAILURE;
	}

	g_sPhysHeapFuncs.pfnCpuPAddrToDevPAddr = XnuCpuPAddrToDevPAddr;
	g_sPhysHeapFuncs.pfnDevPAddrToCpuPAddr = XnuDevPAddrToCpuPAddr;

	g_asPhysHeaps[0].eType = g_sPlatform.carve_size ? PHYS_HEAP_TYPE_LMA : PHYS_HEAP_TYPE_UMA;
	g_asPhysHeaps[0].pszPDumpMemspaceName = g_sPlatform.carve_size ? "LMA" : "SYSMEM";
	g_asPhysHeaps[0].psMemFuncs = &g_sPhysHeapFuncs;
	g_asPhysHeaps[0].sStartAddr.uiAddr = g_sPlatform.carve_pa;
	g_asPhysHeaps[0].sCardBase.uiAddr = g_sPlatform.carve_pa;
	g_asPhysHeaps[0].uiSize = g_sPlatform.carve_size;
	g_asPhysHeaps[0].hPrivData = &g_sDevConfig;
	g_asPhysHeaps[0].ui32UsageFlags = PHYS_HEAP_USAGE_GPU_LOCAL | PHYS_HEAP_USAGE_CPU_LOCAL |
	    PHYS_HEAP_USAGE_FW_MAIN | PHYS_HEAP_USAGE_FW_CONFIG | PHYS_HEAP_USAGE_FW_CODE |
	    PHYS_HEAP_USAGE_FW_PRIV_DATA | PHYS_HEAP_USAGE_GPU_PRIVATE | PHYS_HEAP_USAGE_EXTERNAL;

	g_sRGXTimingInfo.ui32CoreClockSpeed = g_sPlatform.core_clock_hz ? g_sPlatform.core_clock_hz :
	    RGX_XNU_CORE_CLOCK_SPEED;
	g_sRGXTimingInfo.bEnableActivePM = IMG_TRUE;
	/* The factory MTK_USE_HW_APM profile lets RGX firmware manage its
	 * internal shader power island independently of GPUEB rail control. */
	g_sRGXTimingInfo.bEnableRDPowIsland = IMG_TRUE;
	g_sRGXTimingInfo.ui32ActivePMLatencyms =
	    g_sPlatform.active_pm_latency_ms >= 3 && g_sPlatform.active_pm_latency_ms <= 100 ?
	    g_sPlatform.active_pm_latency_ms : SYS_RGX_ACTIVE_POWER_LATENCY_MS;
	g_sRGXData.psRGXTimingInfo = &g_sRGXTimingInfo;

	g_sDevConfig.pvOSDevice = pvOSDevice;
	g_sDevConfig.pszName = "RGX";
	g_sDevConfig.pszVersion = NULL;
	g_sDevConfig.sRegsCpuPBase.uiAddr = g_sPlatform.reg_pa;
	g_sDevConfig.ui32RegsSize = (IMG_UINT32)g_sPlatform.reg_size;
	g_sDevConfig.ui32IRQ = g_sPlatform.irq;
	g_sDevConfig.pasPhysHeaps = g_asPhysHeaps;
	g_sDevConfig.ui32PhysHeapCount = 1;
#if defined(SUPPORT_TRUSTED_DEVICE)
	if (!g_sPlatform.trusted_pa || !g_sPlatform.trusted_size) {
		PVR_DPF((PVR_DBG_ERROR, "%s: no secure firmware heap assignment", __func__));
		return PVRSRV_ERROR_INIT_FAILURE;
	}
	/* MT6855 vendor sysconfig.c assigns these three roles to one secure
	 * LMA. Firmware interface queues remain in application-OS memory. */
	uint32_t secureRoles = PHYS_HEAP_USAGE_GPU_SECURE | PHYS_HEAP_USAGE_FW_CODE | PHYS_HEAP_USAGE_FW_PRIV_DATA;
	g_asPhysHeaps[0].ui32UsageFlags &= ~secureRoles;
	g_asPhysHeaps[1].eType = PHYS_HEAP_TYPE_LMA;
	g_asPhysHeaps[1].pszPDumpMemspaceName = "TD";
	g_asPhysHeaps[1].psMemFuncs = &g_sPhysHeapFuncs;
	g_asPhysHeaps[1].sStartAddr.uiAddr = g_sPlatform.trusted_pa;
	g_asPhysHeaps[1].sCardBase.uiAddr = g_sPlatform.trusted_pa;
	g_asPhysHeaps[1].uiSize = g_sPlatform.trusted_size;
	g_asPhysHeaps[1].ui32UsageFlags = secureRoles;
	g_sDevConfig.ui32PhysHeapCount = 2;
	g_sDevConfig.hSysData = &g_sDevConfig;
	g_sDevConfig.pfnTDSendFWImage = XnuTDSendFWImage;
	g_sDevConfig.pfnTDSetPowerParams = XnuTDSetPowerParams;
	g_sDevConfig.pfnTDRGXStart = XnuTDStart;
	g_sDevConfig.pfnTDRGXStop = XnuTDStop;
	PVRXnuLogf("PVRKM: trusted-device firmware heap %llu bytes; firmware handled by GPUEB",
	    (unsigned long long)g_sPlatform.trusted_size);
#endif
	g_sDevConfig.pfnPrePowerState = XnuPrePowerState;
	g_sDevConfig.pfnPostPowerState = XnuPostPowerState;
	g_sDevConfig.pfnClockFreqGet = XnuClockFreqGet;
	g_sDevConfig.hDevData = &g_sRGXData;
	g_sDevConfig.eCacheSnoopingMode = PVRSRV_DEVICE_SNOOP_NONE;
	g_sDevConfig.bDevicePA0IsValid = IMG_FALSE;
	g_sDevConfig.pfnSysDevErrorNotify = SysRGXErrorNotify;

	*ppsDevConfig = &g_sDevConfig;
	PVRXnuLogf("PVRKM: RGX regs %llx+%llx irq %u, %s %llx+%llx (%llu MiB), core clock %u Hz",
	    (unsigned long long)g_sPlatform.reg_pa, (unsigned long long)g_sPlatform.reg_size, g_sPlatform.irq,
	    g_sPlatform.carve_size ? "LMA" : "UMA", (unsigned long long)g_sPlatform.carve_pa, (unsigned long long)g_sPlatform.carve_size,
	    (unsigned long long)(g_sPlatform.carve_size >> 20), g_sRGXTimingInfo.ui32CoreClockSpeed);
	return PVRSRV_OK;
}

void SysDevDeInit(PVRSRV_DEVICE_CONFIG *psDevConfig)
{
	PVR_UNREFERENCED_PARAMETER(psDevConfig);
}

typedef struct {
	PFN_LISR pfnLISR;
	void *pvData;
} XNU_LISR;

static XNU_LISR g_sLISR;

static int
XnuLISR(void *arg)
{
	XNU_LISR *l = arg;
	return l->pfnLISR(l->pvData) ? 1 : 0;
}

PVRSRV_ERROR SysInstallDeviceLISR(IMG_HANDLE hSysData, IMG_UINT32 ui32IRQ, const IMG_CHAR *pszName, PFN_LISR pfnLISR,
    void *pvData, IMG_HANDLE *phLISRData)
{
	PVR_UNREFERENCED_PARAMETER(hSysData);
	PVR_UNREFERENCED_PARAMETER(ui32IRQ);
	PVR_UNREFERENCED_PARAMETER(pszName);
	if (g_sLISR.pfnLISR != NULL) {
		return PVRSRV_ERROR_ISR_ALREADY_INSTALLED;
	}
	g_sLISR.pfnLISR = pfnLISR;
	g_sLISR.pvData = pvData;
	if (pxk_irq_install(XnuLISR, &g_sLISR) != 0) {
		g_sLISR.pfnLISR = NULL;
		return PVRSRV_ERROR_UNABLE_TO_INSTALL_ISR;
	}
	*phLISRData = &g_sLISR;
	return PVRSRV_OK;
}

PVRSRV_ERROR SysUninstallDeviceLISR(IMG_HANDLE hLISRData)
{
	PVR_UNREFERENCED_PARAMETER(hLISRData);
	pxk_irq_uninstall();
	g_sLISR.pfnLISR = NULL;
	return PVRSRV_OK;
}

PVRSRV_ERROR SysDebugInfo(PVRSRV_DEVICE_CONFIG *psDevConfig, DUMPDEBUG_PRINTF_FUNC *pfnDumpDebugPrintf,
    void *pvDumpDebugFile)
{
	IMG_UINT32 calls = 0, handled = 0;
	PVR_UNREFERENCED_PARAMETER(psDevConfig);
	pxk_irq_stats(&calls, &handled);
	PVR_DUMPDEBUG_LOG("System: GPU interrupt (SPI %u): %u handler calls, %u claimed by the LISR", g_sPlatform.irq,
	    calls, handled);
	PVR_DUMPDEBUG_LOG("System: devonn MT6855 (XNU), RGX %llx, LMA %llx+%llx",
	    (unsigned long long)g_sPlatform.reg_pa, (unsigned long long)g_sPlatform.carve_pa,
	    (unsigned long long)g_sPlatform.carve_size);
	return PVRSRV_OK;
}
