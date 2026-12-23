/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    CUnit tests for an interface taken down and brought up (SIOCSIFFLAGS)
    after 0 to 50 ticks, over and over, idle and with traffic both ways: it
    is up as soon as the second request returns, stays up, takes what is
    sent, and packets go out and come in again. The reads aborted by the
    first request had not been seen by the stack at a second one that came
    at once, so the device was not put online again and the interface went
    down by itself.

    Usage:  cunit-net-ifupdown [IFNAME [NEIGHBOUR]]  (default eth0, and its
    address with 1 as its last octet - on hosted AROS, the host side of the
    tap - which has to answer pings). An interface found down is put up; the
    tests are skipped, with the reason, when what they need is not there.

    What it was made for shows only when the interface is the one user of
    its device: with another opener, also of another unit, the stack does
    not put the device offline.
*/

#define __CONFIG_ROADSHOW__     /* inet_pton() */
#include "socktest.h"

#include <proto/dos.h>
#include <netinet/in_systm.h>
#include <netinet/ip.h>
#include <netinet/ip_icmp.h>

struct Library *SocketBase = NULL;

static const char *ifname = "eth0";
static struct in_addr ours, peer;
static const char *why;         /* why the tests are left out, NULL if not */
static int icmp = -1;
static unsigned short seq;

#define PING_ID 0x4955
#define BURST   32

#define NEED_IF() do { if (why != NULL) { ST_SKIP(why); return; } } while (0)

static int init_suite(void) { return SocketBase == NULL ? -1 : 0; }
static int clean_suite(void) { return 0; }

/* The interface's flags; with set, IFF_UP set (up 1) or cleared first. */
static int flags(int set, int up)
{
    struct ifreq ifr;
    int s = socket(AF_INET, SOCK_DGRAM, 0), r;

    if (s < 0)
        return -1;
    bzero(&ifr, sizeof(ifr));
    snprintf(ifr.ifr_name, sizeof(ifr.ifr_name), "%s", ifname);
    r = IoctlSocket(s, SIOCGIFFLAGS, (char *)&ifr);
    if (r == 0 && set) {
        if (up)
            ifr.ifr_flags |= IFF_UP;
        else
            ifr.ifr_flags &= ~IFF_UP;
        r = IoctlSocket(s, SIOCSIFFLAGS, (char *)&ifr);
    }
    CloseSocket(s);
    return r == 0 ? (ifr.ifr_flags & 0xffff) : -1;
}

/* An echo request with len bytes of data to the neighbour; 0 or errno. */
static int ping(int len)
{
    static union {
        struct icmp h;
        unsigned short w[(ICMP_MINLEN + 1400) / 2];
    } p;
    struct sockaddr_in d;
    unsigned long sum = 0;
    int i;

    bzero(&p, sizeof(p));
    p.h.icmp_type = ICMP_ECHO;
    p.h.icmp_id = htons(PING_ID);
    p.h.icmp_seq = htons(++seq);
    /* one's complement: the sum is the same in either byte order */
    for (i = 0; i < (ICMP_MINLEN + len) / 2; i++)
        sum += p.w[i];
    sum = (sum >> 16) + (sum & 0xffff);
    sum += sum >> 16;
    p.h.icmp_cksum = (unsigned short)~sum;
    bzero(&d, sizeof(d));
    d.sin_len = sizeof(d);
    d.sin_family = AF_INET;
    d.sin_addr = peer;
    return sendto(icmp, &p, ICMP_MINLEN + len, 0, (struct sockaddr *)&d, sizeof(d)) < 0 ?
           Errno() : 0;
}

/* Whether the answer to ping from or a later one is there. */
static int answered(unsigned short from)
{
    static union {
        struct ip ip;
        unsigned char b[2048];
    } r;
    int n, ok = 0;

    while ((n = recv(icmp, &r, sizeof(r), MSG_DONTWAIT)) > 0) {
        int hl = r.ip.ip_hl << 2;
        struct icmp ic;

        if (n < hl + ICMP_MINLEN || r.ip.ip_src.s_addr != peer.s_addr)
            continue;
        bzero(&ic, sizeof(ic));
        memcpy(&ic, r.b + hl, ICMP_MINLEN);
        if (ic.icmp_type == ICMP_ECHOREPLY && ntohs(ic.icmp_id) == PING_ID &&
                (short)(ntohs(ic.icmp_seq) - from) >= 0)
            ok = 1;
    }
    return ok;
}

/*
 * One cycle: down, ticks, up. Returns what went wrong, 0 if nothing: 1 not up
 * when the request returned, 2 went down later, 4 a packet was refused,
 * 8 nothing came in within 2 s. An interface found down is recovered for the
 * next cycle, after what it did was noted.
 */
static int cycle(int ticks, int traffic)
{
    unsigned short from;
    int i, bad = 0, got = 0;

    for (i = 0; traffic && i < BURST; i++)
        ping(1400);         /* may find the queue full */
    if (flags(1, 0) < 0)
        return -1;
    if (ticks)
        Delay(ticks);
    if (flags(1, 1) < 0)
        return -1;
    if (!(flags(0, 0) & IFF_UP))
        bad |= 1;
    from = seq + 1;
    for (i = 0; i < 50 && !got; i++) {
        if (i % 5 == 0 && ping(56) != 0)
            bad |= 4;
        Delay(2);
        got = answered(from);
        if (!(flags(0, 0) & IFF_UP))
            bad |= 2;
    }
    if (!got)
        bad |= 8;
    if (bad) {
        flags(1, 0);
        Delay(TICKS_PER_SECOND / 2);
        flags(1, 1);
        Delay(TICKS_PER_SECOND / 2);
    }
    return bad;
}

