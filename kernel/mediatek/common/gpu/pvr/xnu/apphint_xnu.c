/*
 * pvrsrvkm on XNU: AppHints (km_apphint.h interface). The Linux env exposes them as module parameters and
 * debugfs files; here they are the build defaults of config_kernel_xnu.h (the stock MediaTek values), settable
 * from kernel code (pvr_apphint_set_*) and, for UINT32/BOOL hints, from the boot-arg "mi_pvrkm_ah=<Name>:<value>".
 */
#include "img_defs.h"
#include "img_types.h"
#include "pvrsrv_error.h"
#include "pvr_debug.h"
#include "osfunc.h"
#include "km_apphint.h"
#include "km_apphint_defs.h"
#include "rgx_fwif_km.h"
#include "rgxfwutils.h"
#include "htbuffer_types.h"
#include "pvrsrv_apphint.h"
#include "rgx_options.h"
#include "pvrversion.h"

#include "pvr_xnu_os.h"
#include "pvr_xnu.h"

union xnu_apphint_value {
	IMG_UINT64 UINT64;
	IMG_UINT32 UINT32;
	IMG_BOOL BOOL;
	const IMG_CHAR *STRING;
};

struct xnu_apphint {
	const char *name;
	APPHINT_DATA_TYPE type;
	union xnu_apphint_value v;
};

#define UINT32Bitfield UINT32
#define UINT32List UINT32
static struct xnu_apphint g_apphints[APPHINT_ID_MAX] = {
#define X(a, b, c, d, e) [APPHINT_ID_ ## a] = { #a, APPHINT_DATA_TYPE_ ## b, { .b = d } },
	APPHINT_LIST_ALL
#undef X
};
#undef UINT32Bitfield
#undef UINT32List

int pvr_apphint_init(void)
{
	return 0;
}
void pvr_apphint_deinit(void)
{
}
int pvr_apphint_device_register(PVRSRV_DEVICE_NODE *device)
{
	PVR_UNREFERENCED_PARAMETER(device);
	return 0;
}
void pvr_apphint_device_unregister(PVRSRV_DEVICE_NODE *device)
{
	PVR_UNREFERENCED_PARAMETER(device);
}
void pvr_apphint_dump_state(void)
{
}

int pvr_apphint_get_uint64(APPHINT_ID ue, IMG_UINT64 *pVal)
{
	if (ue >= APPHINT_ID_MAX) {
		return -1;
	}
	*pVal = g_apphints[ue].v.UINT64;
	return 0;
}
int pvr_apphint_get_uint32(APPHINT_ID ue, IMG_UINT32 *pVal)
{
	if (ue >= APPHINT_ID_MAX) {
		return -1;
	}
	*pVal = g_apphints[ue].v.UINT32;
	return 0;
}
int pvr_apphint_get_bool(APPHINT_ID ue, IMG_BOOL *pVal)
{
	if (ue >= APPHINT_ID_MAX) {
		return -1;
	}
	*pVal = g_apphints[ue].v.BOOL;
	return 0;
}
int pvr_apphint_get_string(APPHINT_ID ue, IMG_CHAR *pBuffer, size_t size)
{
	if (ue >= APPHINT_ID_MAX || g_apphints[ue].v.STRING == NULL) {
		return -1;
	}
	return OSStringLCopy(pBuffer, g_apphints[ue].v.STRING, size) < size ? 0 : -1;
}
int pvr_apphint_set_uint64(APPHINT_ID ue, IMG_UINT64 Val)
{
	if (ue >= APPHINT_ID_MAX || g_apphints[ue].type != APPHINT_DATA_TYPE_UINT64) {
		return -1;
	}
	g_apphints[ue].v.UINT64 = Val;
	return 0;
}
int pvr_apphint_set_uint32(APPHINT_ID ue, IMG_UINT32 Val)
{
	if (ue >= APPHINT_ID_MAX || (g_apphints[ue].type != APPHINT_DATA_TYPE_UINT32 &&
	    g_apphints[ue].type != APPHINT_DATA_TYPE_UINT32Bitfield && g_apphints[ue].type != APPHINT_DATA_TYPE_UINT32List)) {
		return -1;
	}
	g_apphints[ue].v.UINT32 = Val;
	return 0;
}
int pvr_apphint_set_bool(APPHINT_ID ue, IMG_BOOL Val)
{
	if (ue >= APPHINT_ID_MAX || g_apphints[ue].type != APPHINT_DATA_TYPE_BOOL) {
		return -1;
	}
	g_apphints[ue].v.BOOL = Val;
	return 0;
}
int pvr_apphint_set_string(APPHINT_ID ue, IMG_CHAR *pBuffer, size_t size)
{
	PVR_UNREFERENCED_PARAMETER(ue);
	PVR_UNREFERENCED_PARAMETER(pBuffer);
	PVR_UNREFERENCED_PARAMETER(size);
	return -1;
}

