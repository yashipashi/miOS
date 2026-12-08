#import <Foundation/Foundation.h>
#import <CallKit/CallKit.h>

@interface ProviderCheck : NSObject <CXProviderDelegate>
@property BOOL ready;
@property BOOL reset;
@end

@implementation ProviderCheck
- (void)providerDidBegin:(CXProvider *)provider {
    self.ready = YES;
}
- (void)providerDidReset:(CXProvider *)provider {
    self.reset = YES;
}
@end

int main(void) {
    @autoreleasepool {
        CXProviderConfiguration *configuration = [CXProviderConfiguration new];
        configuration.supportedHandleTypes = [NSSet setWithObject:@(CXHandleTypePhoneNumber)];
        configuration.includesCallsInRecents = NO;
        CXProvider *provider = [[CXProvider alloc] initWithConfiguration:configuration];
        ProviderCheck *check = [ProviderCheck new];
        [provider setDelegate:check queue:dispatch_get_main_queue()];
        NSTimeInterval deadline = NSProcessInfo.processInfo.systemUptime + 15;
        while (!check.reset && NSProcessInfo.processInfo.systemUptime < deadline) {
            [NSRunLoop.mainRunLoop runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.1]];
        }
        BOOL sustained = check.ready && !check.reset;
        printf("CallKit begin=%d reset=%d bundle=%s\n", check.ready, check.reset,
               NSBundle.mainBundle.bundleIdentifier.UTF8String ?: "(unbundled)");
        [provider invalidate];
        return sustained ? 0 : 1;
    }
}
