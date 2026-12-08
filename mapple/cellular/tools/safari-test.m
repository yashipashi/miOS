#import <Foundation/Foundation.h>
@interface NSObject (OpenWebPage)
+ (id)defaultWorkspace;
- (BOOL)openURL:(NSURL *)url;
@end
int main(void) {
    @autoreleasepool {
        id workspace=[NSClassFromString(@"LSApplicationWorkspace") defaultWorkspace];
        if (![workspace respondsToSelector:@selector(openURL:)]) return 2;
        BOOL ok=[workspace openURL:[NSURL URLWithString:@"https://example.com/"]];
        fprintf(stderr,"Safari test URL open request %s\n",ok?"accepted":"declined");
        return !ok;
    }
}
