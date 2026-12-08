// cclog PROCESS SECONDS [GREP]: print the unified log of one process from the
// last SECONDS (LoggingSupport's local store, as `log show` does). Filters by
// substring when GREP is given (alternatives separated by |). Lines are truncated to 300 characters.
#import <Foundation/Foundation.h>
#import <objc/message.h>
#import <dlfcn.h>
#import <stdlib.h>

int main(int argc, const char **argv)
{
    @autoreleasepool {
        if (argc < 3) { fprintf(stderr, "usage: cclog PROCESS SECONDS [GREP]\n"); return 2; }
        if (!dlopen("/System/Library/PrivateFrameworks/LoggingSupport.framework/LoggingSupport", RTLD_NOW)) {
            printf("cclog: %s\n", dlerror()); return 1;
        }
        if (!strcmp(argv[1], "live") && argc >= 4) {
            // cclog live PROCESS SECONDS [GREP]: stream new entries (memory-only info logs included).
            NSString *process = @(argv[2]);
            double seconds = atof(argv[3]);
            NSArray *greps = argc > 4 ? [@(argv[4]) componentsSeparatedByString:@"|"] : nil;
            id live = ((id (*)(id, SEL))objc_msgSend)(NSClassFromString(@"OSLogEventLiveStore"), NSSelectorFromString(@"liveLocalStore"));
            __block id stream = nil;
            __block unsigned count = 0;
            void (^prepared)(id, NSError *) = ^(id source, NSError *error) {
                if (!source) { printf("cclog: live prepare failed: %s\n", error.description.UTF8String); fflush(stdout); return; }
                stream = ((id (*)(id, SEL, id))objc_msgSend)([NSClassFromString(@"OSLogEventLiveStream") alloc],
                    NSSelectorFromString(@"initWithLiveSource:"), source);
                (void)0; // process filtered in the handler (live predicates may drop everything)
                if ([stream respondsToSelector:NSSelectorFromString(@"setFlags:")])
                    ((void (*)(id, SEL, unsigned long))objc_msgSend)(stream, NSSelectorFromString(@"setFlags:"),
                        getenv("CCLOG_FLAGS") ? strtoul(getenv("CCLOG_FLAGS"), NULL, 0) : 0);
                void (^handler)(id) = ^(id e) {
                    NSString *msg = [e valueForKey:@"composedMessage"];
                    if (!msg) return;
                    NSString *proc = nil;
                    @try { proc = [e valueForKey:@"process"]; } @catch (id x) {}
                    if (proc && ![proc isEqualToString:process]) return;
                    if (greps) {
                        BOOL hit = NO;
                        for (NSString *g in greps) if ([msg rangeOfString:g].location != NSNotFound) hit = YES;
                        if (!hit) return;
                    }
                    NSString *cat = [e valueForKey:@"category"] ?: @"";
                    msg = [msg stringByReplacingOccurrencesOfString:@"\n" withString:@" "];
                    printf("[%s] %.300s\n", cat.UTF8String, msg.UTF8String);
                    fflush(stdout);
                    count++;
                };
                if ([stream respondsToSelector:NSSelectorFromString(@"setEventHandler:")])
                    ((void (*)(id, SEL, id))objc_msgSend)(stream, NSSelectorFromString(@"setEventHandler:"), handler);
                else { printf("cclog: live stream has no event handler setter\n"); fflush(stdout); return; }
                ((void (*)(id, SEL))objc_msgSend)(stream, NSSelectorFromString(@"activate"));
                printf("cclog: live stream of %s for %.0f s\n", argv[2], seconds);
                fflush(stdout);
            };
            ((void (*)(id, SEL, id))objc_msgSend)(live, NSSelectorFromString(@"prepareWithCompletionHandler:"), prepared);
            [[NSRunLoop currentRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:seconds]];
            printf("cclog: %u live lines\n", count);
            return 0;
        }
        NSString *process = @(argv[1]);
        double seconds = atof(argv[2]);
        NSString *grep = argc > 3 ? @(argv[3]) : nil;
        Class Store = NSClassFromString(@"OSLogEventStore"), Stream = NSClassFromString(@"OSLogEventStream");
        id store = ((id (*)(id, SEL))objc_msgSend)(Store, NSSelectorFromString(@"localStore"));
        if (!store) { printf("cclog: no local store\n"); return 1; }
        dispatch_semaphore_t done = dispatch_semaphore_create(0);
        __block unsigned count = 0;
        __block id stream = nil;
        void (^prepared)(id, NSError *) = ^(id source, NSError *error) {
            if (!source) { printf("cclog: prepare failed: %s\n", error.description.UTF8String); dispatch_semaphore_signal(done); return; }
            stream = ((id (*)(id, SEL, id))objc_msgSend)([Stream alloc], NSSelectorFromString(@"initWithSource:"), source);
            NSPredicate *p = [NSPredicate predicateWithFormat:@"process == %@", process];
            ((void (*)(id, SEL, id))objc_msgSend)(stream, NSSelectorFromString(@"setFilterPredicate:"), p);
            ((void (*)(id, SEL, unsigned long))objc_msgSend)(stream, NSSelectorFromString(@"setFlags:"), 0);
            void (^handler)(id) = ^(id e) {
                NSString *msg = [e valueForKey:@"composedMessage"];
                if (!msg) return;
                if (grep) {
                    BOOL hit = NO;
                    for (NSString *g in [grep componentsSeparatedByString:@"|"]) if ([msg rangeOfString:g].location != NSNotFound) hit = YES;
                    if (!hit) return;
                }
                NSString *cat = [e valueForKey:@"category"] ?: @"";
                NSDate *date = [e valueForKey:@"date"];
                double t = fmod(date.timeIntervalSince1970, 86400.0);
                msg = [msg stringByReplacingOccurrencesOfString:@"\n" withString:@" "];
                printf("%02d:%02d:%06.3f [%s] %.300s\n", (int)(t / 3600), (int)fmod(t / 60, 60), fmod(t, 60),
                    cat.UTF8String, msg.UTF8String);
                count++;
            };
            ((void (*)(id, SEL, id))objc_msgSend)(stream, NSSelectorFromString(@"setEventHandler:"), handler);
            void (^invalidated)(id, unsigned long, id) = ^(id s, unsigned long reason, id pos) {
                dispatch_semaphore_signal(done);
            };
            ((void (*)(id, SEL, id))objc_msgSend)(stream, NSSelectorFromString(@"setInvalidationHandler:"), invalidated);
            ((void (*)(id, SEL, id))objc_msgSend)(stream, NSSelectorFromString(@"activateStreamFromDate:"),
                [NSDate dateWithTimeIntervalSinceNow:-seconds]);
        };
        ((void (*)(id, SEL, id))objc_msgSend)(store, NSSelectorFromString(@"prepareWithCompletionHandler:"), prepared);
        dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 900 * NSEC_PER_SEC));
        printf("cclog: %u lines of %s\n", count, argv[1]);
        fflush(stdout);
        return 0;
    }
}
