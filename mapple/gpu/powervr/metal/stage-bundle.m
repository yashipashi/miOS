// SPDX-License-Identifier: GPL-3.0-or-later
// Copy the qualified owner-local dependencies into a new, inactive bundle.
#import <Foundation/Foundation.h>
#include <stdio.h>
#include <unistd.h>
int main(int argc, char **argv) {
    @autoreleasepool {
        if(argc!=3 || geteuid()!=0) return 1;
        NSString *source=[NSString stringWithUTF8String:argv[1]];
        NSString *target=[NSString stringWithUTF8String:argv[2]];
        NSFileManager *files=[NSFileManager defaultManager];NSError *error=nil;
        if([files fileExistsAtPath:target]) {fputs("Staging destination exists\n",stderr);return 2;}
        if(![files createDirectoryAtPath:target withIntermediateDirectories:NO attributes:@{NSFilePosixPermissions:@0755} error:&error]) {
            fprintf(stderr,"%s\n",error.localizedDescription.UTF8String);return 2;
        }
        NSDictionary *items=@{@"Android":@"Android",@"Frameworks":@"Frameworks",@"libMapplePVRMetal.dylib":@"MapplePVRMetal",@"Info.plist":@"Info.plist"};
        for(NSString *name in items) {
            if(![files copyItemAtPath:[source stringByAppendingPathComponent:name]
                toPath:[target stringByAppendingPathComponent:items[name]] error:&error]) {
                fprintf(stderr,"%s\n",error.localizedDescription.UTF8String);return 3;
            }
        }
        puts("Staged inactive Metal bundle");return 0;
    }
}