static void matrix(int traffic)
{
    static const int wait[] = { 0, 1, 2, 5, 10, 50 };
    int w, r;

    for (w = 0; w < (int)(sizeof(wait) / sizeof(wait[0])); w++) {
        int reps = wait[w] == 50 ? 3 : 8, failed = 0, how = 0;

        for (r = 0; r < reps; r++) {
            int bad = cycle(wait[w], traffic);

            failed += bad != 0;
            how |= bad;
        }
        printf("\n    %2d ticks: %d of %d cycles failed (%x) ", wait[w], failed, reps, how);
        CU_ASSERT_EQUAL(failed, 0);
    }
}

void testIFUPDOWN_IDLE(void)
{
    NEED_IF();
    matrix(0);
}

void testIFUPDOWN_TRAFFIC(void)
{
    NEED_IF();
    matrix(1);
}

/* Cycles with nothing between them, then one that is looked at. */
void testIFUPDOWN_TIMES(void)
{
    int i, t;

    NEED_IF();
    for (t = 0; t < 2; t++) {
        for (i = 0; i < 20; i++) {
            if (t)
                ping(1400);
            CU_ASSERT(flags(1, 0) >= 0);
            CU_ASSERT(flags(1, 1) >= 0);
        }
        CU_ASSERT_EQUAL(cycle(0, t), 0);
    }
}

/* Down it stays down, with the requests of before all back. */
void testIFUPDOWN_DOWN(void)
{
    int i, up = 0, r;

    NEED_IF();
    for (i = 0; i < BURST; i++)
        ping(1400);
    CU_ASSERT(flags(1, 0) >= 0);
    r = ping(56);
    for (i = 0; i < 20; i++) {
        up += (flags(0, 0) & IFF_UP) != 0;
        Delay(5);
    }
    CU_ASSERT_EQUAL(up, 0);
    CU_ASSERT_EQUAL(r, ENETDOWN);
    CU_ASSERT(flags(1, 1) >= 0);
    CU_ASSERT_EQUAL(cycle(0, 0), 0);
}

/*
 * What the tests need, had or said to be missing (the reason, NULL if
 * nothing is): an interface with an IPv4 address, up - one that an earlier
 * program or test left down is put up - the address no longer probed, and a
 * neighbour that answers.
 */
static const char *prepare(const char *neighbour)
{
    struct ifreq ifr;
    int i, f;

    bzero(&ifr, sizeof(ifr));
    snprintf(ifr.ifr_name, sizeof(ifr.ifr_name), "%s", ifname);
    icmp = socket(AF_INET, SOCK_RAW, IPPROTO_ICMP);
    if (icmp < 0)
        return "no raw ICMP socket";
    f = flags(0, 0);
    if (f < 0)
        return "no such interface";
    if (IoctlSocket(icmp, SIOCGIFADDR, (char *)&ifr) != 0 ||
            ((struct sockaddr_in *)&ifr.ifr_addr)->sin_family != AF_INET)
        return "no IPv4 address on the interface";
    ours = peer = ((struct sockaddr_in *)&ifr.ifr_addr)->sin_addr;
    ((unsigned char *)&peer)[3] = 1;
    if (neighbour != NULL && inet_pton(AF_INET, neighbour, &peer) != 1)
        return "the neighbour given is not an IPv4 address";
    if (!(f & IFF_UP)) {
        printf("%s was down: put up for the tests\n", ifname);
        flags(1, 0);
        Delay(TICKS_PER_SECOND / 2);
        flags(1, 1);
        Delay(TICKS_PER_SECOND);
        if (!(flags(0, 0) & IFF_UP))
            return "the interface is down and does not come up";
    }
    if (!st_ready_wait(ifname, ours))
        return "the interface's IPv4 address is not usable";
    for (i = 0; i < 50; i++) {
        if (i % 5 == 0)
            ping(56);
        Delay(2);
        if (answered(1))
            return NULL;
    }
    return "the neighbour does not answer pings";
}

int main(int argc, char **argv)
{
    CU_pSuite p;

    if (argc > 1)
        ifname = argv[1];
    SocketBase = OpenLibrary("bsdsocket.library", 3);
    if (SocketBase == NULL) {
        printf("bsdsocket.library not available - skipping IFUPDOWN tests\n");
        return 0;
    }
    if (st_skip_program("cunit-net-ifupdown", ST_V4)) {
        CloseLibrary(SocketBase);
        return 0;
    }
    why = prepare(argc > 2 ? argv[2] : NULL);

    if (CU_initialize_registry() != CUE_SUCCESS) {
        CloseLibrary(SocketBase);
        return CU_get_error();
    }
    p = CU_add_suite("IFUPDOWN_Suite", init_suite, clean_suite);
    if (p == NULL ||
        !CU_add_test(p, "down and up, idle", testIFUPDOWN_IDLE) ||
        !CU_add_test(p, "down and up under traffic", testIFUPDOWN_TRAFFIC) ||
        !CU_add_test(p, "one after another", testIFUPDOWN_TIMES) ||
        !CU_add_test(p, "down it stays down", testIFUPDOWN_DOWN))
    {
        CU_cleanup_registry();
        CloseLibrary(SocketBase);
        return CU_get_error();
    }
    /* once, without the automated run of the others: it takes over a minute */
    CU_basic_set_mode(CU_BRM_VERBOSE);
    CU_basic_run_tests();
    CU_cleanup_registry();
    if (icmp >= 0)
        CloseSocket(icmp);
    CloseLibrary(SocketBase);
    return CU_get_error();
}
