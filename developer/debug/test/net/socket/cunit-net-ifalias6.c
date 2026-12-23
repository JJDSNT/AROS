/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    CUnit tests for an IPv6 alias's prefix: SIOCGIFNETMASK_IN6 answers for
    the address named in ifr_addr when the interface has it, and for the
    interface's first address otherwise - with nothing there, or with what an
    earlier request left - as SIOCGIFNETMASK does (cunit-net-ifalias).
    Each address SIOCGLIFADDR lists has a mask that way, link-local ones
    included, and one that was deleted has none of its own any more.
    SIOCGIFDSTADDR_IN6 answers the same way on a point-to-point interface,
    and is refused with EINVAL on any other, as SIOCGIFDSTADDR is.

    The aliases are lo0's: no neighbour is needed and none is probed for.
    The other end's are added to the first point-to-point interface, up or
    not; without one that test is left out.
    Usage:  cunit-net-ifalias6
*/

#define __CONFIG_ROADSHOW__     /* inet_pton(), the interface API */
#include "socktest.h"

#include <exec/lists.h>
#include <libraries/bsdsocket.h>
#include <net/if.h>
#include <netinet/in_var.h>

struct Library *SocketBase = NULL;

static const struct {
    const char *addr;
    int plen;
} alias[] = {
    { "2001:db8:77::1", 48 },
    { "2001:db8:77:1::1", 64 },
    { "2001:db8:77:2::1", 77 },         /* not at a byte's end */
    { "2001:db8:77:3::1", 128 },
};
#define ALIASES ((int)(sizeof(alias) / sizeof(alias[0])))
#define MANY 40                         /* more than one small buffer lists */

static int s6 = -1, first;              /* lo0's own prefix length */

static void setmask(struct in6_addr *m, int plen)
{
    int i;

    bzero(m, sizeof(*m));
    for (i = 0; i < plen; i++)
        m->s6_addr[i / 8] |= 0x80 >> (i % 8);
}

/* The mask's length; -2 if it is not a run of ones. */
static int masklen(const struct in6_addr *m)
{
    struct in6_addr whole;
    int n = 0;

    while (n < 128 && (m->s6_addr[n / 8] & (0x80 >> (n % 8))))
        n++;
    setmask(&whole, n);
    return memcmp(&whole, m, sizeof(whole)) == 0 ? n : -2;
}

/* The prefix length ifname gives for a (NULL: no address), -1 on error. */
static int prefix(const char *ifname, const struct in6_addr *a)
{
    struct in6_ifreq ifr;

    bzero(&ifr, sizeof(ifr));
    strncpy(ifr.ifr_name, ifname, sizeof(ifr.ifr_name) - 1);
    if (a != NULL) {
        ifr.ifr6_addr.sin6_len = sizeof(ifr.ifr6_addr);
        ifr.ifr6_addr.sin6_family = AF_INET6;
        ifr.ifr6_addr.sin6_addr = *a;
    }
    if (IoctlSocket(s6, SIOCGIFNETMASK_IN6, (char *)&ifr) != 0)
        return -1;
    return masklen(&ifr.ifr6_addr.sin6_addr);
}

/* Add a/plen to lo0, or (plen < 0) delete a. */
static int change(const struct in6_addr *a, int plen)
{
    struct in6_aliasreq ifra;

    bzero(&ifra, sizeof(ifra));
    strcpy(ifra.ifra_name, "lo0");
    ifra.ifra_addr.sin6_len = sizeof(ifra.ifra_addr);
    ifra.ifra_addr.sin6_family = AF_INET6;
    ifra.ifra_addr.sin6_addr = *a;
    if (plen >= 0) {
        ifra.ifra_prefixmask.sin6_len = sizeof(ifra.ifra_prefixmask);
        ifra.ifra_prefixmask.sin6_family = AF_INET6;
        setmask(&ifra.ifra_prefixmask.sin6_addr, plen);
        ifra.ifra_lifetime.ia6t_vltime = ifra.ifra_lifetime.ia6t_pltime = 0xffffffff;
    }
    return IoctlSocket(s6, plen >= 0 ? SIOCAIFADDR_IN6 : SIOCDIFADDR_IN6, (char *)&ifra);
}

/* The other end ifname gives for a (NULL: no address): 0, or the errno. */
static int peer(const char *ifname, const struct in6_addr *a, struct in6_addr *out)
{
    struct in6_ifreq ifr;

    bzero(&ifr, sizeof(ifr));
    strncpy(ifr.ifr_name, ifname, sizeof(ifr.ifr_name) - 1);
    if (a != NULL) {
        ifr.ifr6_addr.sin6_len = sizeof(ifr.ifr6_addr);
        ifr.ifr6_addr.sin6_family = AF_INET6;
        ifr.ifr6_addr.sin6_addr = *a;
    }
    if (IoctlSocket(s6, SIOCGIFDSTADDR_IN6, (char *)&ifr) != 0)
        return Errno();
    *out = ifr.ifr6_dstaddr.sin6_addr;
    return 0;
}

/* The first point-to-point interface's name into p2p, 0 without one. */
static char p2p[IFNAMSIZ];

