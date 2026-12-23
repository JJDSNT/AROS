/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    CUnit tests for the interfaces' names and indices: libnet.a's
    if_nametoindex(), if_indextoname(), if_nameindex() (RFC 3493) and the
    requests SIOCGIFNAME and SIOCGIFINDEX agree with each other, with
    getifaddrs() and with miami.library's; a name or an index no interface
    has is ENXIO, and nothing is written past IFNAMSIZ. One interface only,
    lo0, is enough. An index of an interface that was removed:
    cunit-net-ifgone.
    Usage:  cunit-net-ifname
*/

#include "socktest.h"

#include <errno.h>
#include <net/if.h>
#include <net/if_dl.h>
#include <ifaddrs.h>
#include <proto/miami.h>

/* libnet.a's: those of miami.library are the macros */
#define NET(f) (f)

struct Library *SocketBase = NULL;
struct Library *MiamiBase = NULL;

static int s = -1;

static int name_of(int index, struct ifreq *ifr)
{
    memset(ifr, 0x5a, sizeof(*ifr));
    ifr->ifr_index = index;
    return IoctlSocket(s, SIOCGIFNAME, (char *)ifr);
}

static int index_of(const char *name)
{
    struct ifreq ifr;

    bzero(&ifr, sizeof(ifr));
    strncpy(ifr.ifr_name, name, sizeof(ifr.ifr_name) - 1);
    return IoctlSocket(s, SIOCGIFINDEX, (char *)&ifr) == 0 ? ifr.ifr_index : 0;
}

int init_suite(void) { return (s = socket(AF_INET, SOCK_DGRAM, 0)) < 0 && (s = socket(AF_INET6, SOCK_DGRAM, 0)) < 0 ? -1 : 0; }
int clean_suite(void) { CloseSocket(s); return 0; }

void testIFNAME_ROUND(void)
{
    struct if_nameindex *all = NET(if_nameindex)(), *miami = if_nameindex(), *p;
    struct ifaddrs *ifap, *ifa;
    int n = 0, links = 0, lo = 0;

    CU_ASSERT_PTR_NOT_NULL_FATAL(all);
    CU_ASSERT_PTR_NOT_NULL_FATAL(miami);
    for (p = all; p->if_index != 0; p++, n++) {
        char name[IFNAMSIZ + 1];
        struct ifreq ifr;

        CU_ASSERT(p->if_name != NULL && strlen(p->if_name) < IFNAMSIZ);
        CU_ASSERT_EQUAL(NET(if_nametoindex)(p->if_name), p->if_index);
        CU_ASSERT_EQUAL(if_nametoindex(p->if_name), p->if_index);
        CU_ASSERT_EQUAL(index_of(p->if_name), p->if_index);
        memset(name, 0x5a, sizeof(name));
        errno = 77;
        CU_ASSERT_PTR_EQUAL(NET(if_indextoname)(p->if_index, name), name);
        CU_ASSERT_EQUAL(errno, 77);
        CU_ASSERT_STRING_EQUAL(name, p->if_name);
        CU_ASSERT_EQUAL(name[IFNAMSIZ], 0x5a);
        CU_ASSERT_EQUAL(name_of(p->if_index, &ifr), 0);
        CU_ASSERT(memchr(ifr.ifr_name, 0, IFNAMSIZ) != NULL && strcmp(ifr.ifr_name, p->if_name) == 0);
        CU_ASSERT_EQUAL(miami[n].if_index, p->if_index);
        CU_ASSERT_STRING_EQUAL(miami[n].if_name, p->if_name);
        lo += strcmp(p->if_name, "lo0") == 0;
    }
    CU_ASSERT_PTR_NULL(p->if_name);
    CU_ASSERT_EQUAL(miami[n].if_index, 0);
    CU_ASSERT_EQUAL(lo, 1);
    CU_ASSERT_EQUAL_FATAL(getifaddrs(&ifap), 0);
    for (ifa = ifap; ifa != NULL; ifa = ifa->ifa_next)
        links += ifa->ifa_addr->sa_family == AF_LINK;
    CU_ASSERT_EQUAL(links, n);
    printf("\n    %d interfaces\n", n);
    freeifaddrs(ifap);
    if_freenameindex(miami);
    NET(if_freenameindex)(all);
    NET(if_freenameindex)(NULL);
}

void testIFNAME_NONE(void)
{
    static const char *const names[] = { "", "lo", "lo0x", "nosuch0", "a name longer than an interface's 0" };
    static const unsigned int indices[] = { 0, 0x10001, 30000, 0x7fffffff, 0xffffffff };
    char name[IFNAMSIZ];
    struct ifreq ifr;
    int i;

    for (i = 0; i < 5; i++) {
        errno = 0;
        CU_ASSERT_EQUAL(NET(if_nametoindex)(names[i]), 0);
        CU_ASSERT_EQUAL(errno, ENXIO);
        memset(name, 0x5a, sizeof(name));
        errno = 0;
        CU_ASSERT_PTR_NULL(NET(if_indextoname)(indices[i], name));
        CU_ASSERT_EQUAL(errno, ENXIO);
        CU_ASSERT_EQUAL(name[0], 0x5a);
        /* (the request's index is 16 bits) */
        if (indices[i] == (unsigned short)indices[i]) {
            CU_ASSERT_EQUAL(name_of(indices[i], &ifr), -1);
            CU_ASSERT_EQUAL(Errno(), ENXIO);
        }
        /* what succeeds leaves the last error */
        CU_ASSERT_PTR_NOT_NULL(if_indextoname(NET(if_nametoindex)("lo0"), name));
        CU_ASSERT_EQUAL(Errno(), ENXIO);
        CU_ASSERT_PTR_NULL(if_indextoname(indices[i], name));
        CU_ASSERT_EQUAL(Errno(), ENXIO);
    }
}

int main(void)
{
    CU_pSuite p;

    SocketBase = OpenLibrary("bsdsocket.library", 4);
    MiamiBase = OpenLibrary("miami.library", 0);
    if (SocketBase == NULL || MiamiBase == NULL) {
        printf("bsdsocket.library or miami.library not available - skipping IFNAME tests\n");
        if (SocketBase != NULL)
            CloseLibrary(SocketBase);
        if (MiamiBase != NULL)
            CloseLibrary(MiamiBase);
        return 0;
    }
    if (CU_initialize_registry() != CUE_SUCCESS) {
        CloseLibrary(MiamiBase);
        CloseLibrary(SocketBase);
        return CU_get_error();
    }
    p = CU_add_suite("IFNAME_Suite", init_suite, clean_suite);
    if (p == NULL ||
        !CU_add_test(p, "names and indices there and back", testIFNAME_ROUND) ||
        !CU_add_test(p, "what no interface has", testIFNAME_NONE))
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
    CU_set_output_filename("Net-IFNAME");
    CU_automated_enable_junit_xml(CU_TRUE);
    CU_automated_run_tests();
    CU_cleanup_registry();
    CloseLibrary(MiamiBase);
    CloseLibrary(SocketBase);
    return CU_get_error();
}
