// Read CoreTelephony's data policy without printing subscription identifiers.
// Build with Foundation and CoreTelephony, then sign with data-status-entitlements.plist.
#import <objc/runtime.h>
#import <objc/message.h>
#import <Foundation/Foundation.h>
#import <CoreTelephony/CTTelephonyNetworkInfo.h>

@interface NSObject (CellularStatusProbe)
- (id)initWithQueue:(dispatch_queue_t)queue;
- (id)getSubscriptionInfoWithError:(NSError **)error;
- (id)getDataStatus:(id)context error:(NSError **)error;
@end

int main(void) { @autoreleasepool {
    Class cls = NSClassFromString(@"CoreTelephonyClient");
    id client = [[cls alloc] initWithQueue:dispatch_get_main_queue()];
    if (![client respondsToSelector:@selector(getSubscriptionInfoWithError:)] ||
        ![client respondsToSelector:@selector(getDataStatus:error:)]) {
        puts("Data status API unavailable");
        return 2;
    }
    NSError *error = nil;
    id info = [client getSubscriptionInfoWithError:&error];
    if (error || !info) {
        printf("Subscription query error %s/%ld\n", error.domain.UTF8String ?: "none", (long)error.code);
        return 1;
    }
    NSArray *contexts = [info valueForKey:@"subscriptions"];
    printf("Subscription contexts %lu\n", (unsigned long)contexts.count);
    for (id context in contexts) {
        // These are public carrier/country codes, never IMSI or ICCID.
        for (NSString *method in @[@"copyMobileSubscriberCountryCode:error:",
                                  @"copyMobileSubscriberNetworkCode:error:",
                                  @"copyMobileSubscriberIsoCountryCode:error:",
                                  @"copyMobileCountryCode:error:",
                                  @"copyMobileNetworkCode:error:"]) {
            SEL selector = NSSelectorFromString(method);
            if (![client respondsToSelector:selector]) continue;
            error = nil;
            id value = ((id (*)(id, SEL, id, NSError **))objc_msgSend)(client, selector, context, &error);
            if ([value isKindOfClass:NSString.class] && [value length] <= 3)
                printf("%s %s\n", method.UTF8String, [value UTF8String]);
            else
                printf("%s %s (%ld)\n", method.UTF8String, value ? "present" : "absent", (long)error.code);
        }
        error = nil;
        id status = [client getDataStatus:context error:&error];
        if (error || !status) {
            printf("Data query error %s/%ld\n", error.domain.UTF8String ?: "none", (long)error.code);
            continue;
        }
        for (NSString *key in @[@"dataMode", @"radioTechnology", @"dataBearerTechnology",
                               @"indicator", @"indicatorOverride", @"attached", @"roamAllowed",
                               @"cellularDataPossible", @"inHomeCountry", @"activeContexts",
                               @"totalActiveContexts"]) {
            @try {
                id value = [status valueForKey:key];
                if ([value isKindOfClass:NSNumber.class])
                    printf("%s=%s\n", key.UTF8String, [value stringValue].UTF8String);
                else
                    printf("%s class=%s\n", key.UTF8String, value ? class_getName([value class]) : "nil");
            } @catch (id exception) {
                printf("%s unavailable\n", key.UTF8String);
            }
        }
    }
    return contexts.count ? 0 : 1;
}}
