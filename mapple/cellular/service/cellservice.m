#import <Foundation/Foundation.h>
#import <CoreFoundation/CoreFoundation.h>
#import <SystemConfiguration/SystemConfiguration.h>
#import <arpa/inet.h>
#import <dlfcn.h>
#import <sys/sysctl.h>

static NSString *modem(NSString *command) {
    char reply[1024] = {0};
    size_t length = sizeof(reply);
    const char *cmd = command.UTF8String;
    if (sysctlbyname("kern.mapple_modem", reply, &length, (void *)cmd, cmd ? strlen(cmd) : 0)) return nil;
    return [NSString stringWithUTF8String:reply];
}

static BOOL accepted(NSString *response) {
    return [response containsString:@"\r\nOK\r\n"];
}

static NSString *match(NSString *s, NSString *pattern) {
    if (!s) return nil;
    NSRegularExpression *regex = [NSRegularExpression regularExpressionWithPattern:pattern options:0 error:nil];
    NSTextCheckingResult *m = [regex firstMatchInString:s options:0 range:NSMakeRange(0,s.length)];
    return m ? [s substringWithRange:[m rangeAtIndex:1]] : nil;
}

/* Carrier Bundles/iPhone/<MCCMNC> is the system's carrier-bundle alias.
 * Only use the serving network's bundle on the home network. */
static NSString *bundleInternetAPN(NSString *networkCode) {
    if (!match(networkCode, @"^([0-9]{5,6})$")) return nil;
    NSString *path=[@"/System/Library/Carrier Bundles/iPhone" stringByAppendingPathComponent:networkCode];
    char model[64]={0};
    size_t length=sizeof(model);
    NSMutableArray *files=[NSMutableArray array];
    if (!sysctlbyname("hw.model",model,&length,NULL,0) && length && length<=sizeof(model) && !model[length-1]) {
        NSString *board=@(model);
        if ([board hasSuffix:@"AP"]) board=[board substringToIndex:board.length-2];
        for (NSString *name in [NSFileManager.defaultManager contentsOfDirectoryAtPath:path error:nil]) {
            if (![name hasPrefix:@"overrides_"] || ![name.pathExtension isEqualToString:@"plist"]) continue;
            NSArray *boards=[name.stringByDeletingPathExtension componentsSeparatedByString:@"_"];
            if ([boards containsObject:board]) [files addObject:name];
        }
    }
    [files addObject:@"carrier.plist"];
    for (NSString *name in files) {
        NSDictionary *carrier=[NSDictionary dictionaryWithContentsOfFile:[path stringByAppendingPathComponent:name]];
        for (id row in carrier[@"apns"]) {
            if (![row isKindOfClass:NSDictionary.class] || !([row[@"type-mask"] unsignedLongLongValue] & 1)) continue;
            NSString *apn=row[@"apn"];
            if ([apn isKindOfClass:NSString.class] && match(apn,@"^([A-Za-z0-9.-]{1,100})$")) return apn;
        }
    }
    return nil;
}

static NSArray *dnsServers(NSString *response) {
    NSMutableArray *servers = [NSMutableArray array];
    for (NSString *line in [response componentsSeparatedByCharactersInSet:NSCharacterSet.newlineCharacterSet]) {
        if (![line hasPrefix:@"+CGCONTRDP:"]) continue;
        NSArray *fields = [line componentsSeparatedByString:@","];
        for (NSUInteger i=5; i<MIN(fields.count,7); i++) {
            NSString *ip = [fields[i] stringByTrimmingCharactersInSet:[NSCharacterSet characterSetWithCharactersInString:@" \""]];
            struct in_addr addr;
            if (inet_pton(AF_INET, ip.UTF8String, &addr) == 1 && addr.s_addr && ![servers containsObject:ip]) [servers addObject:ip];
        }
    }
    return servers;
}

/* Publish only the state of this WWAN service to configd. The primary service
 * and resolver selection remain under normal system network policy. */
