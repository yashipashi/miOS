/* Request the router advertisement on the interface and link-local address
 * assigned by the modem. Uses XNU's 64-bit SIOCLL_START ABI (in6_var.h). */
#include <arpa/inet.h>
#include <errno.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/icmp6.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

struct link_request {
    char name[IFNAMSIZ];
    struct sockaddr_in6 address, peer, mask;
    int flags;
    struct { time_t expire, preferred; uint32_t valid, pref; } lifetime;
};

int main(int argc, char **argv) {
    if (argc != 2) return 2;
    struct link_request req = {.name = "pdp_ip0"};
    unsigned index = if_nametoindex(req.name);
    struct sockaddr_in6 *src = &req.address;
    src->sin6_len = sizeof(*src);
    src->sin6_family = AF_INET6;
    src->sin6_scope_id = index;
    if (!index || inet_pton(AF_INET6, argv[1], &src->sin6_addr) != 1 ||
        !IN6_IS_ADDR_LINKLOCAL(&src->sin6_addr)) return 2;
    int fd = socket(AF_INET6, SOCK_RAW, IPPROTO_ICMPV6);
    if (fd < 0) { perror("ICMPv6"); return 1; }
    if (ioctl(fd, _IOWR('i', 130, struct link_request), &req) < 0 && errno != EEXIST) {
        perror("start IPv6 link"); return 1;
    }
    int hops = 255;
    if (setsockopt(fd, IPPROTO_IPV6, IPV6_BOUND_IF, &index, sizeof(index)) ||
        setsockopt(fd, IPPROTO_IPV6, IPV6_MULTICAST_IF, &index, sizeof(index)) ||
        setsockopt(fd, IPPROTO_IPV6, IPV6_MULTICAST_HOPS, &hops, sizeof(hops)) ||
        bind(fd, (struct sockaddr *)src, sizeof(*src))) { perror("bind assigned address"); return 1; }
    struct icmp6_filter filter;
    ICMP6_FILTER_SETBLOCKALL(&filter);
    ICMP6_FILTER_SETPASS(ND_ROUTER_ADVERT, &filter);
    if (setsockopt(fd, IPPROTO_ICMPV6, ICMP6_FILTER, &filter, sizeof(filter))) {
        perror("router filter"); return 1;
    }
    struct sockaddr_in6 dst = {.sin6_family = AF_INET6, .sin6_len = sizeof(dst), .sin6_scope_id=index};
    inet_pton(AF_INET6,"ff02::2",&dst.sin6_addr);
    struct nd_router_solicit rs = {.nd_rs_type = ND_ROUTER_SOLICIT};
    for (int attempt=0; attempt < 3; attempt++) {
        if (sendto(fd, &rs, sizeof(rs), 0, (struct sockaddr *)&dst, sizeof(dst)) < 0) {
            perror("router solicitation"); return 1;
        }
        fprintf(stderr,"router solicitation sent via pdp_ip0\n");
        struct pollfd pollfd = {.fd = fd, .events = POLLIN};
        if (poll(&pollfd,1,4000) > 0) {
            char pkt[1500];
            ssize_t n=recv(fd,pkt,sizeof(pkt),0);
            if (n >= (ssize_t)sizeof(struct nd_router_advert)) {
                fprintf(stderr,"received IPv6 router advertisement (%zd bytes)\n",n); return 0;
            }
        }
    }
    fprintf(stderr,"no IPv6 router advertisement received\n");
    return 1;
}
