#import <Foundation/Foundation.h>
#import <CoreTelephony/CTTelephonyNetworkInfo.h>
#import <CallKit/CallKit.h>

int main(void) {
    @autoreleasepool {
        CTTelephonyNetworkInfo *network = [CTTelephonyNetworkInfo new];
        [[NSRunLoop currentRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:3]];
        NSDictionary *radio = network.serviceCurrentRadioAccessTechnology;
        CXCallObserver *observer = [CXCallObserver new];
        printf("Native radio access entries %lu, cellular data service ID %s, CallKit calls %lu\n",
            (unsigned long)radio.count, network.dataServiceIdentifier.length ? "present" : "absent",
            (unsigned long)observer.calls.count);
    }
}
