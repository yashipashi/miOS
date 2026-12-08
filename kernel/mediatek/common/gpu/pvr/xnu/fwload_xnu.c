/*
 * pvrsrvkm on XNU: firmware images (fwload.h). Linux uses request_firmware(); here the kernel reads the file
 * from the root file system (pxk_firmware_load: /usr/share/firmware/pvr/<name>, vnode I/O once the root is
 * mounted, as ICNL9922.cpp loads its firmware). The files are the stock vendor ones: rgx.fw (META LDR image)
 * and rgx.sh (shader binaries).
 */
#include "img_defs.h"
#include "img_types.h"
#include "pvrsrv_error.h"
#include "pvr_debug.h"
#include "allocmem.h"
#include "osfunc.h"
#include "device.h"
#include "fwload.h"

#include "pvr_xnu_os.h"

struct OS_FW_IMAGE_t {
	void *data;
	size_t size;
};

PVRSRV_ERROR OSLoadFirmware(PVRSRV_DEVICE_NODE *psDeviceNode, const IMG_CHAR *pszBVNCString,
    bool (*pfnVerifyFirmware)(OS_FW_IMAGE *), OS_FW_IMAGE **ppsFWImage)
{
	OS_FW_IMAGE *img;
	int err;
	PVR_UNREFERENCED_PARAMETER(psDeviceNode);

	img = OSAllocZMem(sizeof(*img));
	if (img == NULL) {
		return PVRSRV_ERROR_OUT_OF_MEMORY;
	}
	err = pxk_firmware_load(pszBVNCString, &img->data, &img->size);
	if (err != 0 && OSStringLength(pszBVNCString) > 6 && pszBVNCString[6] == '.') {
		/* "rgx.fw.35.3p.408.101" / "rgx.sh.35.3p.408.101" -> the stock vendor names "rgx.fw" / "rgx.sh"
		 * (MediaTek's DDK asks for the plain names, RGX_FW_FILENAME / RGX_SH_FILENAME) */
		IMG_CHAR base[8];
		OSStringLCopy(base, pszBVNCString, 7);
		err = pxk_firmware_load(base, &img->data, &img->size);
	}
	if (err != 0) {
		OSFreeMem(img);
		PVR_DPF((PVR_DBG_WARNING, "%s: '%s' not loaded (%d)", __func__, pszBVNCString, err));
		return err == 2 /* ENOENT */ ? PVRSRV_ERROR_NOT_FOUND : PVRSRV_ERROR_NOT_READY;
	}
	if (pfnVerifyFirmware && !pfnVerifyFirmware(img)) {
		OSUnloadFirmware(img);
		return PVRSRV_ERROR_NOT_AUTHENTICATED;
	}
	*ppsFWImage = img;
	return PVRSRV_OK;
}

const void *OSFirmwareData(OS_FW_IMAGE *psFWImage)
{
	return psFWImage ? psFWImage->data : NULL;
}

size_t OSFirmwareSize(OS_FW_IMAGE *psFWImage)
{
	return psFWImage ? psFWImage->size : 0;
}

void OSUnloadFirmware(OS_FW_IMAGE *psFWImage)
{
	if (psFWImage) {
		pxk_free(psFWImage->data);
		OSFreeMem(psFWImage);
	}
}
