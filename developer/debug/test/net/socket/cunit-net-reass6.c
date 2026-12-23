/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    CUnit tests for IPv6 reassembly (RFC 8200 section 4.5) while fragments
    are held whose datagram never becomes whole. The stack holds 64 in all;
    with those a datagram that is sent whole, in fragments, still arrives:
    the oldest that wait are given up for it. A datagram of more fragments
    than that does not, and takes nothing with it.

    A fragment that comes twice changes nothing; fragments that overlap, or
    disagree about the end, make the datagram invalid, as does an end past
    what a packet can have. Headers in front of the fragment (a Hop-by-Hop
    Options header) stay, each fragment having its own.

    The fragments are sent from raw sockets to ::1.
    Usage:  cunit-net-reass6
*/

#include "socktest.h"

#include <netinet/in_systm.h>
#include <netinet/ip6.h>
#include <proto/dos.h>

struct Library *SocketBase = NULL;

static struct sockaddr_in6 lo;
static unsigned long id = 0x4d540000;

int init_suite(void)
{
    if (SocketBase == NULL)
        return -1;
    lo.sin6_len = sizeof(lo);
    lo.sin6_family = AF_INET6;
    lo.sin6_addr.s6_addr[15] = 1;
    return 0;
}

int clean_suite(void)
{
    return 0;
}

/* Whether a datagram that the loopback's MTU cuts into fragments arrives. */
static int whole(void)
{
    static char data[20000];
    struct sockaddr_in6 a = lo;
    socklen_t l = sizeof(a);
    int s = socket(AF_INET6, SOCK_DGRAM, 0), size = 40000, n = 0;

    if (s < 0)
        return 0;
    setsockopt(s, SOL_SOCKET, SO_RCVBUF, &size, sizeof(size));
    setsockopt(s, SOL_SOCKET, SO_SNDBUF, &size, sizeof(size));
    if (bind(s, (struct sockaddr *)&a, sizeof(a)) == 0 &&
        getsockname(s, (struct sockaddr *)&a, &l) == 0 &&
        sendto(s, data, sizeof(data), 0, (struct sockaddr *)&a, sizeof(a)) == (int)sizeof(data) &&
        sock_wait(s, 0, 2) > 0)
        n = recv(s, data, sizeof(data), 0);
    CloseSocket(s);
    return n == (int)sizeof(data);
}

/* n fragments of 8 bytes, per for each datagram; none has a last one. */
static int orphans(int n, int per)
{
    struct { struct ip6_frag f; char data[8]; } p;
    int s = socket(AF_INET6, SOCK_RAW, IPPROTO_FRAGMENT), i, sent = 0;

    for (i = 0; i < n; i++) {
        bzero(&p, sizeof(p));
        if (i % per == 0)
            id++;
        p.f.ip6f_nxt = IPPROTO_UDP;
        p.f.ip6f_offlg = htons((i % per) * 8) | IP6F_MORE_FRAG;
        p.f.ip6f_ident = htonl(id);
        if (i % 25 == 24)
            Delay(1);                   /* the queues between */
        sent += sendto(s, (char *)&p, sizeof(p), 0, (struct sockaddr *)&lo, sizeof(lo)) == (int)sizeof(p);
    }
    CloseSocket(s);
    Delay(10);
    return sent;
}

void testREASS6_WHOLE(void)
{
    CU_ASSERT(whole());
}

void testREASS6_ORPHANS(void)
{
    int i, good = 0;

    CU_ASSERT_EQUAL(orphans(65, 5), 65);
    CU_ASSERT(whole());
    CU_ASSERT_EQUAL(orphans(300, 5), 300);
    for (i = 0; i < 20; i++)
        good += whole();
    printf("\n    %d of 20 arrived\n", good);
    CU_ASSERT_EQUAL(good, 20);
}

/* arriving in between: 30 fragments of others for each datagram sent */
void testREASS6_BETWEEN(void)
{
    int i, good = 0;

    for (i = 0; i < 10; i++) {
        CU_ASSERT_EQUAL(orphans(30, 3), 30);
        good += whole();
    }
    printf("\n    %d of 10 arrived\n", good);
    CU_ASSERT_EQUAL(good, 10);
}

void testREASS6_TOO_MANY(void)
{
    CU_ASSERT_EQUAL(orphans(200, 200), 200);
    CU_ASSERT(whole());
}

/* A UDP datagram of 24 bytes to ourselves, cut by hand. */
static unsigned char dgram[24];
static struct sockaddr_in6 to;
static int in, raw;

