/*
 * pvrsrvkm on XNU: debug output (pvr_debug.h), the XNU counterpart of services/server/env/linux/pvr_debug.c.
 * Fatal/error/warning always reach the kernel log; lower levels only with the boot-arg mi_pvrkm_dbg=1
 * (g_ui32PVRXnuDebugLevel), so a default run keeps the log small.
 */
#include "img_defs.h"
#include "img_types.h"
#include "pvr_debug.h"
#include "osfunc.h"

#include "pvr_xnu.h"

_Bool g_bForce_klog;
IMG_UINT32 g_ui32PVRXnuDebugLevel = DBGPRIV_FATAL | DBGPRIV_ERROR | DBGPRIV_WARNING;

#define PVR_XNU_LINE 256

void PVRXnuSetVerbose(int on)
{
	g_ui32PVRXnuDebugLevel = on ? (DBGPRIV_FATAL | DBGPRIV_ERROR | DBGPRIV_WARNING | DBGPRIV_MESSAGE) :
	    (DBGPRIV_FATAL | DBGPRIV_ERROR | DBGPRIV_WARNING);
}

void PVRXnuLogf(const char *fmt, ...)
{
	char line[PVR_XNU_LINE];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(line, sizeof(line), fmt, ap);
	va_end(ap);
	pxk_log(line);
}

static const char *
level_name(IMG_UINT32 l)
{
	switch (l) {
	case DBGPRIV_FATAL: return "FATAL";
	case DBGPRIV_ERROR: return "ERROR";
	case DBGPRIV_WARNING: return "WARN";
	case DBGPRIV_MESSAGE: return "MSG";
	case DBGPRIV_VERBOSE: return "VERB";
	default: return "DBG";
	}
}

static const char *
base_name(const char *p)
{
	const char *b = p;
	for (; p && *p; p++) {
		if (*p == '/') {
			b = p + 1;
		}
	}
	return b;
}

void PVRSRVDebugPrintf(IMG_UINT32 ui32DebugLevel, const IMG_CHAR *pszFileName, IMG_UINT32 ui32Line,
    const IMG_CHAR *pszFormat, ...)
{
	char line[PVR_XNU_LINE];
	int n;
	va_list ap;
	if (!(ui32DebugLevel & g_ui32PVRXnuDebugLevel) && !g_bForce_klog) {
		return;
	}
	n = snprintf(line, sizeof(line), "PVRKM %s: ", level_name(ui32DebugLevel));
	va_start(ap, pszFormat);
	if (n > 0 && n < (int)sizeof(line)) {
		n += vsnprintf(line + n, sizeof(line) - (size_t)n, pszFormat, ap);
	}
	va_end(ap);
	if (n > 0 && n < (int)sizeof(line) && (ui32DebugLevel & (DBGPRIV_FATAL | DBGPRIV_ERROR))) {
		snprintf(line + n, sizeof(line) - (size_t)n, " [%s:%u]", base_name(pszFileName), ui32Line);
	}
	pxk_log(line);
}

void PVRSRVDebugPrintfDumpCCB(void)
{
}

void PVRSRVReleasePrintf(const IMG_CHAR *pszFormat, ...)
{
	char line[PVR_XNU_LINE];
	int n = snprintf(line, sizeof(line), "PVRKM: ");
	va_list ap;
	va_start(ap, pszFormat);
	vsnprintf(line + n, sizeof(line) - (size_t)n, pszFormat, ap);
	va_end(ap);
	pxk_log(line);
}
