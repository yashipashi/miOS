/*
 * pvrsrvkm on XNU: per-connection OS data (osconnection_server.h), as services/server/env/linux/
 * osconnection_server.c without ION. A connection is one open file of /dev/dri/renderD128.
 */
#include "img_defs.h"
#include "img_types.h"
#include "pvrsrv_error.h"
#include "pvr_debug.h"
#include "allocmem.h"
#include "osfunc.h"
#include "connection_server.h"
#include "osconnection_server.h"

#include "env_connection_xnu.h"

PVRSRV_ERROR OSConnectionPrivateDataInit(IMG_HANDLE *phOsPrivateData, void *pvOSData)
{
	ENV_CONNECTION_PRIVATE_DATA *psPrivData = pvOSData;
	ENV_CONNECTION_DATA *psEnv = OSAllocZMem(sizeof(*psEnv));
	if (psEnv == NULL) {
		return PVRSRV_ERROR_OUT_OF_MEMORY;
	}
	psEnv->owner = OSGetCurrentClientProcessIDKM();
	psEnv->psFile = psPrivData->psFile;
	psEnv->psDevNode = psPrivData->psDevNode;
	*phOsPrivateData = psEnv;
	return PVRSRV_OK;
}

PVRSRV_ERROR OSConnectionPrivateDataDeInit(IMG_HANDLE hOsPrivateData)
{
	if (hOsPrivateData) {
		OSFreeMem(hOsPrivateData);
	}
	return PVRSRV_OK;
}

PVRSRV_ERROR OSConnectionSetHandleOptions(PVRSRV_HANDLE_BASE *psHandleBase)
{
	PVR_UNREFERENCED_PARAMETER(psHandleBase);
	return PVRSRV_OK;
}

PVRSRV_DEVICE_NODE *OSGetDevNode(CONNECTION_DATA *psConnection)
{
	ENV_CONNECTION_DATA *psEnv = PVRSRVConnectionPrivateData(psConnection);
	return psEnv ? psEnv->psDevNode : NULL;
}
