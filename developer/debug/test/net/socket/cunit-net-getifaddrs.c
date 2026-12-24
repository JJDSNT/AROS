/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    CUnit tests for getifaddrs() (libnet.a, <ifaddrs.h>): it has the
    addresses SIOCGIFCONF has, in its order, with what the requests about
    one interface say of its flags, MTU, netmask and broadcast address, and
    the zone of a link-local address. Tasks without a library base of their
    own call it while addresses come and go: every list is one of a moment
    there was, never a mix or a part.

    40 addresses are added to lo0 and deleted again.
    Usage:  cunit-net-getifaddrs
*/

#define __CONFIG_ROADSHOW__     /* inet_pton() */
#include "socktest.h"

#include <errno.h>
#include <dos/dostags.h>
#include <proto/dos.h>
#include <net/if.h>
#include <net/if_dl.h>
#include <netinet/in_var.h>
#include <ifaddrs.h>

struct Library *SocketBase = NULL;

#define MANY    40
#define TASKS   4
#define SECONDS 20              /* a slow machine does not get to all the rounds */

static int s6 = -1, s4 = -1;

static int change(int add, const char *addr, int last)
{
    struct in6_aliasreq ifra;

    bzero(&ifra, sizeof(ifra));
    strcpy(ifra.ifra_name, "lo0");
    ifra.ifra_addr.sin6_len = sizeof(ifra.ifra_addr);
    ifra.ifra_addr.sin6_family = AF_INET6;
    inet_pton(AF_INET6, (STRPTR)addr, &ifra.ifra_addr.sin6_addr);
    ifra.ifra_addr.sin6_addr.s6_addr[15] = last;
    ifra.ifra_prefixmask.sin6_len = sizeof(ifra.ifra_prefixmask);
    ifra.ifra_prefixmask.sin6_family = AF_INET6;
    memset(&ifra.ifra_prefixmask.sin6_addr, 0xff, 16);
    ifra.ifra_lifetime.ia6t_vltime = ifra.ifra_lifetime.ia6t_pltime = 0xffffffff;
    return IoctlSocket(s6, add ? SIOCAIFADDR_IN6 : SIOCDIFADDR_IN6, (char *)&ifra) != 0;
}

static int many(int add)
{
    int i, bad = 0;

    for (i = 1; i <= MANY; i++)
        bad += change(add, "2001:db8:7b::", i);
    return bad;
}

/* The number of 2001:db8:7b::N, 0 for another address. */
static int number(const struct sockaddr *sa)
{
    static const unsigned char net[15] = { 0x20, 0x01, 0x0d, 0xb8, 0x00, 0x7b };
    const struct in6_addr *a = &((const struct sockaddr_in6 *)sa)->sin6_addr;

    return sa->sa_family == AF_INET6 && memcmp(a, net, 15) == 0 ? a->s6_addr[15] : 0;
}

int init_suite(void)
{
    s6 = socket(AF_INET6, SOCK_DGRAM, 0);
    s4 = socket(AF_INET, SOCK_DGRAM, 0);
    return s6 < 0 || s4 < 0 ? -1 : 0;
}

int clean_suite(void)
{
    many(0);                    /* left by a test that did not end */
    change(0, "fe80::7b:0", 1);
    CloseSocket(s6);
    CloseSocket(s4);
    return 0;
}

static int ask(ULONG request, const char *name, struct ifreq *ifr)
{
    bzero(ifr, sizeof(*ifr));
    strncpy(ifr->ifr_name, name, sizeof(ifr->ifr_name) - 1);
    return IoctlSocket(s4, request, (char *)ifr) == 0;
}

/* What the entry says beside what the requests say of its interface;
 * SIOCGIFNETMASK and SIOCGIFBRDADDR answer for the first IPv4 address. */
