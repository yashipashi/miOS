#import <UIKit/UIKit.h>
#import <CallKit/CallKit.h>

@interface CheckApp : UIResponder <UIApplicationDelegate, CXProviderDelegate>
@property(strong) UIWindow *window;
@property(strong) CXProvider *provider;
@property(strong) UILabel *status;
@end

@implementation CheckApp
- (BOOL)application:(UIApplication *)application didFinishLaunchingWithOptions:(NSDictionary *)options {
    self.window = [[UIWindow alloc] initWithFrame:UIScreen.mainScreen.bounds];
    UIViewController *screen = [UIViewController new];
    screen.view.backgroundColor = UIColor.systemBackgroundColor;
    self.status = [[UILabel alloc] initWithFrame:screen.view.bounds];
    self.status.autoresizingMask = UIViewAutoresizingFlexibleHeight | UIViewAutoresizingFlexibleWidth;
    self.status.textAlignment = NSTextAlignmentCenter;
    self.status.text = @"Checking the call provider…";
    [screen.view addSubview:self.status];
    self.window.rootViewController = screen;
    [self.window makeKeyAndVisible];
    CXProviderConfiguration *config = [CXProviderConfiguration new];
    config.supportedHandleTypes = [NSSet setWithObject:@(CXHandleTypePhoneNumber)];
    config.includesCallsInRecents = NO;
    self.provider = [[CXProvider alloc] initWithConfiguration:config];
    [self.provider setDelegate:self queue:dispatch_get_main_queue()];
    NSLog(@"MappleCallCheck launched");
    return YES;
}
- (void)providerDidBegin:(CXProvider *)provider {
    self.status.text = @"Call provider started";
    NSLog(@"MappleCallCheck provider began");
}
- (void)providerDidReset:(CXProvider *)provider {
    self.status.text = @"Call provider reset";
    NSLog(@"MappleCallCheck provider reset");
}
@end

int main(int argc, char **argv) {
    @autoreleasepool {
        return UIApplicationMain(argc, argv, nil, NSStringFromClass(CheckApp.class));
    }
}
