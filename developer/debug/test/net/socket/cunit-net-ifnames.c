/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    CUnit tests for the interfaces' names and indices (miami.library's
    if_nameindex(), if_indextoname() and if_nametoindex()) and the lists of
    addresses, on a machine with many: every interface ObtainInterfaceList()
    has is found by each, however many addresses come before it, and
    SIOCGIFCONF and SIOCGLIFADDR have the same IPv6 addresses, each once and
    in the same order.

    40 addresses are added to lo0, the first interface, and deleted again.
    Usage:  cunit-net-ifnames
*/

#define __CONFIG_ROADSHOW__     /* the interface API, inet_pton() */
#include "socktest.h"

#include <exec/lists.h>
#include <libraries/bsdsocket.h>
#include <net/if.h>
#include <netinet/in_var.h>
#include <defines/miami.h>      /* proto/miami.h and __CONFIG_ROADSHOW__ clash */

struct Library *SocketBase = NULL;
struct Library *MiamiBase = NULL;

#define MANY    40

static int s6 = -1;

/* Add (1) or delete (0) 2001:db8:78::1 to 28 on lo0. */
static int aliases(int add)
{
    struct in6_aliasreq ifra;
    int i, bad = 0;

    for (i = 1; i <= MANY; i++) {
        bzero(&ifra, sizeof(ifra));
        strcpy(ifra.ifra_name, "lo0");
        ifra.ifra_addr.sin6_len = sizeof(ifra.ifra_addr);
        ifra.ifra_addr.sin6_family = AF_INET6;
        inet_pton(AF_INET6, "2001:db8:78::", &ifra.ifra_addr.sin6_addr);
        ifra.ifra_addr.sin6_addr.s6_addr[15] = i;
        if (add) {
            ifra.ifra_prefixmask.sin6_len = sizeof(ifra.ifra_prefixmask);
            ifra.ifra_prefixmask.sin6_family = AF_INET6;
            memset(&ifra.ifra_prefixmask.sin6_addr, 0xff, 16);
            ifra.ifra_lifetime.ia6t_vltime = ifra.ifra_lifetime.ia6t_pltime = 0xffffffff;
        }
        bad += IoctlSocket(s6, add ? SIOCAIFADDR_IN6 : SIOCDIFADDR_IN6, (char *)&ifra) != 0;
    }
    return bad;
}

int init_suite(void)
{
    if (SocketBase == NULL || MiamiBase == NULL)
        return -1;
    s6 = socket(AF_INET6, SOCK_DGRAM, 0);
    return s6 < 0 ? -1 : 0;
}

int clean_suite(void)
{
    CloseSocket(s6);
    return 0;
}

/* Every interface of the stack's list, by name, by index and in the
 * if_nameindex() array, which has no other. */
static void names(void)
{
    struct List *l = ObtainInterfaceList();
    struct if_nameindex *all = if_nameindex(), *i;
    const struct Node *n;
    int have = 0, listed = 0;

    CU_ASSERT_PTR_NOT_NULL_FATAL(l);
    CU_ASSERT_PTR_NOT_NULL_FATAL(all);
    for (i = all; i->if_index != 0; i++)
        listed++;
    printf("\n    interface, index, its name, listed:");
    for (n = l->lh_Head; n->ln_Succ; n = n->ln_Succ) {
        char name[IFNAMSIZ] = "";
        LONG index = if_nametoindex(n->ln_Name);
        char *back = if_indextoname(index, name);

        for (i = all; i->if_index != 0 && (LONG)i->if_index != index; i++)
            ;
        printf(" %s %d %s %s;", n->ln_Name, (int)index, back != NULL ? back : "-",
               i->if_index != 0 ? "yes" : "NO");
        CU_ASSERT(index > 0);
        CU_ASSERT(back != NULL && strcmp(name, n->ln_Name) == 0);
        CU_ASSERT(i->if_index != 0 && strcmp(i->if_name, n->ln_Name) == 0);
        have++;
    }
    printf("\n");
    CU_ASSERT_EQUAL(listed, have);
    if_freenameindex(all);
    ReleaseInterfaceList(l);
}

