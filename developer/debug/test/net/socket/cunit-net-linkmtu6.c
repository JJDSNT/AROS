/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    CUnit tests for the MTU a router announces for a link (RFC 4861 section
    6.3.4): IPv6 sends nothing larger there, and TCP over IPv6 asks for no
    more; the interface's own MTU, which is IPv4's too, stays as it was, and
    a larger one announced later counts again.

    The test sends the Router Advertisements itself, router lifetime 0, to
    the interface's own link-local address, and at the end one with the
    interface's MTU.
    Usage:  cunit-net-linkmtu6 [IFNAME]  (default eth0). Without an interface
    with a link-local address the tests are skipped.
*/

#define __CONFIG_ROADSHOW__     /* inet_pton() */
#include "socktest.h"

#include <proto/dos.h>
#include <net/if.h>
#include <netinet/in_var.h>
#include <netinet/icmp6.h>

struct Library *SocketBase = NULL;

static const char *ifname = "eth0";
static unsigned ifindex;
static int mtu;                 /* the interface's */
static struct in6_addr linklocal;
static int ready;

#define LINKMTU 1400

#define NEED_IF() do { if (!ready) { CU_PASS("no suitable interface - skipping"); return; } } while (0)

static void sa6(struct sockaddr_in6 *a, const struct in6_addr *addr, unsigned short port, unsigned scope)
{
    bzero(a, sizeof(*a));
    a->sin6_len = sizeof(*a);
    a->sin6_family = AF_INET6;
    if (addr)
        a->sin6_addr = *addr;
    a->sin6_port = port;
    a->sin6_scope_id = scope;
}

static int get_mtu(void)
{
    struct ifreq ifr;
    int s = socket(AF_INET6, SOCK_DGRAM, 0), r;

    bzero(&ifr, sizeof(ifr));
    strncpy(ifr.ifr_name, ifname, sizeof(ifr.ifr_name) - 1);
    r = IoctlSocket(s, SIOCGIFMTU, (char *)&ifr) == 0 ? ifr.ifr_mtu : -1;
    CloseSocket(s);
    return r;
}

/* A Router Advertisement with an MTU option. */
static int announce(u_int32_t value)
{
    struct { struct nd_router_advert ra; struct nd_opt_mtu o; } pkt;
    struct sockaddr_in6 a;
    int s = socket(AF_INET6, SOCK_RAW, IPPROTO_ICMPV6), hops = 255, n = -1;

    bzero(&pkt, sizeof(pkt));
    pkt.ra.nd_ra_type = ND_ROUTER_ADVERT;
    pkt.o.nd_opt_mtu_type = ND_OPT_MTU;
    pkt.o.nd_opt_mtu_len = 1;
    pkt.o.nd_opt_mtu_mtu = htonl(value);
    sa6(&a, &linklocal, 0, ifindex);
    if (s >= 0 && bind(s, (struct sockaddr *)&a, sizeof(a)) == 0 &&
            setsockopt(s, IPPROTO_IPV6, IPV6_UNICAST_HOPS, &hops, sizeof(hops)) == 0)
        n = sendto(s, (char *)&pkt, sizeof(pkt), 0, (struct sockaddr *)&a, sizeof(a));
    if (s >= 0)
        CloseSocket(s);
    Delay(25);
    return n == (int)sizeof(pkt) ? 0 : -1;
}

/* A UDP socket connected to a neighbour that is not there. */
static int to_link(void)
{
    struct sockaddr_in6 a;
    int s = socket(AF_INET6, SOCK_DGRAM, 0);

    sa6(&a, NULL, htons(9), ifindex);
    inet_pton(AF_INET6, "fe80::4d54:99", &a.sin6_addr);
    if (s >= 0 && connect(s, (struct sockaddr *)&a, sizeof(a)) != 0) {
        CloseSocket(s);
        s = -1;
    }
    return s;
}

static int path_mtu(void)
{
    struct ip6_mtuinfo mi;
    socklen_t len = sizeof(mi);
    int s = to_link(), r = -1;

    if (s < 0)
        return -1;
    bzero(&mi, sizeof(mi));
    if (getsockopt(s, IPPROTO_IPV6, IPV6_PATHMTU, &mi, &len) == 0)
        r = mi.ip6m_mtu;
    CloseSocket(s);
    return r;
}

/* The errno of sending a packet of this size, whole; 0 when it is sent. */
static int send_whole(int size)
{
    static char data[2048];
    int s = to_link(), on = 1, r = -1;

    if (s < 0)
        return -1;
    if (setsockopt(s, IPPROTO_IPV6, IPV6_DONTFRAG, &on, sizeof(on)) == 0)
        r = send(s, data, size - 48, 0) == size - 48 ? 0 : Errno();
    CloseSocket(s);
    return r;
}

/* Connect to [addr]:port%scope from a listener on [::]; *client_mss and
 * *server_mss get both ends' TCP_MAXSEG. */
static int pair_mss(const struct in6_addr *addr, unsigned scope, int *client_mss, int *server_mss)
{
    struct sockaddr_in6 a;
    socklen_t len = sizeof(a);
    int l = socket(AF_INET6, SOCK_STREAM, 0), c = -1, s = -1, r = -1;

    if (l < 0)
        return -1;
    sa6(&a, NULL, 0, 0);
    if (bind(l, (struct sockaddr *)&a, sizeof(a)) == 0 && listen(l, 1) == 0 &&
            getsockname(l, (struct sockaddr *)&a, &len) == 0) {
        unsigned short port = a.sin6_port;
        c = socket(AF_INET6, SOCK_STREAM, 0);
        sa6(&a, addr, port, scope);
        if (c >= 0 && connect(c, (struct sockaddr *)&a, sizeof(a)) == 0 && sock_wait(l, 0, 2) > 0 &&
                (s = accept(l, NULL, NULL)) >= 0) {
            socklen_t ol = sizeof(int);
            r = getsockopt(c, IPPROTO_TCP, TCP_MAXSEG, client_mss, &ol);
            ol = sizeof(int);
            if (r == 0)
                r = getsockopt(s, IPPROTO_TCP, TCP_MAXSEG, server_mss, &ol);
        }
    }
    if (s >= 0)
        CloseSocket(s);
    if (c >= 0)
        CloseSocket(c);
    CloseSocket(l);
    return r;
}

