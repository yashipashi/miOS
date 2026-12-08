#import <Foundation/Foundation.h>
#import <CoreTelephony/CTTelephonyNetworkInfo.h>
#import <dlfcn.h>

// Query the same telephony provider that Phone selects. Do not print account or SIM identifiers.
@interface NSObject (CarrierView)
+ (id)sharedInstance;
+ (id)defaultWorkspace;
- (id)callProviderManager;
- (id)providerManager;
- (id)telephonyProvider;
- (id)senderIdentities;
- (id)prioritizedSenderIdentities;
- (BOOL)openURL:(NSURL *)url;
@end

static void showIdentities(id provider) {
    if ([provider respondsToSelector:@selector(prioritizedSenderIdentities)]) {
        id lines = [provider prioritizedSenderIdentities];
        if ([lines respondsToSelector:@selector(count)]) {
            printf("Carrier provider prioritized line count: %lu\n", (unsigned long)[lines count]);
        } else puts("Prioritized lines unavailable to this client");
    }
    if ([provider respondsToSelector:@selector(senderIdentities)]) {
        id lines = [provider senderIdentities];
        if ([lines respondsToSelector:@selector(count)]) {
            printf("Carrier provider line count: %lu\n", (unsigned long)[lines count]);
        } else puts("Line list unavailable to this client");
    }
}

int main(int argc, char **argv) {
    @autoreleasepool {
        setbuf(stdout, NULL);
        if (argc == 2 && !strcmp(argv[1], "voicemail")) {
            Class workspace = NSClassFromString(@"LSApplicationWorkspace");
            id ws = [workspace respondsToSelector:@selector(defaultWorkspace)] ? [workspace defaultWorkspace] : nil;
            BOOL accepted = [ws respondsToSelector:@selector(openURL:)] && [ws openURL:[NSURL URLWithString:@"tel:2200"]];
            printf("System accepted the voicemail URL request: %s\n", accepted ? "yes" : "no");
            return accepted ? 0 : 2;
        }
        if (argc != 1) return 2;
        if (!dlopen("/System/Library/PrivateFrameworks/TelephonyUtilities.framework/TelephonyUtilities", RTLD_NOW)) return 3;
        Class centerClass = NSClassFromString(@"TUCallCenter");
        id center = [centerClass respondsToSelector:@selector(sharedInstance)] ? [centerClass sharedInstance] : nil;
        id manager = [center respondsToSelector:@selector(providerManager)] ? [center providerManager] : nil;
        if (!manager && [center respondsToSelector:@selector(callProviderManager)]) manager = [center callProviderManager];
        printf("Stock provider manager available to diagnostic: %s\n", manager ? "yes" : "no");
        if (![manager respondsToSelector:@selector(telephonyProvider)]) return 4;
        id provider = [manager telephonyProvider];
        printf("Stock telephony provider available to diagnostic: %s\n", provider ? "yes" : "no");
        if (!provider) return 5;
        showIdentities(provider);
        return 0;
    }
}
