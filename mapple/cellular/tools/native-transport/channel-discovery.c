#include <CoreFoundation/CoreFoundation.h>
#include <mach/mach.h>
#include <stdio.h>
extern CFMutableDictionaryRef IOServiceMatching(const char *);
extern mach_port_t IOServiceGetMatchingService(mach_port_t, CFDictionaryRef);
extern kern_return_t IOObjectRelease(mach_port_t);
extern CFTypeRef IORegistryEntryCreateCFProperty(mach_port_t, CFStringRef, CFAllocatorRef, uint32_t);
int main(void) {
    int found=0;
    const CFStringRef names[]={CFSTR("qmux1"),CFSTR("qmux2"),CFSTR("unimplemented")};
    for(int i=0;i<3;i++) {
        CFMutableDictionaryRef match=IOServiceMatching("AppleBasebandPCIInterface");
        CFDictionarySetValue(match,CFSTR("ABPInterfaceProtocol"),names[i]);
        mach_port_t svc=IOServiceGetMatchingService(0,match);
        CFTypeRef value=svc ? IORegistryEntryCreateCFProperty(svc,CFSTR("ABPInterfaceProtocol"),NULL,0) : NULL;
        int correct=value && CFEqual(value,names[i]);
        printf("Native transport lookup %s: %s\n",i==0?"qmux1":i==1?"qmux2":"unimplemented channel",correct?"matched":"absent");
        found+=(i<2 ? correct : !svc);
        if(value) CFRelease(value);
        if(svc) IOObjectRelease(svc);
    }
    return found==3 ? 0 : 1;
}
