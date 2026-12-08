#import <Foundation/Foundation.h>
#import <CoreFoundation/CoreFoundation.h>
#import <dlfcn.h>
#import <CoreTelephony/CTTelephonyNetworkInfo.h>
#import <CallKit/CallKit.h>
#import <AVFAudio/AVFAudio.h>
#import <sys/time.h>
#import <sys/sysctl.h>
@interface NSObject (AppLaunch)
+ (id)defaultWorkspace;
- (BOOL)openApplicationWithBundleID:(NSString *)bundle;
@end
typedef CFTypeRef (*NoticeCreate)(CFAllocatorRef,double,CFOptionFlags,SInt32 *,CFDictionaryRef);
typedef SInt32 (*NoticeWait)(CFTypeRef,double,CFOptionFlags *);
int mstat_log(const char *, unsigned);
int main(int argc,char **argv) {
    @autoreleasepool {
        if (argc < 2) return 2;
        if (!strcmp(argv[1],"time") && argc == 3) {
            struct timeval tv = {.tv_sec=atoll(argv[2])};
            if (tv.tv_sec < 1700000000 || settimeofday(&tv, NULL)) return 1;
            puts("clock synchronized with development host");
            return 0;
        }
        if (!strcmp(argv[1],"cell-log")) return mstat_log("CommCenter", 45);
        if (!strcmp(argv[1],"audio")) {
            AVAudioSession *audio=[AVAudioSession sharedInstance];
            AVAudioSessionRouteDescription *route=audio.currentRoute;
            fprintf(stderr,"current audio route has %lu inputs and %lu outputs\n",(unsigned long)route.inputs.count,(unsigned long)route.outputs.count);
            for (AVAudioSessionPortDescription *p in route.inputs) fprintf(stderr,"input %s\n", p.portType.UTF8String);
            for (AVAudioSessionPortDescription *p in route.outputs) fprintf(stderr,"output %s\n", p.portType.UTF8String);
            return 0;
        }
        if (!strcmp(argv[1],"watch-calls")) {
            CXCallObserver *observer=[CXCallObserver new];
            NSInteger prevNative=-1;
            int prevToken=-1;
            for (int i=0;i<240;i++) {
                @autoreleasepool {
                    int ready=0, token=0;
                    char state[80]={0}; size_t length=sizeof(state);
                    if (!sysctlbyname("kern.mapple_modem",state,&length,NULL,0) && sscanf(state,"%d %d",&ready,&token)==2) {
                        NSInteger native=observer.calls.count;
                        if (prevToken!=token || prevNative!=native)
                            fprintf(stderr,"call observation modem=%s, native calls=%ld\n",token?"present":"idle",(long)native);
                        prevToken=token; prevNative=native;
                    }
                    [[NSRunLoop currentRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.5]];
                }
            }
            return 0;
        }
        if (!strcmp(argv[1],"telephony")) {
            CTTelephonyNetworkInfo *info=[CTTelephonyNetworkInfo new];
            NSDictionary *radios=info.serviceCurrentRadioAccessTechnology;
            CXCallObserver *observer=[CXCallObserver new];
            fprintf(stderr,"CoreTelephony reports %lu radio services; CallKit sees %lu calls\n",
                    (unsigned long)radios.count,(unsigned long)observer.calls.count);
            return 0;
        }
        if (!strcmp(argv[1],"symbols")) {
            const void *(*cacheBase)(size_t *)=dlsym(RTLD_DEFAULT,"_dyld_get_shared_cache_range");
            size_t len=0;
            uintptr_t base=cacheBase?(uintptr_t)cacheBase(&len):0;
            if (!base) return 1;
            for (int i=2; i<argc; ++i) {
                uintptr_t off=strtoull(argv[i],NULL,16);
                Dl_info info={0};
                if (off<len && dladdr((void *)(base+off), &info)) printf("%s %s %s\n",argv[i],strrchr(info.dli_fname,'/')+1, info.dli_sname?: "?");
            }
            return 0;
        }
        if (!strcmp(argv[1],"launch-phone")) {
            void *lib=dlopen("/System/Library/PrivateFrameworks/SpringBoardServices.framework/SpringBoardServices",RTLD_LAZY);
            int (*launch)(CFStringRef,Boolean)=lib?dlsym(lib,"SBSLaunchApplicationWithIdentifier"):NULL;
            CFStringRef (*description)(int)=lib?dlsym(lib,"SBSApplicationLaunchingErrorString"):NULL;
            if (!launch) return 2;
            int code=launch(CFSTR("com.apple.mobilephone"),false);
            CFStringRef result=description?description(code):NULL;
            printf("Phone launch request %d: %s\n",code,result?[(__bridge NSString *)result UTF8String]:"");
            return !!code;
        }
        if (!strcmp(argv[1],"phone")) {
            dlopen("/System/Library/Frameworks/CoreServices.framework/CoreServices", RTLD_LAZY);
            id ws=[NSClassFromString(@"LSApplicationWorkspace") defaultWorkspace];
            BOOL opened=[ws respondsToSelector:@selector(openApplicationWithBundleID:)] && [ws openApplicationWithBundleID:@"com.apple.mobilephone"];
            printf("system launch request for Phone %s\n", opened?"accepted":"failed");
            return !opened;
        }
        if (!strcmp(argv[1],"alert")) {
            NoticeCreate create=dlsym(RTLD_DEFAULT,"CFUserNotificationCreate");
            NoticeWait wait=dlsym(RTLD_DEFAULT,"CFUserNotificationReceiveResponse");
            if (!create || !wait) return 2;
            SInt32 err=0;
            NSDictionary *fields=@{@"AlertHeader":@"Cellular display test", @"AlertMessage":@"Tap OK to confirm that the phone can display cellular alerts.", @"DefaultButtonTitle":@"OK"};
            CFTypeRef n=create(NULL,60,3,&err,(__bridge CFDictionaryRef)fields);
            fprintf(stderr,"system alert creation %d, handle %s\n",err,n?"present":"absent");
            if (!n) return 1;
            CFOptionFlags button=3;
            err=wait(n,61,&button);
            fprintf(stderr,"system alert response %d, button %lu\n",err,button&3);
            CFRelease(n);
            return err || (button&3);
        }
        return 2;
    }
}
