/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    CUnit tests for IPv6 reassembly (RFC 8200 section 4.5) while fragments
    are held whose datagram never becomes whole. The stack holds 64 in all;
    with those a datagram that is sent whole, in fragments, still arrives:
    the oldest that wait are given up for it. A datagram of more fragments
    than that does not, and takes nothing with it.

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
        !CU_add_test(p, "after a datagram of too many", testREASS6_TOO_MANY))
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