static BOOL publish(NSString *ip, NSArray *dns) {
    typedef const void *Store;
    typedef Store (*Open)(CFAllocatorRef,CFStringRef,void *,void *);
    typedef Boolean (*Update)(Store,CFDictionaryRef,CFArrayRef,CFArrayRef);
    static Store store;
    static Update update;
    if (!store) {
        void *lib = dlopen("/System/Library/Frameworks/SystemConfiguration.framework/SystemConfiguration",RTLD_LAZY);
        Open openStore = lib ? dlsym(lib,"SCDynamicStoreCreate") : NULL;
        update = lib ? dlsym(lib,"SCDynamicStoreSetMultiple") : NULL;
        if (!openStore || !update || !(store=openStore(NULL,CFSTR("Mapple Cellular"),NULL,NULL))) return NO;
    }
    NSString *base=@"State:/Network/Service/10B20A24-8F83-4240-A049-79CE45DDCD48/";
    NSString *v4=[base stringByAppendingString:@"IPv4"], *ns=[base stringByAppendingString:@"DNS"];
    if (!ip) return update(store,NULL,(__bridge CFArrayRef)@[v4,ns],NULL);
    NSDictionary *config=@{v4:@{@"Addresses":@[ip],@"SubnetMasks":@[@"255.255.255.255"],@"Router":ip,@"InterfaceName":@"pdp_ip0"},
                           ns:@{@"ServerAddresses":dns,@"InterfaceName":@"pdp_ip0"}};
    return update(store,(__bridge CFDictionaryRef)config,NULL,NULL);
}

