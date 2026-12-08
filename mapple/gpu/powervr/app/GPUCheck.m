#import <UIKit/UIKit.h>
#import <IOSurface/IOSurfaceRef.h>
#import "../runtime/MPVRRenderProvider.h"
#include "../vulkan-pixel-check.h"
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>

static NSString *configure(NSString *bundle) {
    NSString *android = [bundle stringByAppendingPathComponent:@"Android"];
    NSString *frameworks = [bundle stringByAppendingPathComponent:@"Frameworks"];
    NSString *vendor = [android stringByAppendingPathComponent:@"vendor/lib64"];
    NSString *halDir = [vendor stringByAppendingPathComponent:@"hw"];
    NSString *system = [android stringByAppendingPathComponent:@"system/lib64"];
    NSDictionary *env = @{
        @"ACOMPAT_DEVICE": @"xnu", @"METAL2VULKAN_FLOOR": @"vk11", @"ACOMPAT_ROOT": android,
        @"ACOMPAT_VULKAN_HAL": [halDir stringByAppendingPathComponent:@"vulkan.mtk.so"],
        @"HYBRIS_LINKER_DIR": [frameworks stringByAppendingPathComponent:@"MappleAndroidLinker.framework"],
        @"HYBRIS_BUILD_PROP": [android stringByAppendingPathComponent:@"vendor/build.prop"],
        @"HYBRIS_LD_LIBRARY_PATH": [@[vendor, halDir, system] componentsJoinedByString:@":"]
    };
    for (NSString *key in env) {
        if (setenv(key.UTF8String, [env[key] fileSystemRepresentation], 1)) return @"Could not configure the graphics libraries.";
    }
    if (unsetenv("HYBRIS_LD_PRELOAD") || unsetenv("METAL2VULKAN_FLOOR_ALLOW_PENDING") ||
        unsetenv("METAL2VULKAN_FLOOR_CAPS")) return @"Could not configure the graphics environment.";
    const char *nodes[] = {"/dev/dri/renderD128", "/dev/pvr_sync"};
    for (size_t i = 0; i < sizeof(nodes)/sizeof(nodes[0]); ++i) {
        int fd = open(nodes[i], O_RDWR | O_CLOEXEC);
        if (fd < 0) return [NSString stringWithFormat:@"Opening %s as user %u failed (%s).", nodes[i], geteuid(), strerror(errno)];
        close(fd);
    }
    return nil;
}

static NSString *check(NSString *bundle, NSData **pixels) {
    NSString *failure = configure(bundle);
    if (failure) return failure;
    NSURL *base = [NSURL fileURLWithPath:bundle isDirectory:YES];
    NSURL *driver = [base URLByAppendingPathComponent:@"Frameworks/MappleVulkan.framework/MappleVulkan"];
    NSMutableData *readback = [NSMutableData dataWithLength:MPVR_PIXEL_WIDTH * MPVR_PIXEL_HEIGHT * 4];
    if (mpvr_verify_triangle(driver.fileSystemRepresentation, 0x1010, readback.mutableBytes, readback.length))
        return @"The PowerVR triangle did not pass pixel verification.";
    *pixels = readback;
    NSBundle *rendererBundle = [NSBundle bundleWithURL:[base URLByAppendingPathComponent:@"Frameworks/MapplePVRRenderer.framework"]];
    NSError *error = nil;
    if (![rendererBundle loadAndReturnError:&error]) return error.localizedDescription ?: @"Could not load the rendering framework.";
    Class factory = rendererBundle.principalClass;
    if (![factory instancesRespondToSelector:@selector(initWithDriverURL:physicalDeviceIndex:)])
        return @"The app's rendering framework is incompatible.";
    id<MPVRRenderProvider> renderer = [[factory alloc] initWithDriverURL:driver physicalDeviceIndex:0];
    NSData *library = [NSData dataWithContentsOfURL:[base URLByAppendingPathComponent:@"word-check.metallib"]];
    id<MPVRComputePipeline> pipeline = [renderer newComputePipelineWithLibrary:library function:@"update_words"];
    uint32_t words[257], expected[257];
    for (unsigned i = 0; i < 257; ++i) words[i] = expected[i] = UINT32_C(0x7fffffff) ^ (i * 13);
    for (unsigned dispatch = 0; dispatch < 2; ++dispatch) {
        for (unsigned i = 0; i < 257; ++i) expected[i] = expected[i] * 5U ^ (i + 17U);
        if (![pipeline dispatchWords:words count:257] || memcmp(words, expected, sizeof words))
            return @"The Metal compute shader did not pass both comparisons.";
    }
    return nil;
}