static int find_p2p(void)
{
    struct List *l = ObtainInterfaceList();
    const struct Node *n;
    int s = socket(AF_INET6, SOCK_DGRAM, 0);

    if (l == NULL)
        return 0;
    for (n = l->lh_Head; n->ln_Succ && p2p[0] == '\0'; n = n->ln_Succ) {
        struct ifreq ifr;

        bzero(&ifr, sizeof(ifr));
        strncpy(ifr.ifr_name, n->ln_Name, sizeof(ifr.ifr_name) - 1);
        if (IoctlSocket(s, SIOCGIFFLAGS, (char *)&ifr) == 0 && (ifr.ifr_flags & IFF_POINTOPOINT))
            strcpy(p2p, ifr.ifr_name);
    }
    ReleaseInterfaceList(l);
    if (s >= 0)
        CloseSocket(s);
    return p2p[0] != '\0';
}

static struct in6_addr addr(const char *text)
{
    struct in6_addr a;

    bzero(&a, sizeof(a));
    CU_ASSERT_EQUAL_FATAL(inet_pton(AF_INET6, text, &a), 1);
    return a;
}

int init_suite(void)
{
    s6 = socket(AF_INET6, SOCK_DGRAM, 0);
    if (s6 < 0)
        return -1;
    first = prefix("lo0", NULL);
    return first < 0 ? -1 : 0;
}

int clean_suite(void)
{
    CloseSocket(s6);
    return 0;
}

/* Several prefixes on one interface: each address has its own. */
void testIFALIAS6_NAMED(void)
{
    struct in6_addr a;
    int i;

    for (i = 0; i < ALIASES; i++) {
        a = addr(alias[i].addr);
        CU_ASSERT_EQUAL(change(&a, alias[i].plen), 0);
    }
    for (i = 0; i < ALIASES; i++) {
        a = addr(alias[i].addr);
        printf("\n    %s: /%d, set as /%d", alias[i].addr, prefix("lo0", &a), alias[i].plen);
        CU_ASSERT_EQUAL(prefix("lo0", &a), alias[i].plen);
    }
    printf("\n");
}

/* Nothing named, an address the interface does not have, a mask left by an
 * earlier request, the first address: the first's. */
void testIFALIAS6_FIRST(void)
{
    struct in6_addr a = addr("2001:db8:77:ffff::1");

    CU_ASSERT_EQUAL(prefix("lo0", NULL), first);
    CU_ASSERT_EQUAL(prefix("lo0", &a), first);
    setmask(&a, 48);
    CU_ASSERT_EQUAL(prefix("lo0", &a), first);
    a = addr("::1");
    CU_ASSERT_EQUAL(prefix("lo0", &a), first);
}

/* One deleted, the others keep theirs. */
void testIFALIAS6_DELETED(void)
{
    struct in6_addr a = addr(alias[1].addr);
    int i;

    CU_ASSERT_EQUAL(change(&a, -1), 0);
    CU_ASSERT_EQUAL(prefix("lo0", &a), first);
    for (i = 0; i < ALIASES; i++) {
        if (i == 1)
            continue;
        a = addr(alias[i].addr);
        CU_ASSERT_EQUAL(prefix("lo0", &a), alias[i].plen);
        CU_ASSERT_EQUAL(change(&a, -1), 0);
    }
    CU_ASSERT_EQUAL(prefix("lo0", NULL), first);
}

/* Many: the list has them all, and each its prefix. A link-local address of
 * any interface is asked for as the list gives it. */
void testIFALIAS6_LIST(void)
{
    static struct in6_ifreq list[MANY + 40];
    struct in6_ifconf ifc;
    struct in6_addr a = addr("2001:db8:77::");
    int i, n, own = 0, linklocal = 0;

    for (i = 0; i < MANY; i++) {
        a.s6_addr[15] = i + 1;
        CU_ASSERT_EQUAL(change(&a, 80 + i), 0);
    }
    ifc.ifc6_len = sizeof(list);
    ifc.ifc6_req = list;
    CU_ASSERT_EQUAL(IoctlSocket(s6, SIOCGLIFADDR, (char *)&ifc), 0);
    n = ifc.ifc6_len / sizeof(list[0]);
    CU_ASSERT(n > MANY && n < MANY + 40);
    for (i = 0; i < n; i++) {
        struct in6_addr *l = &list[i].ifr6_addr.sin6_addr;

        if (memcmp(l, &a, 15) == 0) {
            own++;
            CU_ASSERT_EQUAL(prefix(list[i].ifr_name, l), 79 + l->s6_addr[15]);
        } else if (IN6_IS_ADDR_LINKLOCAL(l)) {
            linklocal++;
            CU_ASSERT_EQUAL(prefix(list[i].ifr_name, l), 64);
        }
    }
    CU_ASSERT_EQUAL(own, MANY);
    printf("\n    %d addresses listed, %d of them link-local\n", n, linklocal);
    for (i = 0; i < MANY; i++) {
        a.s6_addr[15] = i + 1;
        CU_ASSERT_EQUAL(change(&a, -1), 0);
    }
}

