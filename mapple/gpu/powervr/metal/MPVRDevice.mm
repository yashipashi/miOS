// SPDX-License-Identifier: MIT
// Metal.framework's iOS device-discovery entry point. GPU access uses the same
// owner-local Vulkan dependency bundle as the qualified private frontend.
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <IOKit/IOKitLib.h>
#import <objc/runtime.h>
#include <sys/stat.h>
#include <sys/resource.h>
#include <unistd.h>
#include <fcntl.h>
#include <limits.h>
#include <errno.h>
#include "NativeBridgeMetalFrontend.h"

static io_service_t gAcceleratorPort;
static char gProblemFile[PATH_MAX];
static void recordProblem(const char *text) {
    int fd=open(gProblemFile,O_WRONLY|O_CREAT|O_TRUNC|O_CLOEXEC|O_NOFOLLOW,0600);
    if(fd<0)return;
    const size_t length=strnlen(text,16384);
    (void)write(fd,text,length);close(fd);
}
static unsigned acceleratorPort(id, SEL) { return gAcceleratorPort; }

@interface MPVRDeviceMethods : NSObject
- (id)initWithAcceleratorPort:(io_service_t)port;
@end

@implementation MPVRDeviceMethods
+ (void)load {
    // Metal validates the entry class's superclass before calling its initializer.
    // Resolve the target's private base at runtime, preserving its actual layout.
    Class base=objc_getClass("_MTLDevice");
    if(!base)return;
    Class entry=objc_allocateClassPair(base,"MPVRDevice",0);
    if(!entry)return;
    Method initializer=class_getInstanceMethod(self,@selector(initWithAcceleratorPort:));
    class_addMethod(entry,method_getName(initializer),method_getImplementation(initializer),method_getTypeEncoding(initializer));
    objc_registerClassPair(entry);
}
- (id)initWithAcceleratorPort:(io_service_t)port {
    // This implementation is installed on a dynamic _MTLDevice subclass. Dispatch
    // init through that actual superclass so its locks and caches are initialized
    // before ARC releases this temporary entry object in favor of the real device.
    if (!(self = [self init])) return nil;
    NSBundle *bundle = [NSBundle bundleForClass:[MPVRDeviceMethods class]];
    NSString *root = bundle.bundlePath;
    NSString *android = [root stringByAppendingPathComponent:@"Android"];
    NSString *frameworks = [root stringByAppendingPathComponent:@"Frameworks"];
    NSString *vendor = [android stringByAppendingPathComponent:@"vendor/lib64"];
    NSString *hal = [vendor stringByAppendingPathComponent:@"hw"];
    NSString *system = [android stringByAppendingPathComponent:@"system/lib64"];
    NSDictionary *environment = @{
        @"ACOMPAT_ROOT": android,
        @"ACOMPAT_DEVICE": @"xnu",
        @"ACOMPAT_GRALLOC_HAL": [hal stringByAppendingPathComponent:@"gralloc.rogue.so"],
        @"ACOMPAT_VULKAN_HAL": [hal stringByAppendingPathComponent:@"vulkan.mtk.so"],
        @"HYBRIS_LINKER_DIR": [frameworks stringByAppendingPathComponent:@"MappleAndroidLinker.framework"],
        @"HYBRIS_BUILD_PROP": [android stringByAppendingPathComponent:@"vendor/build.prop"],
        @"HYBRIS_LD_LIBRARY_PATH": [@[[root stringByAppendingPathComponent:@"NativeGralloc"],vendor,hal,system] componentsJoinedByString:@":"],
        @"METAL2VULKAN_FLOOR": @"vk11"
    };
    for (NSString *key in environment) if (setenv(key.UTF8String,[environment[key] fileSystemRepresentation],1)) return nil;
    // Diagnostics for a system client: while /private/var/tmp/mapple-gpu-diag exists when the process opens the device.
    if (!access("/private/var/tmp/mapple-gpu-diag",F_OK)) setenv("SHENG_DIAG","1",1);
    // Every IOSurface import and GPU fence is a descriptor here (dma-buf and sync-file pipes), which Apple's driver does not
    // spend: a compositor holding a few hundred surfaces passes launchd's soft limit of 256 and its next fence fails (errno 24).
    { struct rlimit nofile; if (!getrlimit(RLIMIT_NOFILE,&nofile) && nofile.rlim_cur<8192) {
        nofile.rlim_cur=nofile.rlim_max<8192?nofile.rlim_max:8192; setrlimit(RLIMIT_NOFILE,&nofile); } }
    char cache[PATH_MAX];
    snprintf(cache,sizeof cache,"/private/var/tmp/mapple-pvr-metal-%u",getuid());
    if (mkdir(cache,0700) && errno != EEXIST) return nil;
    // Refuse a pre-existing directory not privately owned by this user.
    int fd = open(cache,O_RDONLY|O_DIRECTORY|O_CLOEXEC|O_NOFOLLOW);
    struct stat st;
    bool privateDirectory = fd>=0 && fstat(fd,&st)==0 && st.st_uid==getuid() && !(st.st_mode&0077);
    if (fd>=0)close(fd);
    if (!privateDirectory) return nil;
    snprintf(gProblemFile,sizeof gProblemFile,"%s/last-problem.txt",cache);
    native_bridge_metal_problem_hook=recordProblem;
    uint64_t registryID=0;
    if (IORegistryEntryGetRegistryEntryID(port,&registryID)!=KERN_SUCCESS || !registryID) return nil;
    NSString *loader=[frameworks stringByAppendingPathComponent:@"MappleVulkan.framework/MappleVulkan"];
    id device=native_bridge_metal_open(loader.fileSystemRepresentation,cache,registryID,nullptr);
    if (!device) return nil;
    gAcceleratorPort=port;IOObjectRetain(port);
    class_addMethod(object_getClass(device),sel_registerName("acceleratorPort"),(IMP)acceleratorPort,"I@:");
    NSLog(@"MapplePVRMetal: opened %@, registry %llu",[device name],(unsigned long long)registryID);
    // One bounded snapshot per executable, for checking actual system clients.
    // Counts come from the same command submission/completion paths as Metal's status.
    NSString *statusPath=[NSString stringWithFormat:@"%s/status-%s.txt",cache,getprogname()];
    NSString *timingPath=[NSString stringWithFormat:@"%s/timing-%s.txt",cache,getprogname()];
    static dispatch_source_t telemetry;
    telemetry=dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER,0,0,dispatch_get_global_queue(QOS_CLASS_UTILITY,0));
    dispatch_source_set_timer(telemetry,dispatch_time(DISPATCH_TIME_NOW,NSEC_PER_SEC),5*NSEC_PER_SEC,NSEC_PER_SEC);
    dispatch_source_set_event_handler(telemetry,^{
        char status[2048]={};native_bridge_metal_status(status,sizeof status);
        NSString *text=[NSString stringWithFormat:@"pid %u %s: %s\n",getpid(),getprogname(),status];
        [text writeToFile:statusPath atomically:YES encoding:NSUTF8StringEncoding error:NULL];
        // Keep one bounded timing snapshot alongside the counts. Commit age
        // includes caller idle; the per-buffer scheduled and completed times
        // distinguish encoding, submission and completion delays.
        char timing[16384]={};native_bridge_metal_telemetry(timing,sizeof timing);
        [[NSString stringWithUTF8String:timing] writeToFile:timingPath atomically:YES
            encoding:NSUTF8StringEncoding error:NULL];
    });
    dispatch_resume(telemetry);
    return device;
}
@end
