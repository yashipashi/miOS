#import <Foundation/Foundation.h>
#import <net/if.h>
#import <netinet/in.h>
#import <arpa/inet.h>
#import <sys/socket.h>
#import <mach/mach_time.h>
#import <unistd.h>

@interface Transfer : NSObject <NSURLSessionTaskDelegate>
@end
@implementation Transfer
- (void)URLSession:(NSURLSession *)session task:(NSURLSessionTask *)task didFinishCollectingMetrics:(NSURLSessionTaskMetrics *)metrics {
    for (NSURLSessionTaskTransactionMetrics *m in metrics.transactionMetrics) {
        fprintf(stderr,"load type %ld, cellular %d, protocol %s, DNS %.2fs, connect %.2fs, TLS %.2fs\n",
            (long)m.resourceFetchType,m.isCellular,m.networkProtocolName.UTF8String ?: "unknown",
            [m.domainLookupEndDate timeIntervalSinceDate:m.domainLookupStartDate],
            [m.connectEndDate timeIntervalSinceDate:m.connectStartDate],
            [m.secureConnectionEndDate timeIntervalSinceDate:m.secureConnectionStartDate]);
    }
}
@end

int main(int argc,char **argv) {
    @autoreleasepool {
        if (argc!=2) return 2;
        NSString *mode=@(argv[1]);
        if (![(@[@"page",@"ip",@"speed",@"long",@"macrumors"]) containsObject:mode]) return 2;
        NSString *target=[mode isEqual:@"macrumors"] ? @"https://macrumors.com/" : [mode isEqual:@"page"] ? @"https://example.com/" :
            [mode isEqual:@"ip"] ? @"https://1.1.1.1/cdn-cgi/trace" : [mode isEqual:@"long"] ? @"https://speed.cloudflare.com/__down?bytes=8388608" : @"https://speed.cloudflare.com/__down?bytes=1048576";
        NSURLSessionConfiguration *config=NSURLSessionConfiguration.ephemeralSessionConfiguration;
        config.timeoutIntervalForRequest=90; config.timeoutIntervalForResource=150;
        config.requestCachePolicy=NSURLRequestReloadIgnoringLocalCacheData;
        NSURLSession *session=[NSURLSession sessionWithConfiguration:config delegate:[Transfer new] delegateQueue:nil];
        dispatch_semaphore_t ended=dispatch_semaphore_create(0);
        NSTimeInterval began=NSProcessInfo.processInfo.systemUptime;
        __block BOOL ok=NO;
        [[session dataTaskWithURL:[NSURL URLWithString:target] completionHandler:^(NSData *data,NSURLResponse *reply,NSError *error) {
            NSTimeInterval elapsed=NSProcessInfo.processInfo.systemUptime-began;
            NSInteger code=[(NSHTTPURLResponse *)reply statusCode];
            ok=(code==200 && !error && data.length>0);
            if ([mode isEqual:@"page"]) {
                NSString *html=[[NSString alloc] initWithData:data encoding:NSUTF8StringEncoding];
                ok=ok && [html containsString:@"Example Domain"];
            } else if ([mode isEqual:@"macrumors"]) {
                NSString *html=[[NSString alloc] initWithData:data encoding:NSUTF8StringEncoding];
                ok=ok && [reply.URL.host isEqualToString:@"www.macrumors.com"] && [html containsString:@"<title>MacRumors:"];
                fprintf(stderr,"final host %s, type %s\n", reply.URL.host.UTF8String ?: "-", reply.MIMEType.UTF8String ?: "-");
            } else if ([mode isEqual:@"speed"]) ok=ok && data.length==1048576;
            else if ([mode isEqual:@"long"]) ok=ok && data.length==8388608;
            fprintf(stderr,"%s HTTP %ld, %lu bytes in %.2f seconds, verified %d; error %s %ld\n",
                argv[1],(long)code,(unsigned long)data.length,elapsed,ok,error.domain.UTF8String?:"none",(long)error.code);
            if (ok && ([mode isEqual:@"speed"] || [mode isEqual:@"long"])) fprintf(stderr,"download %.2f Mbps including connection setup\n",8.0*data.length/elapsed/1e6);
            dispatch_semaphore_signal(ended);
        }] resume];
        if(dispatch_semaphore_wait(ended,dispatch_time(DISPATCH_TIME_NOW,160*NSEC_PER_SEC))) { fprintf(stderr,"request deadline\n"); return 1; }
        [session finishTasksAndInvalidate];
        return !ok;
    }
}
