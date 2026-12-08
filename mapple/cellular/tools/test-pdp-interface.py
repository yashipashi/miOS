#!/usr/bin/env python3
"""Compile the BSD interface routines against host route/address objects and inject failures."""
from pathlib import Path
import subprocess
import tempfile

project = Path(__file__).resolve().parents[3]
source = (project / "kernel/mediatek/common/bsd/dev/mt6855_ccmni.c").read_text()


def routine(name):
    start = source.index("\n" + name + "(")
    return source[source.rindex("\nstatic ", 0, start) + 1:source.index("\n}", start) + 3]


headers = r'''
#include <assert.h>
#include <errno.h>
#include <net/if.h>
#include <net/route.h>
#include <netinet/in.h>
#include <netinet/in_var.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/sockio.h>

typedef int socket_t, ifnet_t, errno_t;
typedef void *thread_t;
typedef struct address {
    struct sockaddr *ifa_addr;
    int ifa_debug, refs;
    bool active;
} *ifaddr_t;
struct rtentry {
    int rt_flags, rt_ifp, refs;
    ifaddr_t rt_ifa;
    struct sockaddr *rt_gateway;
};
#define IFD_NOTREADY 1
#define RTF_CONDEMNED 0x2000000
#define TRUE 1
#define RT_LOCK(r) assert((r) != NULL && routing_lock)
#define RT_UNLOCK(r) RT_LOCK(r)
#define IFA_LOCK(i) assert((i) != NULL)
#define IFA_UNLOCK(i) IFA_LOCK(i)
#define IFA_ADDREF_LOCKED(i) ((i)->refs++)
static int routing_lock, *rnh_lock = &routing_lock, pdp_config_lock, md_event_lock, md_mode = 2;
static void *rt_tables[AF_MAX] = {[AF_INET] = &routing_lock};
static struct {
    uint64_t ifups;
} wds_link;
static struct {
    int ifp;
    uint32_t addr;
} dp = {.ifp = 9};
static int start_error, attach_error, socket_error, address_error, route_error, flags_error, list_error;
static uint32_t deletion_error_address;
static int selected_interface;
static int flags, adds, deletes, issued_deletes, notices, na, nr, token;
static ifaddr_t replace_before_delete;
static struct address aliases[32];
static struct rtentry routes[32], *active_route;
static struct sockaddr_in addresses[32], gateways[32];
static struct sockaddr_in6 ipv6;
static struct address ipv6_alias = {.ifa_addr = (struct sockaddr *)&ipv6};
static ifaddr_t lookup(uint32_t);
static unsigned ifnet_index(ifnet_t interface) {
    return (unsigned)interface;
}
static ifaddr_t ifa_ifwithaddr_scoped(struct sockaddr *addr, unsigned scope) {
    assert(scope == (unsigned)dp.ifp);
    ifaddr_t alias = lookup(((struct sockaddr_in *)addr)->sin_addr.s_addr);
    if (alias) alias->refs++;
    return alias;
}
static thread_t current_thread(void) {
    return &token;
}
static int dpmaif_start(void) {
    return start_error;
}
static int pdp_attach(void) {
    return attach_error;
}
enum { IFNET_FAMILY_CELLULAR = 15 };
typedef int (*plumber_t)(ifnet_t, int);
static plumber_t plumbers[AF_MAX];
static int failed_family, publish_error, publications, attached_protocols;
static int pdp_attach_ip(ifnet_t interface, int family) {
    assert(interface == dp.ifp && (family == PF_INET || family == PF_INET6));
    attached_protocols++;
    return 0;
}
static int proto_register_plumber(int family, int interface_family, plumber_t attach, void *detach) {
    assert(interface_family == IFNET_FAMILY_CELLULAR && attach && !detach);
    if (family == failed_family) return ENOMEM;
    if (plumbers[family]) return EEXIST;
    plumbers[family] = attach;
    return 0;
}
static int ifnet_attach(ifnet_t interface, void *link_address) {
    assert(interface == dp.ifp && !link_address);
    publications++;
    if (publish_error) return publish_error;
    /* A listener of XNU's KEV_DL_IF_ATTACHED can plumb either family
     * before ifnet_attach hands control back to the cellular driver. */
    assert(plumbers[PF_INET] && plumbers[PF_INET6]);
    assert(!plumbers[PF_INET](interface, PF_INET));
    assert(!plumbers[PF_INET6](interface, PF_INET6));
    return 0;
}
static void lck_mtx_lock(int *p) {
    assert((*p)++ == 0);
}
static void lck_mtx_unlock(int *p) {
    assert(--(*p) == 0);
}
static int sock_socket(int family, int type, int proto, void *a, void *b, int *so) {
    assert(family == PF_INET && type == SOCK_DGRAM && !proto && !a && !b);
    *so = 1;
    return socket_error;
}
static void sock_close(int so) {
    assert(so == 1);
}
static void ifaddr_release(ifaddr_t p) {
    assert(--p->refs >= 0);
}
static int ifnet_flags(ifnet_t i) {
    assert(i == dp.ifp);
    return flags;
}
static int ifnet_set_flags(ifnet_t i, int value, unsigned mask) {
    assert(i == dp.ifp);
    if (!flags_error) flags = (flags & ~mask) | (value & mask);
    return flags_error;
}
static void rtfree(struct rtentry *r) {
    assert(--r->refs >= 0);
}
static void rtfree_locked(struct rtentry *r) {
    assert(routing_lock);
    rtfree(r);
}
static struct rtentry *rt_lookup_coarse(int exact, struct sockaddr *dst, struct sockaddr *mask, void *table) {
    assert(exact && dst->sa_family == AF_INET && mask && table && routing_lock);
    if (active_route) active_route->refs++;
    return active_route;
}
static void rt_missmsg(int cmd, struct rt_addrinfo *info, int f, int e) {
    assert((cmd == RTM_ADD || cmd == RTM_DELETE) && info->rti_info[RTAX_GATEWAY] && f && !e && !routing_lock);
    notices++;
}
static int ifnet_get_address_list(ifnet_t i, ifaddr_t **out) {
    static ifaddr_t list[33];
    int n = 0;
    assert(i == dp.ifp);
    *out = NULL;
    if (list_error) return list_error;
    for (int j = 0; j < na; j++)
        if (aliases[j].active) list[n++] = &aliases[j];
    if (ipv6_alias.active) list[n++] = &ipv6_alias;
    if (!n) return ENXIO;
    list[n] = NULL;
    *out = list;
    return 0;
}
static void ifnet_free_address_list(ifaddr_t *list) {
    assert(list);
}
static sa_family_t ifaddr_address_family(ifaddr_t alias) {
    return alias->ifa_addr->sa_family;
}
static int ifaddr_address(ifaddr_t alias, struct sockaddr *out, size_t size) {
    assert(alias->ifa_addr->sa_len <= size);
    memcpy(out, alias->ifa_addr, alias->ifa_addr->sa_len);
    return 0;
}
static int sock_ioctl(int, unsigned long, void *);
static int rtrequest_locked(int, struct sockaddr *, struct sockaddr *, struct sockaddr *, int,
                            struct rtentry **);
'''