@interface GPUView : UIViewController
@end
@implementation GPUView
- (void)viewDidLoad {
    [super viewDidLoad];
    self.view.backgroundColor = UIColor.systemBackgroundColor;
    UILabel *title = [UILabel new];
    title.text = @"PowerVR";
    title.font = [UIFont preferredFontForTextStyle:UIFontTextStyleLargeTitle];
    UILabel *status = [UILabel new];
    status.numberOfLines = 0;
    status.font = [UIFont preferredFontForTextStyle:UIFontTextStyleBody];
    status.text = @"Rendering the test pattern…";
    UIImageView *preview = [UIImageView new];
    preview.contentMode = UIViewContentModeScaleAspectFit;
    preview.layer.magnificationFilter = kCAFilterNearest;
    preview.isAccessibilityElement = YES;
    preview.accessibilityLabel = @"GPU-rendered pixel pattern";
    UIStackView *stack = [[UIStackView alloc] initWithArrangedSubviews:@[title, preview, status]];
    stack.axis = UILayoutConstraintAxisVertical;
    stack.spacing = 20;
    stack.translatesAutoresizingMaskIntoConstraints = NO;
    [self.view addSubview:stack];
    UILayoutGuide *safe = self.view.safeAreaLayoutGuide;
    [NSLayoutConstraint activateConstraints:@[
        [stack.leadingAnchor constraintEqualToAnchor:safe.leadingAnchor constant:24],
        [stack.trailingAnchor constraintEqualToAnchor:safe.trailingAnchor constant:-24],
        [stack.centerYAnchor constraintEqualToAnchor:safe.centerYAnchor],
        [preview.heightAnchor constraintEqualToAnchor:preview.widthAnchor multiplier:0.5]
    ]];
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
        NSData *bytes = nil;
        NSString *failure = check(NSBundle.mainBundle.bundlePath, &bytes);
        UIImage *image = nil;
        if (bytes) {
            CGDataProviderRef data = CGDataProviderCreateWithCFData((__bridge CFDataRef)bytes);
            CGColorSpaceRef colors = CGColorSpaceCreateDeviceRGB();
            CGImageRef result = CGImageCreate(MPVR_PIXEL_WIDTH, MPVR_PIXEL_HEIGHT, 8, 32, MPVR_PIXEL_WIDTH * 4,
                colors, kCGBitmapByteOrder32Big | kCGImageAlphaLast, data, NULL, false, kCGRenderingIntentDefault);
            if (result) { image = [UIImage imageWithCGImage:result]; CGImageRelease(result); }
            CGColorSpaceRelease(colors);
            CGDataProviderRelease(data);
        }
        dispatch_async(dispatch_get_main_queue(), ^{
            preview.image = image;
            status.text = failure ?: @"All 2,048 pixels matched. Both 257-word compute dispatches passed.";
        });
    });
}
@end

@interface GPUApp : UIResponder <UIApplicationDelegate>
@property(nonatomic, strong) UIWindow *window;
@end
@implementation GPUApp
- (BOOL)application:(UIApplication *)application didFinishLaunchingWithOptions:(NSDictionary *)options {
    self.window = [[UIWindow alloc] initWithFrame:UIScreen.mainScreen.bounds];
    self.window.rootViewController = [GPUView new];
    [self.window makeKeyAndVisible];
    return YES;
}
@end

int main(int argc, char **argv) {
    @autoreleasepool {
        if (argc == 2 && !strcmp(argv[1], "--check")) {
            NSData *pixels = nil;
            NSString *bundle = [[NSString stringWithUTF8String:argv[0]] stringByDeletingLastPathComponent];
            NSString *failure = check(bundle, &pixels);
            printf("GPU Check user %u: %s\n", geteuid(), failure.UTF8String ?: "2048 pixels and both 257-word dispatches verified");
            return failure != nil;
        }
        return UIApplicationMain(argc, argv, nil, NSStringFromClass(GPUApp.class));
    }
}