void testIFNAMES_FEW(void)
{
    char name[IFNAMSIZ];

    names();
    CU_ASSERT_EQUAL(if_nametoindex("nosuch9"), 0);
    CU_ASSERT_PTR_NULL(if_indextoname(9999, name));
}

void testIFNAMES_MANY(void)
{
    CU_ASSERT_EQUAL(aliases(1), 0);
    names();
    CU_ASSERT_EQUAL(aliases(0), 0);
}

/* The two requests' IPv6 addresses. */
void testIFNAMES_LISTS(void)
{
    static union { char bytes[16384]; struct ifreq align; } all;
    static struct in6_ifreq six[MANY + 40];
    struct ifconf ifc;
    struct in6_ifconf ifc6;
    int at, n = 0, same = 0, room = sizeof(six) / sizeof(six[0]);

    CU_ASSERT_EQUAL(aliases(1), 0);
    ifc.ifc_len = sizeof(all);
    ifc.ifc_buf = all.bytes;
    CU_ASSERT_EQUAL(IoctlSocket(s6, SIOCGIFCONF, (char *)&ifc), 0);
    ifc6.ifc6_len = sizeof(six);
    ifc6.ifc6_req = six;
    CU_ASSERT_EQUAL(IoctlSocket(s6, SIOCGLIFADDR, (char *)&ifc6), 0);
    ifc6.ifc6_len /= sizeof(six[0]);
    for (at = 0; at < ifc.ifc_len; ) {
        struct ifreq *ifr = (struct ifreq *)(all.bytes + at);
        int len = ifr->ifr_addr.sa_len;

        if (ifr->ifr_addr.sa_family == AF_INET6) {
            if (n < room && n < ifc6.ifc6_len && strcmp(six[n].ifr_name, ifr->ifr_name) == 0 &&
                memcmp(&six[n].ifr6_addr.sin6_addr,
                       &((struct sockaddr_in6 *)&ifr->ifr_addr)->sin6_addr, 16) == 0)
                same++;
            n++;
        }
        at += sizeof(ifr->ifr_name) + (len > (int)sizeof(ifr->ifr_addr) ? len : (int)sizeof(ifr->ifr_addr));
    }
    printf("\n    SIOCGIFCONF %d, SIOCGLIFADDR %d, the same at the same place %d\n", n, ifc6.ifc6_len, same);
    CU_ASSERT(n > MANY);
    CU_ASSERT_EQUAL(n, ifc6.ifc6_len);
    CU_ASSERT_EQUAL(same, n);
    CU_ASSERT_EQUAL(aliases(0), 0);
}

int main(void)
{
    CU_pSuite p;

    SocketBase = OpenLibrary("bsdsocket.library", 4);
    MiamiBase = OpenLibrary("miami.library", 0);
    if (SocketBase == NULL || MiamiBase == NULL) {
        printf("bsdsocket.library or miami.library not available - skipping IFNAMES tests\n");
        if (SocketBase != NULL)
            CloseLibrary(SocketBase);
        if (MiamiBase != NULL)
            CloseLibrary(MiamiBase);
        return 0;
    }
    if (st_skip_program("IFNAMES", ST_V6)) {
        CloseLibrary(MiamiBase);
        CloseLibrary(SocketBase);
        return 0;
    }
    if (CU_initialize_registry() != CUE_SUCCESS) {
        CloseLibrary(MiamiBase);
        CloseLibrary(SocketBase);
        return CU_get_error();
    }
    p = CU_add_suite("IFNAMES_Suite", init_suite, clean_suite);
    if (p == NULL ||
        !CU_add_test(p, "names and indices", testIFNAMES_FEW) ||
        !CU_add_test(p, "names and indices behind many addresses", testIFNAMES_MANY) ||
        !CU_add_test(p, "the two lists of addresses agree", testIFNAMES_LISTS))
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
    CU_set_output_filename("Net-IFNAMES");
    CU_automated_enable_junit_xml(CU_TRUE);
    CU_automated_run_tests();
    CU_cleanup_registry();
    CloseLibrary(MiamiBase);
    CloseLibrary(SocketBase);
    return CU_get_error();
}
