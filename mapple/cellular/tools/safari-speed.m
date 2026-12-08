#import <Foundation/Foundation.h>
#include <arpa/inet.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#include <math.h>

@interface NSObject (OpenTestURL)
+ (id)defaultWorkspace;
- (BOOL)openURL:(NSURL *)url;
@end

/* The local page times bytes fetched directly by Safari from Cloudflare. */
static NSString *page(NSString *nonce, BOOL parallel) {
    NSString *html=@"<!doctype html><meta name=viewport content='width=device-width,initial-scale=1'><title>Mobile download test</title>"
        "<style>body{font:18px system-ui;margin:36px 24px}h1{font-size:26px}strong{font-size:38px}small{display:block;margin-top:22px}</style>"
        "<h1>Mobile download test</h1><strong id=rate>Downloading…</strong><p id=detail>Fetching from Cloudflare.</p>"
        "<canvas id=receipt width=720 height=360 style='max-width:100%;height:auto' hidden></canvas><small>Timed by Safari on this phone</small><script>(async()=>{try{"
        "const start=performance.now(),n=COUNT,chunk=CHUNK;const sizes=await Promise.all(Array.from({length:n},async(_,i)=>{const r=await fetch('https://speed.cloudflare.com/__down?bytes='+chunk+'&test=NONCE-'+i,{cache:'no-store'});"
        "if(!r.ok)throw Error('HTTP '+r.status);return (await r.arrayBuffer()).byteLength;}));const bytes=sizes.reduce((a,b)=>a+b,0),ms=Math.round(performance.now()-start);"
        "if(sizes.some(size=>size!==chunk)||ms<=0)throw Error('Incomplete download');"
        "rate.textContent=(bytes*8/ms/1000).toFixed(2)+' Mbps';detail.textContent=bytes.toLocaleString()+' bytes in '+(ms/1000).toFixed(2)+' seconds';"
        "const c=document.getElementById('receipt'),g=c.getContext('2d');c.hidden=false;g.fillStyle='#f4f7fa';g.fillRect(0,0,720,360);"
        "function label(text,x,y,size,color){g.fillStyle=color;g.font=size+'px -apple-system,sans-serif';g.fillText(text,x,y);}"
        "label('Safari cellular download',32,52,30,'#14242f');label(rate.textContent,32,153,68,'#073e60');"
        "label(bytes.toLocaleString()+' bytes in '+(ms/1000).toFixed(3)+' seconds',32,213,29,'#14242f');"
        "label('speed.cloudflare.com  ·  '+n+' request'+(n===1?'':'s'),32,276,23,'#384e59');"
        "label(new Date().toISOString(),32,322,22,'#384e59');"
        "try{const png=await new Promise(ok=>c.toBlob(ok,'image/png'));await fetch('/NONCE/card',{method:'POST',body:png});}catch(_){}"
        "await fetch('/NONCE/result/'+bytes+'/'+ms,{cache:'no-store'});"
        "}catch(e){rate.textContent='Download failed';detail.textContent=e.message;await fetch('/NONCE/failed');}})();</script>";
    html=[html stringByReplacingOccurrencesOfString:@"COUNT" withString:parallel?@"4":@"1"];
    html=[html stringByReplacingOccurrencesOfString:@"CHUNK" withString:parallel?@"4194304":@"8388608"];
    return [html stringByReplacingOccurrencesOfString:@"NONCE" withString:nonce];
}

static void respond(int sock, int status, NSData *body) {
    NSString *headers=[NSString stringWithFormat:@"HTTP/1.1 %d %@\r\nContent-Type: text/html; charset=utf-8\r\nContent-Length: %lu\r\nCache-Control: no-store\r\nConnection: close\r\n\r\n",status,status==200?@"OK":@"Not Found",(unsigned long)body.length];
    NSMutableData *data=[[headers dataUsingEncoding:NSASCIIStringEncoding] mutableCopy];
    if(body) [data appendData:body];
    NSUInteger off=0;
    while(off<data.length) {
        ssize_t n=write(sock,(const char*)data.bytes+off,data.length-off);
        if(n<=0)break;
        off+=n;
    }
}

