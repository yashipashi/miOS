#include <CoreFoundation/CoreFoundation.h>
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <unistd.h>

int main(void) {
    void *io=dlopen("/System/Library/Frameworks/IOKit.framework/IOKit",RTLD_LAZY);
    if (!io) return 1;
    uint32_t (*active)(CFStringRef,int,uint32_t *)=dlsym(io,"IOPMAssertionDeclareUserActivity");
    uint32_t (*hold)(CFStringRef,uint32_t,CFStringRef,uint32_t *)=dlsym(io,"IOPMAssertionCreateWithName");
    uint32_t (*release)(uint32_t)=dlsym(io,"IOPMAssertionRelease");
    uint32_t user=0,idle=0;
    if (!active || !hold || !release) return 2;
    uint32_t result=active(CFSTR("On-device Safari verification"),0,&user);
    uint32_t held=hold(CFSTR("PreventUserIdleDisplaySleep"),255,CFSTR("On-device Safari verification"),&idle);
    fprintf(stderr,"display user activity %x, keep-awake %x\n",result,held);
    sleep(75);
    if (!held) release(idle);
    if (!result) release(user);
    return !!result;
}
