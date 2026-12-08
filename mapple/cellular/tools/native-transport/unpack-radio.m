#import <Foundation/Foundation.h>
#include <archive.h>
#include <archive_entry.h>
#include <CommonCrypto/CommonDigest.h>
#include <sys/stat.h>
#include <unistd.h>
int main(int argc, char **argv) { @autoreleasepool {
    if(argc!=2) return 2;
    NSString *path=@(argv[1]);
    if(![path.lastPathComponent isEqualToString:@"Mav17-9.00.02.Release.bbfw"]) return 2;
    NSData *data=[NSData dataWithContentsOfFile:path options:NSDataReadingMappedIfSafe error:nil];
    if(data.length!=34132850) return 1;
    uint8_t hash[CC_SHA256_DIGEST_LENGTH]; CC_SHA256(data.bytes,(CC_LONG)data.length,hash);
    NSMutableString *sum=[NSMutableString string];
    for(unsigned i=0;i<sizeof(hash);i++) [sum appendFormat:@"%02x",hash[i]];
    if(![sum isEqualToString:@"08a8f4ef3925d306e6a2d14672c8e6fb147f77a3b8f163a6e2d29108fbed8304"]) return 1;
    struct archive *arc=archive_read_new();
    archive_read_support_format_zip(arc);
    if(archive_read_open_memory(arc,data.bytes,data.length)!=ARCHIVE_OK) return 1;
    struct archive_entry *e;
    int rc; unsigned files=0;
    uint8_t buffer[16384];
    while((rc=archive_read_next_header(arc,&e))==ARCHIVE_OK) {
        NSString *name=@(archive_entry_pathname(e));
        if(![name isEqualToString:name.lastPathComponent] || archive_entry_filetype(e)!=AE_IFREG) return 1;
        NSString *dst=[path.stringByDeletingLastPathComponent stringByAppendingPathComponent:name];
        NSString *tmp=[dst stringByAppendingString:@".staging"];
        FILE *f=fopen(tmp.fileSystemRepresentation,"wb"); if(!f) return 1;
        ssize_t n; uint64_t written=0;
        while((n=archive_read_data(arc,buffer,sizeof(buffer)))>0) {
            if(fwrite(buffer,1,n,f)!=(size_t)n) return 1;
            written+=(unsigned)n;
        }
        if(fclose(f) || n<0 || written!=(uint64_t)archive_entry_size(e) ||
           chmod(tmp.fileSystemRepresentation,0644) || rename(tmp.fileSystemRepresentation,dst.fileSystemRepresentation)) return 1;
        files++;
    }
    archive_read_free(arc);
    sync();
    printf("Verified the donor archive and installed %u firmware files for Apple's updater.\n",files);
    return rc==ARCHIVE_EOF && files==11 ? 0 : 1;
} }
