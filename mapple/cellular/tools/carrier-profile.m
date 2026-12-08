#import <Foundation/Foundation.h>
int main(int argc, const char **argv) {
    @autoreleasepool {
        if (argc != 2) return 2;
        NSDictionary *bundle=[NSDictionary dictionaryWithContentsOfFile:@(argv[1])];
        fprintf(stderr,"carrier keys: %s\n",[[bundle.allKeys sortedArrayUsingSelector:@selector(compare:)] componentsJoinedByString:@","].UTF8String);
        for (id row in bundle[@"apns"]) {
            if ([row isKindOfClass:NSDictionary.class] && ([row[@"type-mask"] unsignedLongLongValue] & 1)) {
                fprintf(stderr,"internet profile has username=%d password=%d default protocol=%s allowed=%s\n",
                    [row[@"username"] length] > 0,[row[@"password"] length] > 0,
                    [row[@"DefaultProtocolMask"] description].UTF8String ?: "unset",
                    [row[@"AllowedProtocolMask"] description].UTF8String ?: "unset");
            }
            if ([row isKindOfClass:NSDictionary.class])
                fprintf(stderr,"APN %s types %s fields %s\n",[row[@"apn"] description].UTF8String,[row[@"type-mask"] description].UTF8String, [[row allKeys] componentsJoinedByString:@","].UTF8String);
        }
    }
}
