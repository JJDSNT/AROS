/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    CUnit tests for the TCP headers of a connection, which are made from its
    PCB when a segment is sent. A connection holds no mbuf for them, neither
    open nor in TIME_WAIT: with one each, connections that were over took the
    pool from those that were not. And a keepalive probe, which is sent by
    another way than data, reaches the connection's other end: it is answered,
    and the connection stays.

    Reads the stack's statistics (miami.library). Over the loopback, about
    20 seconds.
    Usage:  cunit-net-tcpheader
*/

#include "socktest.h"

#include <sys/mbuf.h>
#include <netinet/in_systm.h>
#include <netinet/ip.h>
#include <netinet/tcp_timer.h>
#include <netinet/tcp_var.h>
#include <proto/dos.h>
#include <proto/miami.h>

struct Library *SocketBase = NULL;
struct Library *MiamiBase = NULL;

#define PAIRS   24              /* 48 descriptors: sock_wait()'s fd_set has 64 */

static const volatile struct mbstat *mb;
static const volatile struct tcpstat *ts;

int init_suite(void)
{
    return SocketBase == NULL ? -1 : 0;
}

int clean_suite(void)
{
    return 0;
}

static int headers(void)
{
    Delay(25);                  /* segments under way */
    return mb->m_mtypes[MT_HEADER];
}

void testTCPHEADER_MBUFS(void)
{
    static int c[PAIRS], s[PAIRS];
    int family = st_any_family(), i, n, moved = 0, before, open, closed;
    char byte = 'x';

    before = headers();
    for (n = 0; n < PAIRS && st_tcp_pair(family, &c[n], &s[n]) == 0; n++)
        moved += send(c[n], &byte, 1, 0) == 1 && recv(s[n], &byte, 1, 0) == 1;
    open = headers();
    for (i = 0; i < n; i++) {
        CloseSocket(c[i]);
        CloseSocket(s[i]);
    }
    closed = headers();
    printf("\n    %d connections; header mbufs %d before, %d open, %d closed\n", n, before, open, closed);
    CU_ASSERT_EQUAL(n, PAIRS);
    CU_ASSERT_EQUAL(moved, PAIRS);
    CU_ASSERT(open - before < PAIRS / 2);
    CU_ASSERT(closed - before < PAIRS / 2);
}

static void keepalive(int family)
{
    int c, s, one = 1, three = 3;
    unsigned long probes, drops;
    char byte = 'x';

    CU_ASSERT_EQUAL_FATAL(st_tcp_pair(family, &c, &s), 0);
    CU_ASSERT_EQUAL(setsockopt(c, IPPROTO_TCP, TCP_KEEPIDLE, &one, sizeof(one)), 0);
    CU_ASSERT_EQUAL(setsockopt(c, IPPROTO_TCP, TCP_KEEPINTVL, &one, sizeof(one)), 0);
    CU_ASSERT_EQUAL(setsockopt(c, IPPROTO_TCP, TCP_KEEPCNT, &three, sizeof(three)), 0);
    CU_ASSERT_EQUAL(setsockopt(c, SOL_SOCKET, SO_KEEPALIVE, &one, sizeof(one)), 0);
    probes = ts->tcps_keepprobe;
    drops = ts->tcps_keepdrops;
    Delay(8 * 50);              /* unanswered, it is over after 4 */
    probes = ts->tcps_keepprobe - probes;
    drops = ts->tcps_keepdrops - drops;
    printf("\n    %lu probes, %lu connections dropped\n", probes, drops);
    CU_ASSERT(probes >= 4);
    CU_ASSERT_EQUAL(drops, 0);
    CU_ASSERT_EQUAL(send(c, &byte, 1, 0), 1);
    CU_ASSERT(sock_wait(s, 0, 3) > 0);
    CU_ASSERT_EQUAL(recv(s, &byte, 1, 0), 1);
    CloseSocket(c);
    CloseSocket(s);
}

void testTCPHEADER_KEEPALIVE4(void)
{
    keepalive(AF_INET);
}

void testTCPHEADER_KEEPALIVE6(void)
{
    keepalive(AF_INET6);
}

int main(void)
{
    CU_pSuite p;

    SocketBase = OpenLibrary("bsdsocket.library", 4);
    if (SocketBase == NULL) {
        printf("bsdsocket.library not available - skipping TCPHEADER tests\n");
        return 0;
    }
    MiamiBase = OpenLibrary("miami.library", 0);
    if (MiamiBase != NULL) {
        mb = FindKernelVar("_mbstat");
        ts = FindKernelVar("_tcpstat");
    }
    if (mb == NULL || ts == NULL) {
        printf("SKIP TCPHEADER: no statistics in the running stack\n");
        if (MiamiBase != NULL)
            CloseLibrary(MiamiBase);
        CloseLibrary(SocketBase);
        return 0;
    }
    if (CU_initialize_registry() != CUE_SUCCESS) {
        CloseLibrary(MiamiBase);
        CloseLibrary(SocketBase);
        return CU_get_error();
    }
    p = CU_add_suite("TCPHEADER_Suite", init_suite, clean_suite);
    if (p == NULL ||
        !st_add_test(p, "a connection holds no mbuf for its header", testTCPHEADER_MBUFS, ST_ANY) ||
        !st_add_test(p, "keepalive probes are answered, IPv4", testTCPHEADER_KEEPALIVE4, ST_V4) ||
        !st_add_test(p, "keepalive probes are answered, IPv6", testTCPHEADER_KEEPALIVE6, ST_V6))
    {
        CU_cleanup_registry();
        CloseLibrary(MiamiBase);
        CloseLibrary(SocketBase);
        return CU_get_error();
    }
    CU_basic_set_mode(CU_BRM_VERBOSE);
    CU_basic_run_tests();
    CU_basic_set_mode(CU_BRM_SILENT);
    CU_automated_package_name_set("NetUnitTests");
    CU_set_output_filename("Net-TCPHEADER");
    CU_automated_enable_junit_xml(CU_TRUE);
    CU_automated_run_tests();
    CU_cleanup_registry();
    CloseLibrary(MiamiBase);
    CloseLibrary(SocketBase);
    return CU_get_error();
}
