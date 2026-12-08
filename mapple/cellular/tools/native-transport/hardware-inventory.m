#import <Foundation/Foundation.h>
#include <sys/stat.h>
#include <unistd.h>

int main(int argc,char **argv) { @autoreleasepool {
    NSString *file=@"/private/var/containers/Shared/SystemGroup/systemgroup.com.apple.mobilegestaltcache/Library/Caches/com.apple.MobileGestalt.plist";
    BOOL wake=argc==2 && !strcmp(argv[1],"refresh-wake");
    NSString *saved=[file stringByAppendingString:wake ? @".pre-devonn-wake" : @".pre-devonn-radio"];
    NSFileManager *fm=NSFileManager.defaultManager;
    struct stat old={};
    BOOL exists=lstat(file.fileSystemRepresentation,&old)==0 && S_ISREG(old.st_mode);
    printf("iOS hardware inventory %s, %lld bytes, modified %lld, previous inventory %s\n",exists?"present":"absent",(long long)old.st_size,(long long)old.st_mtime,[fm fileExistsAtPath:saved]?"saved":"absent");
    if(argc!=2 || (!wake && strcmp(argv[1],"refresh"))) return 0;
    if(!exists || [fm fileExistsAtPath:saved]) return 2;
    NSError *e=nil;
    if(![fm moveItemAtPath:file toPath:saved error:&e]) {
        fprintf(stderr,"Saving the previous inventory failed (%s, %ld)\n",e.domain.UTF8String,(long)e.code);
        return 1;
    }
    sync();
    puts("Previous inventory saved. iOS can generate the inventory for this hardware on the next boot.");
    return 0;
} }
