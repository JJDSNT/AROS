/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    CUnit tests for the hop limit and the reachable time that a router
    announces for a link (RFC 4861 section 6.3.4). What is sent on that
    link has the hop limit, unless the socket has its own; what goes
    elsewhere does not. And a neighbour that was heard is probed again
    after the reachable time and 5 s (section 7.3.3), if it is in use.

    The test sends the Router Advertisements itself, router lifetime 0, to
    the interface's own link-local address, and at the end one with the
    defaults, 64 and 30 s. It also answers for the neighbour, fe80::4d54:90,
    and watches the link with the bsdsocket BPF calls.
    Usage:  cunit-net-ndparams6 [IFNAME]  (default eth0). Without an
    interface with a link-local address the tests are skipped.
*/

#define __CONFIG_ROADSHOW__     /* inet_pton() and the bpf_*() calls */
#include "socktest.h"

#include <proto/dos.h>
#include <sys/time.h>
#include <net/if.h>
#include <net/bpf.h>
#include <netinet/in_var.h>
#include <netinet/icmp6.h>

struct Library *SocketBase = NULL;

static const char *ifname = "eth0";
static unsigned ifindex;
static struct in6_addr linklocal, peer;
static int bpf = -1;
static int ready;

#define HOPS    33

#define NEED_IF() do { if (!ready) { CU_PASS("no suitable interface - skipping"); return; } } while (0)

static void sa6(struct sockaddr_in6 *a, const struct in6_addr *addr, unsigned short port, unsigned scope)
{
    bzero(a, sizeof(*a));
    a->sin6_len = sizeof(*a);
    a->sin6_family = AF_INET6;
    a->sin6_addr = *addr;
    a->sin6_port = port;
    a->sin6_scope_id = scope;
}

static int bpf_start(void)
{
    u_int one = 1;

    if ((bpf = bpf_open(0)) < 0)
        return -1;
    if (bpf_ioctl(bpf, BIOCSETIF, (char *)ifname) == 0 && bpf_ioctl(bpf, BIOCIMMEDIATE, (char *)&one) == 0)
        return 0;
    bpf_close(bpf);
    bpf = -1;
    return -1;
}

static void bpf_flush(void)
{
    char buf[BPF_DFLTBUFSIZE];

    while (bpf_read(bpf, buf, sizeof(buf)) > 0)
        ;
}

/* What has been seen since the last look: the hop limit of the last packet of
 * this protocol to the neighbour, or -1; with ns, instead, whether there was
 * a Neighbor Solicitation for it (1, else -1). */
static int look(int proto, int ns)
{
    char buf[BPF_DFLTBUFSIZE];
    long n;
    int r = -1;

    while ((n = bpf_read(bpf, buf, sizeof(buf))) > 0) {
        char *p = buf;

        while (p < buf + n) {
            struct bpf_hdr *h = (struct bpf_hdr *)p;
            const u_char *f = (u_char *)p + h->bh_hdrlen, *ip = f + 14;

            if (h->bh_caplen >= 14 + 40 + 4 && f[12] == 0x86 && f[13] == 0xdd && ip[6] == proto) {
                if (ns) {
                    if (h->bh_caplen >= 14 + 40 + 24 && ip[40] == ND_NEIGHBOR_SOLICIT &&
                            memcmp(ip + 48, &peer, 16) == 0)
                        r = 1;
                } else if (memcmp(ip + 24, &peer, 16) == 0 &&
                           (proto != IPPROTO_ICMPV6 || ip[40] == ICMP6_ECHO_REQUEST))
                    r = ip[7];
            }
            p += BPF_WORDALIGN(h->bh_hdrlen + h->bh_caplen);
        }
    }
    return r;
}

/* An ICMPv6 message from and to our own address, hop limit 255. */
static int nd_send(const void *data, int len)
{
    struct sockaddr_in6 a;
    int s = socket(AF_INET6, SOCK_RAW, IPPROTO_ICMPV6), hops = 255, n = -1;

    sa6(&a, &linklocal, 0, ifindex);
    if (s >= 0 && bind(s, (struct sockaddr *)&a, sizeof(a)) == 0 &&
            setsockopt(s, IPPROTO_IPV6, IPV6_UNICAST_HOPS, &hops, sizeof(hops)) == 0)
        n = sendto(s, (char *)data, len, 0, (struct sockaddr *)&a, sizeof(a));
    if (s >= 0)
        CloseSocket(s);
    Delay(10);
    return n == len ? 0 : -1;
}

