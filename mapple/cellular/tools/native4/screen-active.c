/* Request display activity through the system power manager during a USB capture. */
#include <CoreFoundation/CoreFoundation.h>
#include <stdint.h>
#include <stdio.h>
#include <unistd.h>
extern int IOPMAssertionDeclareUserActivity(CFStringRef, int, uint32_t *);
extern int IOPMAssertionRelease(uint32_t);
int main(void) {
    uint32_t assertion = 0;
    int status = IOPMAssertionDeclareUserActivity(CFSTR("USB screen capture"), 0, &assertion);
    fprintf(stderr, "Display activity request returned 0x%x\n", status);
    if (status) return 1;
    sleep(30);
    IOPMAssertionRelease(assertion);
    return 0;
}