static void networkTick(void) {
    static BOOL started, powered, subscribed, provisioned, callEvents;
    static unsigned failures;
    static NSTimeInterval retryAfter, nextCallSetup;
    static NSString *profile, *published;
    int ready=0, token=0, interface=-1;
    char host[16]={0};
    NSString *state=modem(nil);
    if (!state || sscanf(state.UTF8String,"%d %d %d %15s",&ready,&token,&interface,host)<2) return;
    if (!ready) {
        if (published) { publish(nil,nil); published=nil; }
        if (!started) started=modem(@"start") != nil;
        powered=NO;
        profile=nil;
        subscribed=provisioned=NO;
        callEvents=NO;
        nextCallSetup=0;
        failures=0; retryAfter=0;
        return;
    }
    started=YES;
    if (!powered) { powered=accepted(modem(@"power")); return; }
    NSTimeInterval uptime=NSProcessInfo.processInfo.systemUptime;
    if (!callEvents && uptime >= nextCallSetup) {
        /* The factory radio service enables all ECPI progress indications.
         * Reconcile calls that started before the subscription. */
        callEvents=accepted(modem(@"call-events"));
        if (callEvents) modem(@"call-inventory");
        nextCallSetup=uptime+30;
    }
    if (token) {
        modem(@"call-inventory");
        return;
    }
    if (!subscribed) { subscribed=accepted(modem(@"events")); if (!subscribed) return; }
    if (!profile) {
        NSString *contexts=modem(@"profile");
        for (NSString *cid in @[@"0", @"1"]) {
            NSString *pattern=[NSString stringWithFormat:@"(?m)^\\+CGDCONT:\\s*%@,\"[^\"]+\",\"([A-Za-z0-9.-]+)\"",cid];
            profile=match(contexts,pattern);
            if (profile) break;
        }
    }
    if (interface < 0) {
        if (published) { publish(nil,nil); published=nil; }
        NSTimeInterval now=NSProcessInfo.processInfo.systemUptime;
        if (now < retryAfter) return;
        NSString *registration=match(modem(@"registered"),@"\\+CEREG:\\s*\\d+,([15])(?:,|\\s)");
        if (!registration) registration=match(modem(@"ps-registered"),@"\\+CGREG:\\s*\\d+,([15])(?:,|\\s)");
        if (!registration) registration=match(modem(@"packet-registered"),@"\\+EGREG:\\s*\\d+,([15])(?:,|\\s)");
        if (!registration) return;
        NSString *homeAPN=nil;
        if (!profile && [registration isEqualToString:@"1"]) {
            NSString *code=match(modem(@"network-code"),@"\\+COPS:\\s*\\d+,2,\"([0-9]{5,6})\"");
            homeAPN=bundleInternetAPN(code);
            profile=homeAPN;
            if (profile) fprintf(stderr,"cellular service selected internet APN from the home carrier bundle\n");
        }
        if (!profile) return;
        if (!provisioned) {
            NSString *contexts=modem(@"profile");
            if (!accepted(contexts)) return;
            /* On this modem the initial LTE attach uses CID 0. Preserve an
             * existing definition, particularly one provisioned for roaming. */
            if ([registration isEqualToString:@"1"] && !match(contexts,@"(?m)^\\+CGDCONT:\\s*(0),")) {
                if (!homeAPN) {
                    NSString *code=match(modem(@"network-code"),@"\\+COPS:\\s*\\d+,2,\"([0-9]{5,6})\"");
                    homeAPN=bundleInternetAPN(code);
                }
                if (homeAPN && [homeAPN caseInsensitiveCompare:profile]==NSOrderedSame) {
                    BOOL configured=accepted(modem([@"attach-context " stringByAppendingString:homeAPN]));
                    if (configured) fprintf(stderr,"cellular service provisioned the carrier's initial attach context\n");
                }
            }
            /* Preserve an existing CID 1, including carrier-specific settings. */
            if (!match(contexts,@"(?m)^\\+CGDCONT:\\s*(1),") &&
                !accepted(modem([@"context " stringByAppendingString:profile]))) return;
            provisioned=YES;
        }
        BOOL ok=accepted(modem([@"default-apn " stringByAppendingString:profile]));
        failures=ok ? 0 : MIN(failures+1,4u);
        retryAfter=now + (5u << failures);
        return;
    }
    failures=0; retryAfter=0;
    NSString *address=@(host);
    NSString *key=[NSString stringWithFormat:@"%d/%@",interface,address];
    if ([published isEqualToString:key] || !profile) return;
    NSString *active=modem(@"active-contexts");
    NSString *context=nil;
    NSArray *dns=nil;
    for (NSString *line in [active componentsSeparatedByCharactersInSet:NSCharacterSet.newlineCharacterSet]) {
        NSString *candidate=match(line,@"^\\+CGACT:\\s*(\\d+),1$");
        if (!candidate) continue;
        NSString *ip=match(modem([@"bearer-ip " stringByAppendingString:candidate]),
                           @"\\+CGPADDR:\\s*\\d+,\"([0-9.]+)\"");
        if (![address isEqualToString:ip]) continue;
        NSString *detail=modem([@"bearer-dns " stringByAppendingString:candidate]);
        NSString *apn=match(detail,@"\\+CGCONTRDP:\\s*\\d+,\\d+,\"([^\"]+)\"");
        if (!apn) continue;
        NSString *name=apn.lowercaseString, *expected=profile.lowercaseString;
        if (![name isEqualToString:expected] && ![name hasPrefix:[expected stringByAppendingString:@".mnc"]]) continue;
        dns=dnsServers(detail);
        if (dns.count) { context=candidate; break; }
    }
    if (!context) return;
    NSString *link=modem(@"address");
    if (![link containsString:@": 0"] && ![link containsString:@": 17"]) return;
    if (!accepted(modem(@"confirm-ip")) || !accepted(modem(@"link-up")) ||
        !accepted(modem([@"bearer-confirm " stringByAppendingString:context]))) return;
    BOOL ok=publish(address,dns);
    fprintf(stderr,"cellular network interface %d configd %s, %lu DNS servers\n",interface,ok?"published":"unavailable",(unsigned long)dns.count);
    if (ok) published=key;
}

int main(void) {
    @autoreleasepool {
        setbuf(stderr,NULL);
        fprintf(stderr,"cellular service started\n");
        dispatch_queue_t network=dispatch_queue_create("org.openmapple.cellular.network", DISPATCH_QUEUE_SERIAL);
        dispatch_source_t timer=dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER,0,0,network);
        dispatch_source_set_timer(timer,dispatch_time(DISPATCH_TIME_NOW,NSEC_PER_SEC),5*NSEC_PER_SEC,NSEC_PER_SEC/2);
        dispatch_source_set_event_handler(timer,^{ @autoreleasepool { networkTick(); } });
        dispatch_resume(timer);
        dispatch_main();
    }
    return 0;
}
