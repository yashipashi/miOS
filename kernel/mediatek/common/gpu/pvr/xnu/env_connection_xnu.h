/* pvrsrvkm on XNU: OS part of a services connection (Linux: env_connection.h). */
#ifndef ENV_CONNECTION_XNU_H
#define ENV_CONNECTION_XNU_H

#include "img_types.h"
#include "device.h"

struct pvr_xnu_file;

typedef struct _ENV_CONNECTION_PRIVATE_DATA_ {
	struct pvr_xnu_file *psFile;
	PVRSRV_DEVICE_NODE *psDevNode;
} ENV_CONNECTION_PRIVATE_DATA;

typedef struct _ENV_CONNECTION_DATA_ {
	IMG_PID owner;
	struct pvr_xnu_file *psFile;
	PVRSRV_DEVICE_NODE *psDevNode;
} ENV_CONNECTION_DATA;

#endif