static int agrees(const struct ifaddrs *ifa, int index, int first4)
{
    const struct sockaddr *sa = ifa->ifa_addr, *mask = ifa->ifa_netmask;
    struct ifreq ifr;

    if (!ask(SIOCGIFFLAGS, ifa->ifa_name, &ifr) ||
        (unsigned short)ifr.ifr_flags != (unsigned short)ifa->ifa_flags)
        return 0;
    if (sa->sa_family == AF_LINK)
        return ifa->ifa_data != NULL && mask == NULL && ask(SIOCGIFMTU, ifa->ifa_name, &ifr) &&
               ((struct if_data *)ifa->ifa_data)->ifi_mtu == (u_long)ifr.ifr_mtu;
    if (ifa->ifa_data != NULL || mask == NULL || mask->sa_family != sa->sa_family)
        return 0;
    if (ifa->ifa_dstaddr != NULL && (ifa->ifa_dstaddr->sa_family != sa->sa_family ||
                                     !(ifa->ifa_flags & (IFF_BROADCAST | IFF_POINTOPOINT))))
        return 0;
    if (sa->sa_family == AF_INET6) {
        const struct sockaddr_in6 *sin6 = (const struct sockaddr_in6 *)sa;
        unsigned int zone = IN6_IS_ADDR_LINKLOCAL(&sin6->sin6_addr) ? index : 0, i, ones = 0;

        for (i = 0; i < 16; i++)
            ones += ((const struct sockaddr_in6 *)mask)->sin6_addr.s6_addr[i] == 0xff;
        return sin6->sin6_scope_id == zone && (number(sa) == 0 || ones == 16);
    }
    if (!first4)
        return 1;
    if (!ask(SIOCGIFNETMASK, ifa->ifa_name, &ifr) ||
        ((struct sockaddr_in *)&ifr.ifr_addr)->sin_addr.s_addr != ((const struct sockaddr_in *)mask)->sin_addr.s_addr)
        return 0;
    return !(ifa->ifa_flags & IFF_BROADCAST) ||
           (ask(SIOCGIFBRDADDR, ifa->ifa_name, &ifr) && ifa->ifa_broadaddr != NULL &&
            ((struct sockaddr_in *)&ifr.ifr_broadaddr)->sin_addr.s_addr ==
            ((struct sockaddr_in *)ifa->ifa_broadaddr)->sin_addr.s_addr);
}

static void compare(void)
{
    static union { char b[16384]; struct ifreq align; } conf;
    struct ifconf ifc;
    struct ifaddrs *list = NULL, *ifa;
    int at = 0, n = 0, same = 0, good = 0, index = 0, n4 = 0;

    ifc.ifc_len = sizeof(conf);
    ifc.ifc_buf = conf.b;
    CU_ASSERT_EQUAL_FATAL(IoctlSocket(s6, SIOCGIFCONF, (char *)&ifc), 0);
    CU_ASSERT_EQUAL_FATAL(getifaddrs(&list), 0);
    CU_ASSERT_PTR_NOT_NULL_FATAL(list);
    for (ifa = list; ifa != NULL && at < ifc.ifc_len; ifa = ifa->ifa_next, n++) {
        struct ifreq *ifr = (struct ifreq *)(conf.b + at);
        const struct sockaddr *want = &ifr->ifr_addr, *got = ifa->ifa_addr;
        int from = got->sa_family == AF_INET6 ? 8 : 2, len = got->sa_family == AF_INET6 ? 16 : got->sa_len - 2;

        at += sizeof(ifr->ifr_name) + (want->sa_len > sizeof(*want) ? want->sa_len : sizeof(*want));
        same += strcmp(ifa->ifa_name, ifr->ifr_name) == 0 && got->sa_family == want->sa_family &&
                memcmp((const char *)got + from, (const char *)want + from, len) == 0;
        if (got->sa_family == AF_LINK) {
            index = ((const struct sockaddr_dl *)got)->sdl_index;
            n4 = 0;
        }
        good += agrees(ifa, index, got->sa_family == AF_INET && n4++ == 0);
    }
    printf("\n    %d entries, %d as SIOCGIFCONF, %d as the other requests\n", n, same, good);
    CU_ASSERT(n > 1);
    CU_ASSERT_EQUAL(same, n);
    CU_ASSERT_EQUAL(good, n);
    CU_ASSERT(ifa == NULL && at == ifc.ifc_len);
    freeifaddrs(list);
}

void testGETIFADDRS_CONTENT(void)
{
    CU_ASSERT_EQUAL(change(1, "fe80::7b:0", 1), 0);
    compare();
    CU_ASSERT_EQUAL(many(1), 0);
    compare();
    CU_ASSERT_EQUAL(many(0), 0);
    CU_ASSERT_EQUAL(change(0, "fe80::7b:0", 1), 0);
    compare();
    freeifaddrs(NULL);
}

/* The tasks: lists until told to stop. */
static volatile int stop;
static struct { volatile int lists, failed, bad, partial, done; } seen[TASKS];
static volatile int started;