/* Retain the exact PNG Safari rendered, limiting the size of local requests. */
static BOOL saveCard(int client, char *buf, size_t used, size_t cap) {
    char *split;
    while (!(split=strstr(buf,"\r\n\r\n"))) {
        if (used+1==cap) return NO;
        ssize_t n=read(client,buf+used,cap-1-used);
        if (n<=0) return NO;
        used+=(size_t)n;
        buf[used]=0;
    }
    size_t header=(size_t)(split+4-buf);
    NSString *headers=[[NSString alloc] initWithBytes:buf length:header encoding:NSASCIIStringEncoding];
    NSInteger length=0;
    for (NSString *line in [headers componentsSeparatedByString:@"\r\n"]) {
        if ([line.lowercaseString hasPrefix:@"content-length:"]) length=[[line substringFromIndex:15] integerValue];
    }
    if (length<24 || length>128*1024 || used-header>(size_t)length) return NO;
    NSMutableData *data=[NSMutableData dataWithBytes:buf+header length:used-header];
    while (data.length<(NSUInteger)length) {
        ssize_t n=read(client,buf,MIN(cap,(NSUInteger)length-data.length));
        if (n<=0) return NO;
        [data appendBytes:buf length:(NSUInteger)n];
    }
    const unsigned char prefix[]={137,80,78,71,13,10,26,10,0,0,0,13,73,72,68,82,0,0,2,208,0,0,1,104};
    if (memcmp(data.bytes,prefix,sizeof(prefix))) return NO;
    return [data writeToFile:@"/private/var/root/mapple-dev/browser-receipt.png" atomically:YES];
}

int main(int argc, char **argv) {@autoreleasepool {
    BOOL parallel=argc==2 && !strcmp(argv[1],"parallel");
    int server=socket(AF_INET,SOCK_STREAM,0);
    struct sockaddr_in addr={.sin_len=sizeof(addr),.sin_family=AF_INET,.sin_addr.s_addr=htonl(INADDR_LOOPBACK)};
    if(server<0||bind(server,(struct sockaddr*)&addr,sizeof(addr))||listen(server,4)) {perror("loopback listener");return 2;}
    socklen_t len=sizeof(addr);
    if(getsockname(server,(struct sockaddr*)&addr,&len))return 2;
    NSString *nonce=NSUUID.UUID.UUIDString;
    NSString *path=[@"/" stringByAppendingString:nonce];
    NSURL *url=[NSURL URLWithString:[NSString stringWithFormat:@"http://127.0.0.1:%u%@",ntohs(addr.sin_port),path]];
    id ws=[NSClassFromString(@"LSApplicationWorkspace") defaultWorkspace];
    if(![ws respondsToSelector:@selector(openURL:)]||![ws openURL:url]){fprintf(stderr,"Safari launch unavailable\n");return 2;}
    fprintf(stderr,"requested the browser download test\n");
    double deadline=NSProcessInfo.processInfo.systemUptime+100;
    struct pollfd p={.fd=server,.events=POLLIN};
    int result=1;
    while(NSProcessInfo.processInfo.systemUptime<deadline){
        if(poll(&p,1,1000)<=0)continue;
        int client=accept(server,NULL,NULL);
        if(client<0)continue;
        struct timeval timeout={.tv_sec=2};
        setsockopt(client,SOL_SOCKET,SO_RCVTIMEO,&timeout,sizeof(timeout));
        int one=1;setsockopt(client,SOL_SOCKET,SO_NOSIGPIPE,&one,sizeof(one));
        char line[2048]={0};size_t used=0;
        while(used+1<sizeof(line)&&!strchr(line,'\n')){
            ssize_t n=read(client,line+used,sizeof(line)-used-1);
            if(n<=0)break;
            used+=(size_t)n;
        }
        char method[8]={0}, target[256]={0};sscanf(line,"%7s %255s",method,target);
        NSString *request=[NSString stringWithUTF8String:target];
        if (!strcmp(method,"POST") && [request isEqualToString:[path stringByAppendingString:@"/card"]]) {
            BOOL saved=saveCard(client,line,used,sizeof(line));
            respond(client,saved?200:404,nil);
            if (saved) fprintf(stderr,"saved the measurement card drawn in Safari\n");
        } else if (strcmp(method,"GET")) {
            respond(client,404,nil);
        } else if([request isEqualToString:path]){
            respond(client,200,[page(nonce,parallel) dataUsingEncoding:NSUTF8StringEncoding]);
            fprintf(stderr,"Safari requested the test page\n");
        } else if([request hasPrefix:[path stringByAppendingString:@"/result/"]]){
            NSArray *parts=[request componentsSeparatedByString:@"/"];
            long long bytes=parts.count==5?[parts[3] longLongValue]:0;
            long long ms=parts.count==5?[parts[4] longLongValue]:0;
            if(bytes==(parallel?16777216:8388608) && ms>0 && ms<=100000){
                fprintf(stderr,"Safari verified %lld bytes in %.3f seconds: %.2f Mbps\n",bytes,ms/1000.,8.*bytes/(1000.*ms));
                result=0;
            }
            respond(client,200,nil);close(client);break;
        } else if([request isEqualToString:[path stringByAppendingString:@"/failed"]]){
            fprintf(stderr,"Safari reported a fetch failure\n");respond(client,200,nil);close(client);break;
        } else respond(client,404,nil);
        close(client);
    }
    close(server);
    if(result)fprintf(stderr,"no verified browser download measurement\n");
    return result;
}}