/* Each address of a point-to-point interface has its own other end. */
#define PEER_TEST "point-to-point: each address its own other end"

void testIFALIAS6_PEER(void)
{
    static const char *const ours[2] = { "2001:db8:79:1::2", "2001:db8:79:2::2" };
    static const char *const theirs[2] = { "2001:db8:79:1::1", "2001:db8:79:2::1" };
    struct in6_addr before, a, b;
    int i, had = peer(p2p, NULL, &before);

    for (i = 0; i < 2; i++) {
        struct in6_aliasreq ifra;

        bzero(&ifra, sizeof(ifra));
        strcpy(ifra.ifra_name, p2p);
        ifra.ifra_addr.sin6_len = ifra.ifra_dstaddr.sin6_len = ifra.ifra_prefixmask.sin6_len =
            sizeof(struct sockaddr_in6);
        ifra.ifra_addr.sin6_family = ifra.ifra_dstaddr.sin6_family =
            ifra.ifra_prefixmask.sin6_family = AF_INET6;
        ifra.ifra_addr.sin6_addr = addr(ours[i]);
        ifra.ifra_dstaddr.sin6_addr = addr(theirs[i]);
        setmask(&ifra.ifra_prefixmask.sin6_addr, 64 + i);
        ifra.ifra_lifetime.ia6t_vltime = ifra.ifra_lifetime.ia6t_pltime = 0xffffffff;
        CU_ASSERT_EQUAL(IoctlSocket(s6, SIOCAIFADDR_IN6, (char *)&ifra), 0);
    }
    for (i = 0; i < 2; i++) {
        a = addr(ours[i]);
        b = addr(theirs[i]);
        CU_ASSERT_EQUAL(prefix(p2p, &a), 64 + i);
        CU_ASSERT_EQUAL(peer(p2p, &a, &a), 0);
        CU_ASSERT_EQUAL(memcmp(&a, &b, sizeof(a)), 0);
    }
    if (had == 0) {                     /* the first address is not ours */
        CU_ASSERT_EQUAL(peer(p2p, NULL, &a), 0);
        CU_ASSERT_EQUAL(memcmp(&a, &before, sizeof(a)), 0);
    }
    for (i = 0; i < 2; i++) {
        struct in6_aliasreq ifra;

        bzero(&ifra, sizeof(ifra));
        strcpy(ifra.ifra_name, p2p);
        ifra.ifra_addr.sin6_len = sizeof(ifra.ifra_addr);
        ifra.ifra_addr.sin6_family = AF_INET6;
        ifra.ifra_addr.sin6_addr = addr(ours[i]);
        CU_ASSERT_EQUAL(IoctlSocket(s6, SIOCDIFADDR_IN6, (char *)&ifra), 0);
    }
}

/* lo0 is not one: there is no other end to tell. */
void testIFALIAS6_NOPEER(void)
{
    struct in6_addr a = addr("::1"), b;

    CU_ASSERT_EQUAL(peer("lo0", NULL, &b), EINVAL);
    CU_ASSERT_EQUAL(peer("lo0", &a, &b), EINVAL);
}

int main(void)
{
    CU_pSuite p;

    SocketBase = OpenLibrary("bsdsocket.library", 4);
    if (SocketBase == NULL) {
        printf("bsdsocket.library not available - skipping IFALIAS6 tests\n");
        return 0;
    }
    if (st_skip_program("IFALIAS6", ST_V6)) {
        CloseLibrary(SocketBase);
        return 0;
    }
    if (CU_initialize_registry() != CUE_SUCCESS) {
        CloseLibrary(SocketBase);
        return CU_get_error();
    }
    p = CU_add_suite("IFALIAS6_Suite", init_suite, clean_suite);
    if (p == NULL ||
        !CU_add_test(p, "an alias named: its own prefix", testIFALIAS6_NAMED) ||
        !CU_add_test(p, "nothing or another address named: the first's", testIFALIAS6_FIRST) ||
        !CU_add_test(p, "one deleted: the others keep theirs", testIFALIAS6_DELETED) ||
        !CU_add_test(p, "many aliases, and link-local ones", testIFALIAS6_LIST) ||
        !CU_add_test(p, "not point-to-point: no other end", testIFALIAS6_NOPEER) ||
        (find_p2p() && !CU_add_test(p, PEER_TEST, testIFALIAS6_PEER)))
    {
        CU_cleanup_registry();
        CloseLibrary(SocketBase);
        return CU_get_error();
    }
    if (p2p[0] == '\0')
        printf("SKIP %s: no point-to-point interface\n", PEER_TEST);
    CU_basic_set_mode(CU_BRM_VERBOSE);
    CU_basic_run_tests();
    CU_basic_set_mode(CU_BRM_SILENT);
    CU_automated_package_name_set("NetUnitTests");
    CU_set_output_filename("Net-IFALIAS6");
    CU_automated_enable_junit_xml(CU_TRUE);
    CU_automated_run_tests();
    CU_cleanup_registry();
    CloseLibrary(SocketBase);
    return CU_get_error();
}