static void lister(void)
{
    int me, i, next;

    Forbid();
    me = started++;
    Permit();
    while (!stop) {
        struct ifaddrs *list, *ifa;
        int n = 0, links = 0, lo = 0, gap = 0, lowest = 0, highest = 0;

        if (getifaddrs(&list) != 0) {
            seen[me].failed++;
            continue;
        }
        for (ifa = list; ifa != NULL; ifa = ifa->ifa_next) {
            links += ifa->ifa_addr->sa_family == AF_LINK;
            if (ifa->ifa_addr->sa_family == AF_INET &&
                ((struct sockaddr_in *)ifa->ifa_addr)->sin_addr.s_addr == htonl(INADDR_LOOPBACK))
                lo++;
            if ((i = number(ifa->ifa_addr)) != 0) {
                next = highest != 0 ? highest + 1 : i;
                gap += i != next;
                if (lowest == 0)
                    lowest = i;
                highest = i;
                n++;
            }
        }
        freeifaddrs(list);
        /* they are added from 1 on and deleted from 1 on */
        if (links == 0 || lo != 1 || gap != 0 || (n != 0 && lowest != 1 && highest != MANY))
            seen[me].bad++;
        seen[me].partial += n > 0 && n < MANY;
        seen[me].lists++;
    }
    /* not back in the program's code once the last one has said so */
    Forbid();
    seen[me].done = 1;
}

static long seconds(void)
{
    struct DateStamp ds;

    DateStamp(&ds);
    return (ds.ds_Days * 1440L + ds.ds_Minute) * 60L + ds.ds_Tick / TICKS_PER_SECOND;
}

void testGETIFADDRS_TASKS(void)
{
    long t0 = seconds();
    int i, k, lists = 0, failed = 0, bad = 0, partial = 0, done, made = 0, wrong = 0;

    stop = started = 0;
    bzero((void *)seen, sizeof(seen));
    for (i = 0; i < TASKS; i++)
        made += CreateNewProcTags(NP_Entry, (IPTR)lister, NP_Name, (IPTR)"getifaddrs lister",
                                  NP_StackSize, 65536, TAG_DONE) != NULL;
    CU_ASSERT_EQUAL(made, TASKS);
    for (k = 0; k < 100 && seconds() - t0 < SECONDS; k++) {
        wrong += many(1);
        if (k % 10 == 0)
            Delay(1);
        wrong += many(0);
    }
    stop = 1;
    do {
        Delay(5);
        for (i = done = 0; i < TASKS; i++)
            done += seen[i].done;
    } while (done < made);
    for (i = 0; i < TASKS; i++) {
        lists += seen[i].lists;
        failed += seen[i].failed;
        bad += seen[i].bad;
        partial += seen[i].partial;
    }
    printf("\n    %d times all added and deleted", k);
    printf("\n    %d lists, %d with some of the %d addresses; %d mixed or short, %d failed\n",
           lists, partial, MANY, bad, failed);
    CU_ASSERT_EQUAL(wrong, 0);
    CU_ASSERT(k > 0);
    CU_ASSERT(lists > 0);
    CU_ASSERT_EQUAL(bad, 0);
    CU_ASSERT_EQUAL(failed, 0);
}

int main(void)
{
    CU_pSuite p;

    SocketBase = OpenLibrary("bsdsocket.library", 4);
    if (SocketBase == NULL) {
        printf("bsdsocket.library not available - skipping GETIFADDRS tests\n");
        return 0;
    }
    if (st_skip_program("GETIFADDRS", ST_V6)) {
        CloseLibrary(SocketBase);
        return 0;
    }
    if (CU_initialize_registry() != CUE_SUCCESS) {
        CloseLibrary(SocketBase);
        return CU_get_error();
    }
    p = CU_add_suite("GETIFADDRS_Suite", init_suite, clean_suite);
    if (p == NULL ||
        !CU_add_test(p, "the list is the requests'", testGETIFADDRS_CONTENT) ||
        !CU_add_test(p, "several tasks, while addresses change", testGETIFADDRS_TASKS))
    {
        CU_cleanup_registry();
        CloseLibrary(SocketBase);
        return CU_get_error();
    }
    CU_basic_set_mode(CU_BRM_VERBOSE);
    CU_basic_run_tests();
    CU_basic_set_mode(CU_BRM_SILENT);
    CU_automated_package_name_set("NetUnitTests");
    CU_set_output_filename("Net-GETIFADDRS");
    CU_automated_enable_junit_xml(CU_TRUE);
    CU_automated_run_tests();
    CU_cleanup_registry();
    CloseLibrary(SocketBase);
    return CU_get_error();
}