/* Runtime query/set handlers are for the debugfs interface, which this port does not have. */
void pvr_apphint_register_handlers_uint64(APPHINT_ID id,
    PVRSRV_ERROR (*query)(const PVRSRV_DEVICE_NODE *device, const void *private_data, IMG_UINT64 *value),
    PVRSRV_ERROR (*set)(const PVRSRV_DEVICE_NODE *device, const void *private_data, IMG_UINT64 value),
    const PVRSRV_DEVICE_NODE *device, const void *private_data)
{
}
void pvr_apphint_register_handlers_uint32(APPHINT_ID id,
    PVRSRV_ERROR (*query)(const PVRSRV_DEVICE_NODE *device, const void *private_data, IMG_UINT32 *value),
    PVRSRV_ERROR (*set)(const PVRSRV_DEVICE_NODE *device, const void *private_data, IMG_UINT32 value),
    const PVRSRV_DEVICE_NODE *device, const void *private_data)
{
}
void pvr_apphint_register_handlers_bool(APPHINT_ID id,
    PVRSRV_ERROR (*query)(const PVRSRV_DEVICE_NODE *device, const void *private_data, IMG_BOOL *value),
    PVRSRV_ERROR (*set)(const PVRSRV_DEVICE_NODE *device, const void *private_data, IMG_BOOL value),
    const PVRSRV_DEVICE_NODE *device, const void *private_data)
{
}
void pvr_apphint_register_handlers_string(APPHINT_ID id,
    PVRSRV_ERROR (*query)(const PVRSRV_DEVICE_NODE *device, const void *private_data, IMG_CHAR **value),
    PVRSRV_ERROR (*set)(const PVRSRV_DEVICE_NODE *device, const void *private_data, IMG_CHAR *value),
    const PVRSRV_DEVICE_NODE *device, const void *private_data)
{
}

/* "Name:value" (decimal or 0x hex) for a UINT32/UINT32Bitfield/BOOL hint; returns 0 if applied. */
int PVRXnuAppHintParse(const char *s)
{
	for (int i = 0; i < APPHINT_ID_MAX; i++) {
		const char *n = g_apphints[i].name;
		size_t l;
		IMG_UINT32 v;
		if (n == NULL) {
			continue;
		}
		l = OSStringLength(n);
		if (OSStringNCompare(s, n, l) != 0 || s[l] != ':') {
			continue;
		}
		if (OSVSScanf(s + l + 1, (s[l + 1] == '0' && s[l + 2] == 'x') ? "%x" : "%u", &v) != 1) {
			return -1;
		}
		if (g_apphints[i].type == APPHINT_DATA_TYPE_BOOL) {
			g_apphints[i].v.BOOL = v ? IMG_TRUE : IMG_FALSE;
			return 0;
		}
		return pvr_apphint_set_uint32((APPHINT_ID)i, v);
	}
	return -1;
}