/* A Router Advertisement; 0 leaves a value open. */
static int announce(int hops, u_int32_t reachable)
{
    struct nd_router_advert ra;

    bzero(&ra, sizeof(ra));
    ra.nd_ra_type = ND_ROUTER_ADVERT;
    ra.nd_ra_curhoplimit = hops;
    ra.nd_ra_reachable = htonl(reachable);
    return nd_send(&ra, sizeof(ra));
}

/* The neighbour's answer to a solicitation. */
static int answer(void)
{
    struct { struct nd_neighbor_advert na; struct nd_opt_hdr o; u_char mac[6]; } pkt;

    bzero(&pkt, sizeof(pkt));
    pkt.na.nd_na_type = ND_NEIGHBOR_ADVERT;
    pkt.na.nd_na_flags_reserved = ND_NA_FLAG_SOLICITED | ND_NA_FLAG_OVERRIDE;
    pkt.na.nd_na_target = peer;
    pkt.o.nd_opt_type = ND_OPT_TARGET_LINKADDR;
    pkt.o.nd_opt_len = 1;
    pkt.mac[0] = 0x02, pkt.mac[2] = 0x4d, pkt.mac[3] = 0x54, pkt.mac[5] = 0x90;
    return nd_send(&pkt, sizeof(pkt));
}

/* A datagram to the neighbour, from a socket with this hop limit (-1: none). */
static int to_peer(int hops)
{
    struct sockaddr_in6 a;
    int s = socket(AF_INET6, SOCK_DGRAM, 0), n = -1;

    sa6(&a, &peer, htons(9), ifindex);
    if (s >= 0 && (hops < 0 || setsockopt(s, IPPROTO_IPV6, IPV6_UNICAST_HOPS, &hops, sizeof(hops)) == 0))
        n = sendto(s, (char *)"x", 1, 0, (struct sockaddr *)&a, sizeof(a));
    if (s >= 0)
        CloseSocket(s);
    return n == 1 ? 0 : -1;
}

/* The hop limits on the link of UDP, TCP (its SYN) and ICMPv6. */
static void hop_limits(int hop[3])
{
    struct sockaddr_in6 a;
    struct icmp6_hdr echo;
    int s;
    LONG on = 1;

    bpf_flush();
    sa6(&a, &peer, htons(9), ifindex);
    s = socket(AF_INET6, SOCK_STREAM, 0);
    IoctlSocket(s, FIONBIO, (char *)&on);
    connect(s, (struct sockaddr *)&a, sizeof(a));
    Delay(10);
    hop[1] = look(IPPROTO_TCP, 0);
    CloseSocket(s);
    CU_ASSERT_EQUAL(to_peer(-1), 0);
    Delay(10);
    hop[0] = look(IPPROTO_UDP, 0);
    a.sin6_port = 0;
    bzero(&echo, sizeof(echo));
    echo.icmp6_type = ICMP6_ECHO_REQUEST;
    s = socket(AF_INET6, SOCK_RAW, IPPROTO_ICMPV6);
    CU_ASSERT_EQUAL(sendto(s, (char *)&echo, sizeof(echo), 0, (struct sockaddr *)&a, sizeof(a)), (int)sizeof(echo));
    Delay(10);
    hop[2] = look(IPPROTO_ICMPV6, 0);
    CloseSocket(s);
}

