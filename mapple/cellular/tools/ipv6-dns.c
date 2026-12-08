/* Exercise a carrier DNS query on the actual point-to-point interface.
 * Install a host route to that one server using the address assigned by the PDN.
 * The temporary alias and route are removed when the query completes. */
#include <arpa/inet.h>
#include <errno.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

struct alias6 {
    char name[IFNAMSIZ];
    struct sockaddr_in6 addr, peer, mask;
    int flags;
    struct {time_t expire, preferred; uint32_t valid, pref;} life;
};
/* XNU encodes the size of its entire in6_ifreq in SIOCDIFADDR_IN6. */
struct delete6 { char name[IFNAMSIZ]; union {struct sockaddr_in6 addr; uint64_t stats[34];} value; };

int main(int argc, char **argv) {
    if (argc != 3) return 2;
    struct alias6 req = {.name="pdp_ip0", .life={0,0,UINT32_MAX,UINT32_MAX}};
    unsigned idx=if_nametoindex(req.name);
    req.addr.sin6_len=req.peer.sin6_len=req.mask.sin6_len=sizeof(req.addr);
    req.addr.sin6_family=req.peer.sin6_family=req.mask.sin6_family=AF_INET6;
    memset(&req.mask.sin6_addr,0xff,sizeof(req.mask.sin6_addr));
    if (!idx || inet_pton(AF_INET6,argv[1],&req.addr.sin6_addr)!=1 ||
        inet_pton(AF_INET6,argv[2],&req.peer.sin6_addr)!=1) return 2;
    struct ifaddrs *all=NULL;
    if (getifaddrs(&all)<0) {perror("getifaddrs"); return 1;}
    for (struct ifaddrs *i=all;i;i=i->ifa_next)
        if (!strcmp(i->ifa_name,req.name) && i->ifa_addr && i->ifa_addr->sa_family==AF_INET6 &&
            IN6_ARE_ADDR_EQUAL(&req.addr.sin6_addr,&((struct sockaddr_in6 *)i->ifa_addr)->sin6_addr)) {
            fprintf(stderr,"address already configured; leaving existing route intact\n");
            freeifaddrs(all); return 2;
        }
    freeifaddrs(all);
    int fd=socket(AF_INET6,SOCK_DGRAM,0), result=1;
    if(fd<0 || ioctl(fd,_IOW('i',26,struct alias6),&req)<0) {perror("add IPv6 address and peer"); return 1;}
    struct timeval timeout={6,0};
    req.peer.sin6_port=htons(53);
    if(setsockopt(fd,IPPROTO_IPV6,IPV6_BOUND_IF,&idx,sizeof(idx)) ||
       setsockopt(fd,SOL_SOCKET,SO_RCVTIMEO,&timeout,sizeof(timeout))) {perror("cellular IPv6 socket options"); goto done;}
    /* Allow normal duplicate-address detection to complete. */
    int bound=-1;
    for(unsigned i=0;i<30;i++) {
        bound=bind(fd,(struct sockaddr *)&req.addr,sizeof(req.addr));
        if(!bound || errno!=EADDRNOTAVAIL) break;
        usleep(100000);
    }
    if(bound){perror("bind assigned IPv6 address");goto done;}
    if(connect(fd,(struct sockaddr *)&req.peer,sizeof(req.peer))){perror("connect cellular IPv6 DNS");goto done;}
    uint8_t query[]={0x5b,0x72,1,0,0,1,0,0,0,0,0,0,7,'e','x','a','m','p','l','e',3,'c','o','m',0,0,28,0,1};
    uint8_t reply[512];
    if(send(fd,query,sizeof(query),0)!=(ssize_t)sizeof(query)){perror("IPv6 DNS send");goto done;}
    fprintf(stderr,"sent DNS query on pdp_ip0 using the assigned IPv6 address\n");
    ssize_t n=recv(fd,reply,sizeof(reply),0);
    if(n<0) perror("IPv6 DNS receive");
    else if(n>=12 && !memcmp(reply,query,2) && (reply[2]&128) && !(reply[3]&15)) {
        fprintf(stderr,"valid DNS response over cellular IPv6 (%zd bytes)\n",n); result=0;
    }
done: ;
    struct delete6 del={.name="pdp_ip0"};
    del.value.addr=req.addr;
    if(ioctl(fd,_IOW('i',25,struct delete6),&del)<0) perror("remove test IPv6 address");
    close(fd); return result;
}
