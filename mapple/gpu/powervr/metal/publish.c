// SPDX-License-Identifier: GPL-3.0-or-later
#include <fcntl.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <stdio.h>
#include "../../../../kernel/mediatek/common/gpu/pvr/xnu/pvr_xnu_uapi.h"
int main(void) {
    int fd=open("/dev/dri/renderD128",O_RDWR|O_CLOEXEC);
    if(fd<0) {perror("PowerVR render node");return 1;}
    int result=ioctl(fd,MAPPLE_PVR_METAL_PUBLISH);
    if(result)perror("Publish Metal device");
    close(fd);
    return result ? 1 : 0;
}