/* The hop limit a datagram to ::1 arrives with. */
static int loop_hops(void)
{
    struct sockaddr_in6 a;
    struct in6_addr one;
    socklen_t l = sizeof(a);
    struct msghdr m;
    struct iovec iov;
    struct cmsghdr *c;
    char data[4], control[128];
    int r = socket(AF_INET6, SOCK_DGRAM, 0), on = 1, hops = -1;

    bzero(&one, sizeof(one));
    one.s6_addr[15] = 1;
    sa6(&a, &one, 0, 0);
    if (r >= 0 && bind(r, (struct sockaddr *)&a, sizeof(a)) == 0 && getsockname(r, (struct sockaddr *)&a, &l) == 0 &&
            setsockopt(r, IPPROTO_IPV6, IPV6_RECVHOPLIMIT, &on, sizeof(on)) == 0 &&
            sendto(r, (char *)"x", 1, 0, (struct sockaddr *)&a, sizeof(a)) == 1 && sock_wait(r, 0, 2) > 0) {
        bzero(&m, sizeof(m));
        iov.iov_base = data;
        iov.iov_len = sizeof(data);
        m.msg_iov = &iov;
        m.msg_iovlen = 1;
        m.msg_control = control;
        m.msg_controllen = sizeof(control);
        if (recvmsg(r, &m, 0) == 1)
            for (c = CMSG_FIRSTHDR(&m); c != NULL; c = CMSG_NXTHDR(&m, c))
                if (c->cmsg_level == IPPROTO_IPV6 && c->cmsg_type == IPV6_HOPLIMIT)
                    memcpy(&hops, CMSG_DATA(c), sizeof(hops));
    }
    if (r >= 0)
        CloseSocket(r);
    return hops;
}

int init_suite(void) { return SocketBase != NULL ? 0 : -1; }
int clean_suite(void) { return 0; }

/* The neighbour is there: its packets are seen on the link. */
static int resolve(void)
{
    return to_peer(-1) == 0 && answer() == 0;
}

void testNDPARAMS6_HOPLIMIT(void)
{
    int hop[3];

    NEED_IF();
    CU_ASSERT_FATAL(resolve());
    hop_limits(hop);
    printf("\n    UDP, TCP, ICMPv6: %d %d %d", hop[0], hop[1], hop[2]);
    CU_ASSERT(hop[0] == 64 && hop[1] == 64 && hop[2] == 64);
    CU_ASSERT_EQUAL(announce(HOPS, 0), 0);
    hop_limits(hop);
    printf(", %d %d %d with %d announced", hop[0], hop[1], hop[2], HOPS);
    CU_ASSERT(hop[0] == HOPS && hop[1] == HOPS && hop[2] == HOPS);
    /* 0 says nothing about it */
    CU_ASSERT_EQUAL(announce(0, 0), 0);
    hop_limits(hop);
    CU_ASSERT(hop[0] == HOPS && hop[1] == HOPS && hop[2] == HOPS);
    /* the socket's own */
    bpf_flush();
    CU_ASSERT_EQUAL(to_peer(7), 0);
    Delay(10);
    CU_ASSERT_EQUAL(look(IPPROTO_UDP, 0), 7);
    CU_ASSERT_EQUAL(announce(64, 0), 0);
    hop_limits(hop);
    printf(", then %d %d %d\n", hop[0], hop[1], hop[2]);
    CU_ASSERT(hop[0] == 64 && hop[1] == 64 && hop[2] == 64);
}

void testNDPARAMS6_ELSEWHERE(void)
{
    int before, with;

    NEED_IF();
    before = loop_hops();
    CU_ASSERT_EQUAL(announce(HOPS, 0), 0);
    with = loop_hops();
    CU_ASSERT_EQUAL(announce(64, 0), 0);
    printf("\n    to ::1: %d, with %d announced on %s: %d\n", before, HOPS, ifname, with);
    CU_ASSERT_EQUAL(before, 64);
    CU_ASSERT_EQUAL(with, 64);
}

/* 3 s announced: probed 8 s after it was heard, not 35 s. */
void testNDPARAMS6_REACHABLE(void)
{
    struct timeval t0, t;
    int i, at = -1;

    NEED_IF();
    CU_ASSERT_EQUAL(announce(0, 3000), 0);
    CU_ASSERT_FATAL(resolve());
    bpf_flush();
    gettimeofday(&t0, NULL);
    for (i = 0; i < 65 && at < 0; i++) {
        to_peer(-1);
        Delay(10);
        if (look(IPPROTO_ICMPV6, 1) == 1) {
            gettimeofday(&t, NULL);
            at = (t.tv_sec - t0.tv_sec) * 10 + (t.tv_usec - t0.tv_usec) / 100000;
        }
    }
    CU_ASSERT_EQUAL(announce(0, 30000), 0);
    if (at < 0)
        printf("\n    not probed within 13 s\n");
    else
        printf("\n    probed after %d.%d s\n", at / 10, at % 10);
    CU_ASSERT(at >= 50 && at <= 110);
}

