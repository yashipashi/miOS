// ctstat: what CoreTelephony reports to apps (registration, RAT, carrier, signal, SIM).
#import <Foundation/Foundation.h>
#import <CoreTelephony/CTTelephonyNetworkInfo.h>
#import <CoreTelephony/CTCarrier.h>
#import <dlfcn.h>
int main(void)
{
    @autoreleasepool {
        void *ct = dlopen("/System/Library/Frameworks/CoreTelephony.framework/CoreTelephony", RTLD_NOW);
        CFStringRef (*reg)(void) = dlsym(ct, "CTRegistrationGetStatus");
        CFStringRef (*sim)(void) = dlsym(ct, "CTSIMSupportGetSIMStatus");
        int (*bars)(void) = dlsym(ct, "CTGetSignalStrength");
        CFStringRef (*rat)(void) = dlsym(ct, "CTRegistrationGetCurrentMaxAllowedDataRate");
        if (reg) printf("registration %s\n", [(__bridge NSString *)reg() UTF8String]);
        if (sim) printf("sim %s\n", [(__bridge NSString *)sim() UTF8String]);
        if (bars) printf("signal %d\n", bars());
        if (rat) printf("max data rate %s\n", [(__bridge NSString *)rat() UTF8String]);
        CTTelephonyNetworkInfo *info = [CTTelephonyNetworkInfo new];
        [info.serviceCurrentRadioAccessTechnology enumerateKeysAndObjectsUsingBlock:^(NSString *k, NSString *v, BOOL *stop) {
            printf("service %s rat %s\n", k.UTF8String, v.UTF8String);
        }];
        [info.serviceSubscriberCellularProviders enumerateKeysAndObjectsUsingBlock:^(NSString *k, CTCarrier *c, BOOL *stop) {
            printf("service %s carrier %s mcc %s mnc %s\n", k.UTF8String, c.carrierName.UTF8String ?: "-",
                c.mobileCountryCode.UTF8String ?: "-", c.mobileNetworkCode.UTF8String ?: "-");
        }];
        return 0;
    }
}