static int cut_open(void)
{
    socklen_t l = sizeof(to);
    unsigned long sum;
    int i;

    to = lo;
    in = socket(AF_INET6, SOCK_DGRAM, 0);
    raw = socket(AF_INET6, SOCK_RAW, IPPROTO_FRAGMENT);
    if (in < 0 || raw < 0 || bind(in, (struct sockaddr *)&to, sizeof(to)) != 0 ||
            getsockname(in, (struct sockaddr *)&to, &l) != 0)
        return 0;
    for (i = 8; i < 24; i++)
        dgram[i] = id + i;
    dgram[0] = 0x12, dgram[1] = 0x34;
    memcpy(dgram + 2, &to.sin6_port, 2);
    dgram[4] = 0, dgram[5] = 24, dgram[6] = dgram[7] = 0;
    /* the pseudo-header: ::1 twice, the length, the protocol */
    for (sum = 1 + 1 + 24 + IPPROTO_UDP, i = 0; i < 24; i += 2)
        sum += dgram[i] << 8 | dgram[i + 1];
    while (sum >> 16)
        sum = (sum & 0xffff) + (sum >> 16);
    dgram[6] = ~sum >> 8, dgram[7] = ~sum;
    id++;
    return 1;
}

static void cut_close(void)
{
    if (in >= 0)
        CloseSocket(in);
    if (raw >= 0)
        CloseSocket(raw);
}

/* Bytes off to off + len of it, as a fragment. */
static void cut(int off, int len, int more)
{
    struct { struct ip6_frag f; unsigned char data[24]; } p;

    bzero(&p, sizeof(p));
    p.f.ip6f_nxt = IPPROTO_UDP;
    p.f.ip6f_offlg = htons(off) | (more ? IP6F_MORE_FRAG : 0);
    p.f.ip6f_ident = htonl(id);
    memcpy(p.data, dgram + off, len);
    CU_ASSERT_EQUAL(sendto(raw, (char *)&p, sizeof(p.f) + len, 0, (struct sockaddr *)&lo, sizeof(lo)),
                    (int)sizeof(p.f) + len);
}

/* The same behind a Hop-by-Hop Options header of n * 8 bytes of padding. */
static void cut_hbh(int n, int off, int len, int more)
{
    struct { unsigned char hbh[16]; struct ip6_frag f; unsigned char data[24]; } p;
    unsigned char *q = (unsigned char *)&p + 16 - n * 8;
    int s = socket(AF_INET6, SOCK_RAW, IPPROTO_HOPOPTS), size = n * 8 + sizeof(p.f) + len;

    bzero(&p, sizeof(p));
    q[0] = IPPROTO_FRAGMENT;
    q[1] = n - 1;
    q[2] = 1;                           /* PadN */
    q[3] = n * 8 - 4;
    p.f.ip6f_nxt = IPPROTO_UDP;
    p.f.ip6f_offlg = htons(off) | (more ? IP6F_MORE_FRAG : 0);
    p.f.ip6f_ident = htonl(id);
    memcpy(p.data, dgram + off, len);
    CU_ASSERT_EQUAL(sendto(s, (char *)q, size, 0, (struct sockaddr *)&lo, sizeof(lo)), size);
    CloseSocket(s);
}

/* 1 if it arrived as it is, 0 if nothing did within a second, else -1. */
static int arrived(void)
{
    unsigned char got[64];
    int n;

    if (sock_wait(in, 0, 1) <= 0)
        return 0;
    n = recv(in, (char *)got, sizeof(got), 0);
    return n == 16 && memcmp(got, dgram + 8, 16) == 0 ? 1 : -1;
}

void testREASS6_ORDER(void)
{
    CU_ASSERT_FATAL(cut_open());
    cut(16, 8, 0), cut(0, 8, 1), cut(8, 8, 1);
    CU_ASSERT_EQUAL(arrived(), 1);
    cut_close();
}

void testREASS6_TWICE(void)
{
    static const int again[3][3] = { { 0, 8, 1 }, { 8, 8, 1 }, { 16, 8, 0 } };
    int k;

    for (k = 0; k < 3; k++) {
        CU_ASSERT_FATAL(cut_open());
        cut(again[k][0], again[k][1], again[k][2]);
        if (k != 2)
            cut(16, 8, 0);
        cut(again[k][0], again[k][1], again[k][2]);
        if (k != 0)
            cut(0, 8, 1);
        if (k != 1)
            cut(8, 8, 1);
        CU_ASSERT_EQUAL(arrived(), 1);
        CU_ASSERT_EQUAL(arrived(), 0);          /* once */
        cut_close();
    }
}

/* Not with the overlap, and not with the fragments that come after it. */
void testREASS6_OVERLAP(void)
{
    CU_ASSERT_FATAL(cut_open());
    cut(0, 16, 1), cut(8, 8, 1), cut(16, 8, 0);
    CU_ASSERT_EQUAL(arrived(), 0);
    cut(0, 16, 1), cut(16, 8, 0);
    CU_ASSERT_EQUAL(arrived(), 0);
    cut_close();
}

