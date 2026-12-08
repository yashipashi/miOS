// Download a page using the system network stack. With --cellular, verify the transport.
#import <Foundation/Foundation.h>

@interface Fetch : NSObject <NSURLSessionDataDelegate>
@property(nonatomic, strong) dispatch_semaphore_t done;
@property(nonatomic) unsigned long long bytes;
@property(nonatomic) NSInteger httpStatus;
@property(nonatomic) BOOL readNetwork;
@property(nonatomic) BOOL mobile;
@property(nonatomic, strong) NSError *error;
@end

@implementation Fetch
- (void)URLSession:(NSURLSession *)session dataTask:(NSURLSessionDataTask *)task didReceiveData:(NSData *)data {
    self.bytes += data.length;
}
- (void)URLSession:(NSURLSession *)session task:(NSURLSessionTask *)task didFinishCollectingMetrics:(NSURLSessionTaskMetrics *)metrics {
    NSURLSessionTaskTransactionMetrics *last = metrics.transactionMetrics.lastObject;
    self.readNetwork = last && last.resourceFetchType == NSURLSessionTaskMetricsResourceFetchTypeNetworkLoad;
    self.mobile = last.isCellular;
}
- (void)URLSession:(NSURLSession *)session task:(NSURLSessionTask *)task didCompleteWithError:(NSError *)error {
    if ([task.response isKindOfClass:NSHTTPURLResponse.class]) self.httpStatus = ((NSHTTPURLResponse *)task.response).statusCode;
    self.error = error;
    dispatch_semaphore_signal(self.done);
}
@end

int main(int argc, char **argv) {
    @autoreleasepool {
        BOOL requireCell = argc > 1 && !strcmp(argv[1], "--cellular");
        int idx = requireCell ? 2 : 1;
        NSURL *url = [NSURL URLWithString:@(argc > idx ? argv[idx] : "http://www.example.com/")];
        if (argc > idx + 1 || !url.host.length ||
            !([url.scheme.lowercaseString isEqualToString:@"https"] || [url.scheme.lowercaseString isEqualToString:@"http"])) {
            fprintf(stderr, "usage: fetch [--cellular] [HTTP_OR_HTTPS_URL]\n");
            return 2;
        }
        NSURLSessionConfiguration *config = [NSURLSessionConfiguration ephemeralSessionConfiguration];
        config.allowsCellularAccess = YES;
        config.waitsForConnectivity = YES;
        config.timeoutIntervalForResource = 60;
        config.requestCachePolicy = NSURLRequestReloadIgnoringLocalCacheData;
        Fetch *receipt = [Fetch new];
        receipt.done = dispatch_semaphore_create(0);
        NSURLSession *session = [NSURLSession sessionWithConfiguration:config delegate:receipt delegateQueue:nil];
        NSTimeInterval start = NSProcessInfo.processInfo.systemUptime;
        [[session dataTaskWithURL:url] resume];
        if (dispatch_semaphore_wait(receipt.done, dispatch_time(DISPATCH_TIME_NOW, 70 * NSEC_PER_SEC))) {
            [session invalidateAndCancel];
            fputs("fetch: no completion within 70 seconds\n", stderr);
            return 1;
        }
        NSTimeInterval elapsed = NSProcessInfo.processInfo.systemUptime - start;
        printf("fetch: %.2f s, %llu bytes, status %ld, network-load %s, cellular %s, error %s/%ld\n",
               elapsed, receipt.bytes, (long)receipt.httpStatus, receipt.readNetwork ? "yes" : "no",
               receipt.mobile ? "yes" : "no", receipt.error.domain.UTF8String ?: "none", (long)receipt.error.code);
        [session finishTasksAndInvalidate];
        return (receipt.error || receipt.httpStatus < 200 || receipt.httpStatus >= 300 ||
                (requireCell && (!receipt.readNetwork || !receipt.mobile || !receipt.bytes))) ? 1 : 0;
    }
}