int init_suite(void) { return SocketBase != NULL ? 0 : -1; }
int clean_suite(void) { return 0; }

/* The path MTU over the link is the one announced, and follows it back up;
 * the interface's does not change. */
void testLINKMTU6_ANNOUNCED(void)
{
    int down, up;

    NEED_IF();
    CU_ASSERT_EQUAL(path_mtu(), mtu);
    CU_ASSERT_EQUAL(announce(LINKMTU), 0);
    down = path_mtu();
    CU_ASSERT_EQUAL(get_mtu(), mtu);
    CU_ASSERT_EQUAL(announce(mtu), 0);
    up = path_mtu();
    printf("\n    %s, MTU %d: path MTU %d with %d announced, then %d\n", ifname, mtu, down, LINKMTU, up);
    CU_ASSERT_EQUAL(down, LINKMTU);
    CU_ASSERT_EQUAL(up, mtu);
}

/* A packet that may not be fragmented is sent up to that size. */
void testLINKMTU6_SENT(void)
{
    NEED_IF();
    CU_ASSERT_EQUAL(send_whole(LINKMTU + 1), 0);
    CU_ASSERT_EQUAL(announce(LINKMTU), 0);
    CU_ASSERT_EQUAL(send_whole(LINKMTU), 0);
    CU_ASSERT_EQUAL(send_whole(LINKMTU + 1), EMSGSIZE);
    CU_ASSERT_EQUAL(announce(mtu), 0);
}

/* TCP's segments fit, at both ends (60 bytes of headers). */
void testLINKMTU6_TCP(void)
{
    int cm = 0, sm = 0;

    NEED_IF();
    CU_ASSERT_EQUAL(announce(LINKMTU), 0);
    CU_ASSERT_EQUAL(pair_mss(&linklocal, ifindex, &cm, &sm), 0);
    printf("\n    MSS %d and %d with %d announced", cm, sm, LINKMTU);
    CU_ASSERT(cm > 1000 && cm <= LINKMTU - 60);
    CU_ASSERT(sm > 1000 && sm <= LINKMTU - 60);
    CU_ASSERT_EQUAL(announce(mtu), 0);
    CU_ASSERT_EQUAL(pair_mss(&linklocal, ifindex, &cm, &sm), 0);
    printf(", %d and %d with %d\n", cm, sm, mtu);
    CU_ASSERT(cm > LINKMTU - 60 && sm > LINKMTU - 60);
}

/* Less than IPv6 asks of a link, or more than the interface takes: ignored. */
void testLINKMTU6_REFUSED(void)
{
    NEED_IF();
    CU_ASSERT_EQUAL(announce(1279), 0);
    CU_ASSERT_EQUAL(path_mtu(), mtu);
    CU_ASSERT_EQUAL(announce(mtu + 1), 0);
    CU_ASSERT_EQUAL(path_mtu(), mtu);
}

static int setup(void)
{
    struct in6_ifreq req[16];
    struct in6_ifconf ifc;
    struct ifreq ifr;
    int s = socket(AF_INET6, SOCK_DGRAM, 0), i, t, found = 0;

    if (s < 0)
        return 0;
    bzero(&ifr, sizeof(ifr));
    strncpy(ifr.ifr_name, ifname, sizeof(ifr.ifr_name) - 1);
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
    mtu = get_mtu();
    return found && mtu > LINKMTU && mtu <= 2000;
}

int main(int argc, char **argv)
{
    CU_pSuite p;

    if (argc > 1)
        ifname = argv[1];
    SocketBase = OpenLibrary("bsdsocket.library", 3);
    if (SocketBase == NULL) {
        printf("bsdsocket.library not available - skipping LINKMTU6 tests\n");
        return 0;
    }
    if (st_skip_program("cunit-net-linkmtu6", ST_V6)) {
        CloseLibrary(SocketBase);
        return 0;
    }
    ready = setup();

    if (CU_initialize_registry() != CUE_SUCCESS) {
        CloseLibrary(SocketBase);
        return CU_get_error();
    }
    p = CU_add_suite("LINKMTU6_Suite", init_suite, clean_suite);
    if (p == NULL ||
        !CU_add_test(p, "the MTU a router announces is the link's for IPv6 alone", testLINKMTU6_ANNOUNCED) ||
        !CU_add_test(p, "nothing larger is sent whole", testLINKMTU6_SENT) ||
        !CU_add_test(p, "TCP's segments fit", testLINKMTU6_TCP) ||
        !CU_add_test(p, "an MTU out of range is ignored", testLINKMTU6_REFUSED))
    {
        CU_cleanup_registry();
        CloseLibrary(SocketBase);
        return CU_get_error();
    }
    CU_basic_set_mode(CU_BRM_VERBOSE);
    CU_basic_run_tests();
    CU_basic_set_mode(CU_BRM_SILENT);
    CU_automated_package_name_set("NetUnitTests");
    CU_set_output_filename("Net-LINKMTU6");
    CU_automated_enable_junit_xml(CU_TRUE);
    CU_automated_run_tests();
    CU_cleanup_registry();
    CloseLibrary(SocketBase);
    return CU_get_error();
}