mocks_and_cases = r'''
static ifaddr_t lookup(uint32_t ip) {
    for (int j = 0; j < na; j++)
        if (aliases[j].active && addresses[j].sin_addr.s_addr == ip) return &aliases[j];
    return NULL;
}
static ifaddr_t add_alias(uint32_t ip) {
    int j = na++;
    assert(na < 32);
    sin_set(&addresses[j], ip);
    aliases[j] = (struct address){.ifa_addr = (struct sockaddr *)&addresses[j], .active = true};
    return &aliases[j];
}
static struct rtentry *add_route(uint32_t ip, int ifp, ifaddr_t ifaddr) {
    int j = nr++;
    assert(nr < 32 && !active_route);
    sin_set(&gateways[j], ip);
    routes[j] = (struct rtentry){.rt_flags = RTF_UP | RTF_STATIC,
                                 .rt_ifp = ifp,
                                 .rt_ifa = ifaddr,
                                 .rt_gateway = (struct sockaddr *)&gateways[j]};
    return active_route = &routes[j];
}
static void remove_route(void) {
    assert(active_route);
    active_route->rt_flags = RTF_CONDEMNED;
    active_route = NULL;
}
static int rtrequest_locked(int cmd, struct sockaddr *dst, struct sockaddr *gw, struct sockaddr *mask, int f,
                            struct rtentry **record) {
    assert(routing_lock && dst && mask && f);
    if (cmd == RTM_ADD) {
        assert(!active_route && record);
        adds++;
        if (route_error) return route_error;
        uint32_t ip = ((struct sockaddr_in *)gw)->sin_addr.s_addr;
        *record = add_route(ip, selected_interface, lookup(ip));
        (*record)->refs++;
        return 0;
    }
    assert(cmd == RTM_DELETE && active_route && !gw && !record);
    deletes++;
    remove_route();
    return 0;
}
static int sock_ioctl(int so, unsigned long op, void *p) {
    struct ifreq *ifr = p;
    uint32_t ip = ((struct sockaddr_in *)&ifr->ifr_addr)->sin_addr.s_addr;
    ifaddr_t alias = lookup(ip);
    assert(so == 1 && !strcmp(ifr->ifr_name, "pdp_ip0"));
    if (op == SIOCAIFADDR) {
        if (address_error) return address_error;
        if (!alias) {
            alias = add_alias(ip);
            alias->ifa_debug |= IFD_NOTREADY;
        }
        int e = pdp_ioctl(dp.ifp, SIOCSIFADDR, alias);
        alias->ifa_debug &= ~IFD_NOTREADY;
        return e;
    }
    assert(op == SIOCDIFADDR);
    issued_deletes++;
    if (ip == deletion_error_address) return EBUSY;
    if (replace_before_delete) {
        assert(alias == replace_before_delete);
        alias->active = false;
        alias = add_alias(ip);
        replace_before_delete = NULL;
    }
    if (!alias) return EADDRNOTAVAIL;
    int e = pdp_ioctl(dp.ifp, SIOCDIFADDR, alias);
    if (!e) alias->active = false;
    return e;
}
static int cases;
static void reset(void) {
    assert(!pdp_config_lock && !md_event_lock && !routing_lock && !pdp_address_io.thread);
    for (int i = 0; i < nr; i++)
        assert(!routes[i].refs);
    for (int i = 0; i < na; i++)
        assert(!aliases[i].refs);
    assert(!dp.addr && !pdp_config.route && !pdp_config.ifaddr);
    na = nr = flags = adds = deletes = notices = issued_deletes = 0;
    active_route = NULL;
    ipv6_alias.active = false;
    ipv6 = (struct sockaddr_in6){.sin6_len = sizeof(ipv6), .sin6_family = AF_INET6};
    md_mode = 2;
    start_error = attach_error = socket_error = address_error = route_error = flags_error = list_error = 0;
    deletion_error_address = 0;
    selected_interface = dp.ifp;
    cases++;
}
static const uint32_t a = 0x0100000a, b = 0x0200000a; /* 10.0.0.1 and 10.0.0.2 on the Mac host */
#define START(ip) assert(pdp_configure(ip, true, &generation) == 0 && generation && dp.addr == ip)
#define STOP(ip) assert(!pdp_unconfigure_expected(ip, generation, wds_link.ifups))
int main(void) {
    uint64_t generation, old;
    struct rtentry *foreign;
    ifaddr_t original;
    failed_family = PF_INET6;
    assert(pdp_publish_interface(dp.ifp) == ENOMEM && !publications);
    failed_family = PF_INET;
    assert(pdp_publish_interface(dp.ifp) == ENOMEM && !publications);
    failed_family = 0;
    publish_error = ENXIO;
    assert(pdp_publish_interface(dp.ifp) == ENXIO && publications == 1 && !attached_protocols);
    publish_error = 0;
    assert(!pdp_publish_interface(dp.ifp) && publications == 2 && attached_protocols == 2);
    puts("4 interface attachment scenarios passed");
    /* Failures before a usable BSD address exists. */
    reset();
    md_mode = 1;
    assert(pdp_configure(a, true, &generation) == ENXIO && !generation);
    reset();
    start_error = EIO;
    assert(pdp_configure(a, true, &generation) == EIO && !dp.addr);
    reset();
    attach_error = ENOMEM;
    assert(pdp_configure(a, true, &generation) == ENOMEM && !dp.addr);
    reset();
    socket_error = ENOBUFS;
    assert(pdp_configure(a, true, &generation) == ENOBUFS && !dp.addr);
    reset();
    address_error = EEXIST;
    assert(pdp_configure(a, true, &generation) == EEXIST && !adds && !issued_deletes);

    /* Setup rollback distinguishes new resources from existing ones. */
    reset();
    route_error = ENETUNREACH;
    assert(pdp_configure(a, true, &generation) == ENETUNREACH && !lookup(a) && !flags);
    reset();
    original = add_alias(a);
    route_error = EACCES;
    assert(pdp_configure(a, true, &generation) == EACCES && lookup(a) == original && !issued_deletes);
    reset();
    flags_error = EINVAL;
    assert(pdp_configure(a, true, &generation) == EINVAL && adds == 1 && deletes == 1 && !active_route &&
           !lookup(a) && !flags);
    reset();
    foreign = add_route(b, 5, NULL);
    flags_error = EINVAL;
    assert(pdp_configure(a, true, &generation) == EINVAL && active_route == foreign && !deletes &&
           !lookup(a));

    /* Confirmed release is idempotent and preserves replaced routes and addresses. */
    reset();
    START(a);
    assert(flags == (IFF_UP | IFF_RUNNING) && active_route && notices == 1);
    STOP(a);
    STOP(a);
    assert(!active_route && !lookup(a) && !flags && notices == 2 && issued_deletes == 1);
    reset();
    foreign = add_route(b, 5, NULL);
    START(a);
    STOP(a);
    assert(active_route == foreign && !adds && !deletes && !flags);
    reset();
    START(a);
    remove_route();
    foreign = add_route(a, dp.ifp, lookup(a));
    STOP(a);
    assert(active_route == foreign && !deletes && !flags);
    reset();
    START(a);
    foreign = active_route;
    foreign->rt_ifp = 5;
    STOP(a);
    assert(active_route == foreign && !deletes);
    reset();
    START(a);
    foreign = active_route;
    ((struct sockaddr_in *)foreign->rt_gateway)->sin_addr.s_addr = b;
    STOP(a);
    assert(active_route == foreign && !deletes);
    reset();
    original = add_alias(a);
    START(a);
    STOP(a);
    assert(lookup(a) == original && !issued_deletes && flags);
    reset();
    START(a);
    replace_before_delete = lookup(a);
    STOP(a);
    assert(lookup(a) && flags && !active_route);

    /* A stale release cannot affect later BSD or radio configurations. */
    reset();
    START(a);
    old = generation;
    START(a);
    assert(generation != old);
    assert(!pdp_unconfigure_expected(a, old, wds_link.ifups) && lookup(a) && active_route && flags);
    STOP(a);
    reset();
    START(a);
    old = generation;
    START(b);
    assert(!lookup(a) && lookup(b) && active_route->rt_ifa == lookup(b));
    assert(!pdp_unconfigure_expected(a, old, wds_link.ifups) && dp.addr == b);
    STOP(b);
    reset();
    START(a);
    old = generation;
    deletion_error_address = a;
    assert(pdp_configure(b, true, &generation) == EBUSY && !generation && lookup(a) && !lookup(b) &&
           active_route->rt_ifa == lookup(a));
    deletion_error_address = 0;
    generation = old;
    STOP(a);
    reset();
    selected_interface = 4;
    assert(pdp_configure(a, true, &generation) == EADDRNOTAVAIL && !active_route && !lookup(a) && !flags);
    reset();
    START(a);
    old = wds_link.ifups++;
    assert(!pdp_unconfigure_expected(a, generation, old) && lookup(a) && flags);
    STOP(a);
    reset();
    START(a);
    flags_error = EINVAL;
    old = generation;
    assert(pdp_configure(b, true, &generation) == EINVAL && lookup(a) && !lookup(b) &&
           active_route->rt_ifa == lookup(a));
    generation = old;
    flags_error = 0;
    STOP(a);

    /* Other usable addresses keep the link running. */
    reset();
    START(a);
    add_alias(b);
    STOP(a);
    assert(!lookup(a) && lookup(b) && flags);
    reset();
    START(a);
    ipv6_alias.active = true;
    ipv6.sin6_addr.s6_addr[0] = 0x20;
    STOP(a);
    assert(!lookup(a) && !active_route && flags);
    reset();
    START(a);
    ipv6_alias.active = true;
    ipv6.sin6_addr.s6_addr[0] = 0xfe;
    ipv6.sin6_addr.s6_addr[1] = 0x80;
    STOP(a);
    assert(!lookup(a) && !active_route && !flags);

    /* Retry local failures without touching the radio. */
    reset();
    START(a);
    socket_error = ENOBUFS;
    assert(pdp_unconfigure_expected(a, generation, wds_link.ifups) == ENOBUFS && active_route && lookup(a));
    socket_error = 0;
    STOP(a);
    reset();
    START(a);
    list_error = ENOMEM;
    assert(pdp_unconfigure_expected(a, generation, wds_link.ifups) == ENOMEM && !active_route && !lookup(a) &&
           flags);
    list_error = 0;
    STOP(a);
    reset();
    assert(!pdp_configure(a, false, &generation) && !active_route && lookup(a) && flags);
    STOP(a);
    reset();
    printf("%d cellular interface scenarios passed\n", cases - 1);
    return 0;
}
'''

# Compile the actual driver callbacks (including the ifaddr identity check),
# with host implementations only for the surrounding XNU and modem operations.
state = source[source.index("/* These references identify"):source.index("/* register windows:")]
functions = ("pdp_publish_interface", "pdp_matches_ipv4", "pdp_ioctl", "sin_set", "pdp_default_route",
             "pdp_remove_address", "pdp_configure", "pdp_down_if_idle", "pdp_unconfigure_expected")
with tempfile.TemporaryDirectory() as work:
    work = Path(work)
    code = work / "test.c"
    code.write_text("\n".join([headers, state, *(routine(f) for f in functions), mocks_and_cases]))
    exe = work / "test"
    subprocess.run(["cc", "-std=gnu11", "-Wall", "-Wextra", "-Werror", str(code), "-o", str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
