#import <Foundation/Foundation.h>
#import <SystemConfiguration/SystemConfiguration.h>
#import <net/if.h>
#import <arpa/inet.h>
#import <netinet/in.h>
#import <sys/socket.h>
#import <unistd.h>
int main(int argc, const char **argv) {
 @autoreleasepool {
 if (argc>1 && !strcmp(argv[1],"sync")) { sync(); puts("filesystems synced"); return 0; }
 if (argc>2 && !strcmp(argv[1],"dir")) { for (NSString *file in [[NSFileManager defaultManager] contentsOfDirectoryAtPath:@(argv[2]) error:nil]) puts(file.UTF8String); return 0; }
 if(argc>2 && !strcmp(argv[1],"dns")) {
    int fd=socket(AF_INET,SOCK_DGRAM,0);
    unsigned ix=if_nametoindex("pdp_ip0");
    struct timeval timeout={4,0};
    struct sockaddr_in remote={.sin_len=sizeof(remote),.sin_family=AF_INET,.sin_port=htons(53)};
    if (fd<0 || !ix || inet_pton(AF_INET,argv[2],&remote.sin_addr)!=1 ||
        setsockopt(fd,IPPROTO_IP,IP_BOUND_IF,&ix,sizeof(ix)) ||
        setsockopt(fd,SOL_SOCKET,SO_RCVTIMEO,&timeout,sizeof(timeout)) ||
        connect(fd,(struct sockaddr *)&remote,sizeof(remote))) { perror("cellular DNS setup"); return 1; }
    unsigned char q[]={0x4e,0xac,1,0,0,1,0,0,0,0,0,0,7,'e','x','a','m','p','l','e',3,'c','o','m',0,0,1,0,1};
    unsigned char response[512];
    if (send(fd,q,sizeof(q),0)!=sizeof(q)) { perror("carrier DNS send"); return 1; }
    ssize_t n=recv(fd,response,sizeof(response),0);
    if(n<0){ perror("carrier DNS receive"); return 1; }
    BOOL valid=n>=12 && response[0]==q[0] && response[1]==q[1] && (response[2]&128) && !(response[3]&15);
    printf("carrier DNS response %zd bytes, %s\n",n,valid?"valid":"unexpected");
    close(fd); return !valid;
 }
 if(argc>2 && !strcmp(argv[1],"tcp")) {
  int fd=socket(AF_INET,SOCK_STREAM,0); unsigned ix=if_nametoindex("pdp_ip0"); struct timeval to={5,0}; setsockopt(fd,SOL_SOCKET,SO_SNDTIMEO,&to,sizeof(to)); setsockopt(fd,IPPROTO_IP,IP_BOUND_IF,&ix,sizeof(ix)); struct sockaddr_in a={.sin_len=sizeof(a),.sin_family=AF_INET,.sin_port=htons(443)}; inet_pton(AF_INET,argv[2],&a.sin_addr); int e=connect(fd,(void*)&a,sizeof(a)); printf("cellular TCP %s: %s\n",argv[2],e?strerror(errno):"connected");close(fd);return !!e; }
 NSURL *url=[NSURL URLWithString:@"https://example.com/"]; dispatch_semaphore_t done=dispatch_semaphore_create(0); [[[NSURLSession sharedSession] dataTaskWithURL:url completionHandler:^(NSData *body, NSURLResponse *resp, NSError *err){printf("HTTP %ld, %lu bytes, %s\n",(long)[(NSHTTPURLResponse*)resp statusCode],(unsigned long)body.length,err.localizedDescription.UTF8String ?: "OK");dispatch_semaphore_signal(done);}] resume]; return dispatch_semaphore_wait(done,dispatch_time(DISPATCH_TIME_NOW,20*NSEC_PER_SEC)) != 0;
 }
}
