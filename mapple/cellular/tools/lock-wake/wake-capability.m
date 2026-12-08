#import <Foundation/Foundation.h>
#include <dlfcn.h>
int main(void) { @autoreleasepool {
    void *library = dlopen("/usr/lib/libMobileGestalt.dylib", RTLD_LAZY);
    CFTypeRef (*readValue)(CFStringRef) = library ? dlsym(library, "MGCopyAnswer") : NULL;
    if (!readValue) return 1;
    /* The hardware capability queried by SBTapToWakeController on this build. */
    CFTypeRef value = readValue(CFSTR("yZf3GTRMGTuwSV/lD7Cagw"));
    if (value && CFGetTypeID(value) == CFBooleanGetTypeID())
        printf("System tap-to-wake hardware capability = %d\n", CFBooleanGetValue(value));
    else puts("System tap-to-wake hardware capability unavailable");
    if (value) CFRelease(value);
    return 0;
} }