static int setup(void)
{
    struct in6_ifreq req[16];
    struct in6_ifconf ifc;
    struct ifreq ifr;
    int s = socket(AF_INET6, SOCK_DGRAM, 0), i, t, found = 0;

    if (s < 0)
        return 0;
    inet_pton(AF_INET6, "fe80::4d54:90", &peer);
    bzero(&ifr, sizeof(ifr));
    snprintf(ifr.ifr_name, sizeof(ifr.ifr_name), "%s", ifname);
    if (IoctlSocket(s, SIOCGIFINDEX, (char *)&ifr) == 0)
        ifindex = (unsigned short)ifr.ifr_index;
    /* its link-local address, once it has been tested */
    for (t = 0; ifindex != 0 && t < 100 && !found; t++) {
        bzero(req, sizeof(req));
        bzero(&ifc, sizeof(ifc));
        ifc.ifc6_len = sizeof(req);
        ifc.ifc6_req = req;
        if (IoctlSocket(s, SIOCGLIFADDR, (char *)&ifc) != 0)
            break;
        for (i = 0; i < (int)(ifc.ifc6_len / sizeof(req[0])); i++) {
            struct in6_ifreq f = req[i];

            if (strcmp(f.ifr_name, ifname) == 0 &&
                    IN6_IS_ADDR_LINKLOCAL(&req[i].ifr_ifru.ifru_addr.sin6_addr) &&
                    IoctlSocket(s, SIOCGIFAFLAG_IN6, (char *)&f) == 0 &&
                    !(f.ifr_ifru.ifru_flags6 & IN6_IFF_TENTATIVE)) {
                linklocal = req[i].ifr_ifru.ifru_addr.sin6_addr;
                found = 1;
            }
        }
        if (!found)
            Delay(10);
    }
    CloseSocket(s);
    return found && bpf_start() == 0;
}

int main(int argc, char **argv)
{
    CU_pSuite p;

    if (argc > 1)
        ifname = argv[1];
    SocketBase = OpenLibrary("bsdsocket.library", 4);
    if (SocketBase == NULL) {
        printf("bsdsocket.library not available - skipping NDPARAMS6 tests\n");
        return 0;
    }
    if (st_skip_program("cunit-net-ndparams6", ST_V6)) {
        CloseLibrary(SocketBase);
        return 0;
    }
    ready = setup();

    if (CU_initialize_registry() != CUE_SUCCESS) {
        CloseLibrary(SocketBase);
        return CU_get_error();
    }
    p = CU_add_suite("NDPARAMS6_Suite", init_suite, clean_suite);
    if (p == NULL ||
        !CU_add_test(p, "the hop limit a router announces is used on its link", testNDPARAMS6_HOPLIMIT) ||
        !CU_add_test(p, "and nowhere else", testNDPARAMS6_ELSEWHERE) ||
        !CU_add_test(p, "a neighbour is probed after the reachable time announced", testNDPARAMS6_REACHABLE))
    {
        CU_cleanup_registry();
        CloseLibrary(SocketBase);
        return CU_get_error();
    }
    CU_basic_set_mode(CU_BRM_VERBOSE);
    CU_basic_run_tests();
    CU_basic_set_mode(CU_BRM_SILENT);
    CU_automated_package_name_set("NetUnitTests");
    CU_set_output_filename("Net-NDPARAMS6");
    CU_automated_enable_junit_xml(CU_TRUE);
    CU_automated_run_tests();
    CU_cleanup_registry();
    if (bpf >= 0)
        bpf_close(bpf);
    CloseLibrary(SocketBase);
    return CU_get_error();
}