/* A last fragment in the middle; the same end twice, of two lengths. */
void testREASS6_ENDS(void)
{
    CU_ASSERT_FATAL(cut_open());
    cut(0, 8, 1), cut(16, 8, 1), cut(8, 8, 0);
    CU_ASSERT_EQUAL(arrived(), 0);
    cut_close();
    CU_ASSERT_FATAL(cut_open());
    cut(16, 8, 0), cut(16, 4, 0), cut(0, 8, 1), cut(8, 8, 1);
    CU_ASSERT_EQUAL(arrived(), 0);
    cut_close();
}

/* 55 fragments of 1200 bytes: the last ends at 66000. */
void testREASS6_TOO_LONG(void)
{
    static struct { struct ip6_frag f; char data[1200]; } p;
    struct sockaddr_in6 any = lo;
    int s = socket(AF_INET6, SOCK_RAW, IPPROTO_FRAGMENT), i, sent = 0;

    CU_ASSERT_FATAL(s >= 0);
    id++;
    for (i = 0; i < 55; i++) {
        p.f.ip6f_nxt = IPPROTO_UDP;
        p.f.ip6f_offlg = htons(i * 1200) | (i < 54 ? IP6F_MORE_FRAG : 0);
        p.f.ip6f_ident = htonl(id);
        sent += sendto(s, (char *)&p, sizeof(p), 0, (struct sockaddr *)&any, sizeof(any)) == (int)sizeof(p);
        if (i % 25 == 24)
            Delay(1);
    }
    CloseSocket(s);
    CU_ASSERT_EQUAL(sent, 55);
    CU_ASSERT(whole());
}

void testREASS6_HEADERS(void)
{
    CU_ASSERT_FATAL(cut_open());
    cut_hbh(1, 0, 8, 1), cut_hbh(1, 8, 16, 0);
    CU_ASSERT_EQUAL(arrived(), 1);
    cut_close();
    CU_ASSERT_FATAL(cut_open());
    cut_hbh(2, 8, 16, 0), cut_hbh(2, 0, 8, 1);
    CU_ASSERT_EQUAL(arrived(), 1);
    cut_close();
}

/* The length of each is its own; the first one's are the datagram's. */
void testREASS6_HEADERS_DIFFER(void)
{
    CU_ASSERT_FATAL(cut_open());
    cut(16, 8, 0), cut_hbh(1, 0, 8, 1), cut_hbh(2, 8, 8, 1);
    CU_ASSERT_EQUAL(arrived(), 1);
    cut_close();
}

int main(void)
{
    CU_pSuite p;

    SocketBase = OpenLibrary("bsdsocket.library", 4);
    if (SocketBase == NULL) {
        printf("bsdsocket.library not available - skipping REASS6 tests\n");
        return 0;
    }
    if (st_skip_program("REASS6", ST_V6)) {
        CloseLibrary(SocketBase);
        return 0;
    }
    if (CU_initialize_registry() != CUE_SUCCESS) {
        CloseLibrary(SocketBase);
        return CU_get_error();
    }
    p = CU_add_suite("REASS6_Suite", init_suite, clean_suite);
    if (p == NULL ||
        !CU_add_test(p, "a datagram in fragments", testREASS6_WHOLE) ||
        !CU_add_test(p, "after more fragments than are held", testREASS6_ORPHANS) ||
        !CU_add_test(p, "between fragments of others", testREASS6_BETWEEN) ||
        !CU_add_test(p, "after a datagram of too many", testREASS6_TOO_MANY) ||
        !CU_add_test(p, "fragments out of order", testREASS6_ORDER) ||
        !CU_add_test(p, "a fragment that comes twice", testREASS6_TWICE) ||
        !CU_add_test(p, "fragments that overlap", testREASS6_OVERLAP) ||
        !CU_add_test(p, "fragments that disagree about the end", testREASS6_ENDS) ||
        !CU_add_test(p, "an end past what a packet can have", testREASS6_TOO_LONG) ||
        !CU_add_test(p, "a header in front of the fragments", testREASS6_HEADERS) ||
        !CU_add_test(p, "headers that differ in length", testREASS6_HEADERS_DIFFER))
    {
        CU_cleanup_registry();
        CloseLibrary(SocketBase);
        return CU_get_error();
    }
    CU_basic_set_mode(CU_BRM_VERBOSE);
    CU_basic_run_tests();
    CU_basic_set_mode(CU_BRM_SILENT);
    CU_automated_package_name_set("NetUnitTests");
    CU_set_output_filename("Net-REASS6");
    CU_automated_enable_junit_xml(CU_TRUE);
    CU_automated_run_tests();
    CU_cleanup_registry();
    CloseLibrary(SocketBase);
    return CU_get_error();
}
