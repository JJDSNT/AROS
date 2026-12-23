/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    CUnit tests for the NET_RT_IFLIST sysctl (MiamiSysCtl()): the interfaces
    and their addresses in the BSDs' routing messages. The list has the
    addresses SIOCGIFCONF has, in its order, with the interface's flags, the
    netmask, the broadcast or other end's address and, for a link-local one,
    the zone; the family and the index choose from it; a buffer of any size
    gets whole messages, and ENOMEM unless it gets them all.

    40 addresses are added to lo0 and deleted again, and one to the first
    point-to-point interface; without one that test is left out.
    Usage:  cunit-net-rtiflist
*/

#define __CONFIG_ROADSHOW__     /* the interface API, inet_pton() */
#include "socktest.h"

#include <errno.h>
#include <stdlib.h>
#include <exec/lists.h>
#include <libraries/bsdsocket.h>
#include <net/if.h>
#include <net/if_dl.h>
#include <net/route.h>
#include <netinet/in_var.h>
#include <sys/sysctl.h>
#include <defines/miami.h>      /* proto/miami.h and __CONFIG_ROADSHOW__ clash */

struct Library *SocketBase = NULL;
struct Library *MiamiBase = NULL;

#define MANY    40
#define ROOM(n) (((n) + sizeof(long) - 1) & ~(sizeof(long) - 1))

static int s6 = -1;
static union { char b[32768]; struct if_msghdr align; } buf;

static int iflist(int af, int index, void *to, LONG *len)
{
    LONG name[6] = { CTL_NET, PF_ROUTE, 0, af, NET_RT_IFLIST, index };

    return MiamiSysCtl(name, 6, to, len, NULL, 0, 0);
}

/* Add or delete an address, plen 128, dst its other end or NULL. */
static int change(int add, const char *ifname, const char *addr, int last, const char *dst)
{
    struct in6_aliasreq ifra;

    bzero(&ifra, sizeof(ifra));
    strcpy(ifra.ifra_name, ifname);
    ifra.ifra_addr.sin6_len = sizeof(ifra.ifra_addr);
    ifra.ifra_addr.sin6_family = AF_INET6;
    inet_pton(AF_INET6, (char *)addr, &ifra.ifra_addr.sin6_addr);
    ifra.ifra_addr.sin6_addr.s6_addr[15] = last;
    if (dst != NULL) {
        ifra.ifra_dstaddr.sin6_len = sizeof(ifra.ifra_dstaddr);
        ifra.ifra_dstaddr.sin6_family = AF_INET6;
        inet_pton(AF_INET6, (char *)dst, &ifra.ifra_dstaddr.sin6_addr);
    }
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
        bad += change(add, "lo0", "2001:db8:79::", i, NULL);
    return bad;
}

/* One message taken apart. */
struct msg {
    int type, index, flags;
    const struct if_data *data;
    const struct sockaddr *sa[RTAX_MAX];
};

/* The message at p of the end - p left into *m: its length, 0 if it is bad. */
static int parse(const char *p, const char *end, struct msg *m)
{
    const struct if_msghdr *ifm = (const struct if_msghdr *)p;
    const struct ifa_msghdr *ifam = (const struct ifa_msghdr *)p;
    const char *at, *stop;
    int i, addrs;

    bzero(m, sizeof(*m));
    if (end - p < (int)sizeof(*ifam) || ifm->ifm_msglen > end - p || ifm->ifm_version != RTM_VERSION ||
        ifm->ifm_msglen % sizeof(long) != 0)
        return 0;
    m->type = ifm->ifm_type;
    if (m->type == RTM_IFINFO) {
        m->index = ifm->ifm_index;
        m->flags = ifm->ifm_flags;
        m->data = &ifm->ifm_data;
        addrs = ifm->ifm_addrs;
        at = (const char *)(ifm + 1);
    } else if (m->type == RTM_NEWADDR) {
        m->index = ifam->ifam_index;
        addrs = ifam->ifam_addrs;
        at = (const char *)(ifam + 1);
    } else
        return 0;
    stop = p + ifm->ifm_msglen;
    for (i = 0; i < RTAX_MAX; i++)
        if (addrs & (1 << i)) {
            m->sa[i] = (const struct sockaddr *)at;
            if (at >= stop || m->sa[i]->sa_len == 0)
                return 0;
            at += ROOM(m->sa[i]->sa_len);
        }
    return at <= stop && stop - at < (int)sizeof(long) ? ifm->ifm_msglen : 0;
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
    many(0);                    /* left by a test that did not end */
    change(0, "lo0", "fe80::79:0", 1, NULL);
    CloseSocket(s6);
    return 0;
}

void testRTIFLIST_NAMES(void)
{
    LONG name[7] = { CTL_NET, PF_ROUTE, 0, 0, NET_RT_IFLIST, 0, 0 };
    LONG len = sizeof(buf), one = 1;

    CU_ASSERT_EQUAL(MiamiSysCtl(name, 5, buf.b, &len, NULL, 0, 0), EISDIR);
    CU_ASSERT_EQUAL(MiamiSysCtl(name, 7, buf.b, &len, NULL, 0, 0), ENOTDIR);
    CU_ASSERT_EQUAL(MiamiSysCtl(name, 6, buf.b, &len, &one, sizeof(one), 0), EPERM);
    CU_ASSERT_EQUAL(MiamiSysCtl(name, 6, buf.b, NULL, NULL, 0, 0), ENOMEM);
    CU_ASSERT_EQUAL(iflist(-1, 0, buf.b, &len), EINVAL);
    CU_ASSERT_EQUAL(iflist(AF_MAX + 1, 0, buf.b, &len), EINVAL);
    name[4] = NET_RT_DUMP;
    CU_ASSERT_EQUAL(MiamiSysCtl(name, 6, buf.b, &len, NULL, 0, 0), EOPNOTSUPP);
}

/* The list beside SIOCGIFCONF's, which has the link-level addresses too. */
static void compare(void)
{
    static union { char b[16384]; struct ifreq align; } conf;
    struct ifconf ifc;
    struct msg m;
    char name[IFNAMSIZ] = "";
    LONG len = sizeof(buf);
    int at = 0, cat = 0, n, msgs = 0, same = 0, wrong = 0, index = 0;

    ifc.ifc_len = sizeof(conf);
    ifc.ifc_buf = conf.b;
    CU_ASSERT_EQUAL_FATAL(IoctlSocket(s6, SIOCGIFCONF, (char *)&ifc), 0);
    CU_ASSERT_EQUAL_FATAL(iflist(0, 0, buf.b, &len), 0);
    while (at < len && cat < ifc.ifc_len) {
        struct ifreq *ifr = (struct ifreq *)(conf.b + cat), ask;
        const struct sockaddr *want = &ifr->ifr_addr, *got;

        if ((n = parse(buf.b + at, buf.b + len, &m)) == 0)
            break;
        at += n;
        cat += sizeof(ifr->ifr_name) + (want->sa_len > sizeof(*want) ? want->sa_len : sizeof(*want));
        msgs++;
        bzero(&ask, sizeof(ask));
        strncpy(ask.ifr_name, ifr->ifr_name, sizeof(ask.ifr_name) - 1);
        if (m.type == RTM_IFINFO) {
            const struct sockaddr_dl *sdl = (const struct sockaddr_dl *)(got = m.sa[RTAX_IFP]);

            index = m.index;
            if (got == NULL || sdl->sdl_index != index || if_indextoname(index, name) == NULL ||
                IoctlSocket(s6, SIOCGIFFLAGS, (char *)&ask) != 0 ||
                (unsigned short)m.flags != (unsigned short)ask.ifr_flags ||
                IoctlSocket(s6, SIOCGIFMTU, (char *)&ask) != 0 || m.data->ifi_mtu != (u_long)ask.ifr_mtu)
                wrong++;
        } else {
            const struct sockaddr *mask = m.sa[RTAX_NETMASK];

            got = m.sa[RTAX_IFA];
            if (got == NULL || m.index != index ||
                (mask != NULL && (mask->sa_len != got->sa_len || mask->sa_family != got->sa_family)))
                wrong++;
        }
        if (got == NULL || strcmp(name, ifr->ifr_name) != 0 || got->sa_family != want->sa_family)
            continue;
        if (got->sa_family == AF_INET6) {
            const struct sockaddr_in6 *g = (const struct sockaddr_in6 *)got;
            int ll = IN6_IS_ADDR_LINKLOCAL(&g->sin6_addr);

            same += memcmp(&g->sin6_addr, &((const struct sockaddr_in6 *)want)->sin6_addr, 16) == 0;
            if (g->sin6_scope_id != (ll ? (unsigned)index : 0))
                wrong++;
        } else      /* SIOCGIFCONF's sa_len is rounded up */
            same += got->sa_len <= want->sa_len && memcmp(got->sa_data, want->sa_data, got->sa_len - 2) == 0;
    }
    printf("\n    %d messages, %d as SIOCGIFCONF, %d wrong; read %d of %d and %d of %d\n", msgs, same,
           wrong, at, (int)len, cat, (int)ifc.ifc_len);
    CU_ASSERT(msgs > 1);
    CU_ASSERT_EQUAL(same, msgs);
    CU_ASSERT_EQUAL(wrong, 0);
    CU_ASSERT_EQUAL(at, len);
    CU_ASSERT_EQUAL(cat, ifc.ifc_len);
}

void testRTIFLIST_CONTENT(void)
{
    /* a link-local address, whatever the interfaces have */
    CU_ASSERT_EQUAL(change(1, "lo0", "fe80::79:0", 1, NULL), 0);
    compare();
    CU_ASSERT_EQUAL(many(1), 0);
    compare();
    CU_ASSERT_EQUAL(many(0), 0);
    CU_ASSERT_EQUAL(change(0, "lo0", "fe80::79:0", 1, NULL), 0);
    compare();
}

/* Messages of the list by kind; other: of a family or interface not asked for. */
static void count(int af, int index, int *ifs, int *addrs, int *other)
{
    LONG len = sizeof(buf);
    struct msg m;
    int at, n;

    *ifs = *addrs = *other = 0;
    CU_ASSERT_EQUAL_FATAL(iflist(af, index, buf.b, &len), 0);
    for (at = 0; at < len; at += n) {
        n = parse(buf.b + at, buf.b + len, &m);
        CU_ASSERT_FATAL(n > 0);
        if (m.type == RTM_IFINFO)
            (*ifs)++;
        else {
            CU_ASSERT_PTR_NOT_NULL_FATAL(m.sa[RTAX_IFA]);
            (*addrs)++;
            *other += af != 0 && m.sa[RTAX_IFA]->sa_family != af;
        }
        *other += index != 0 && m.index != index;
    }
}

void testRTIFLIST_FILTERS(void)
{
    int lo = if_nametoindex("lo0"), ifs, addrs, i4, a4, i6, a6, i, a, other;

    CU_ASSERT(lo > 0);
    CU_ASSERT_EQUAL(change(1, "lo0", "2001:db8:79::", 1, NULL), 0);
    count(0, 0, &ifs, &addrs, &other);
    count(AF_INET, 0, &i4, &a4, &other);
    CU_ASSERT_EQUAL(other, 0);
    count(AF_INET6, 0, &i6, &a6, &other);
    CU_ASSERT_EQUAL(other, 0);
    printf("\n    interfaces %d, addresses %d: IPv4 %d, IPv6 %d\n", ifs, addrs, a4, a6);
    CU_ASSERT(ifs > 0 && i4 == ifs && i6 == ifs);
    CU_ASSERT(a4 > 0 && a6 > 0 && a4 + a6 == addrs);
    count(AF_LINK, 0, &i, &a, &other);
    CU_ASSERT(i == ifs && a == 0);
    count(0, lo, &i, &a, &other);
    CU_ASSERT(i == 1 && a > 0 && a <= addrs && other == 0);
    count(AF_INET6, lo, &i, &a, &other);
    CU_ASSERT(i == 1 && a > 0 && other == 0);
    count(0, 9999, &i, &a, &other);
    CU_ASSERT(i == 0 && a == 0);
    CU_ASSERT_EQUAL(change(0, "lo0", "2001:db8:79::", 1, NULL), 0);
}

void testRTIFLIST_SIZES(void)
{
    static union { char b[32768]; struct if_msghdr align; } part;
    LONG whole = sizeof(buf), need = 0, size;
    struct msg m;
    int bad = 0, at, n, r;

    CU_ASSERT_EQUAL(many(1), 0);
    CU_ASSERT_EQUAL(iflist(0, 0, NULL, &need), 0);
    CU_ASSERT_EQUAL_FATAL(iflist(0, 0, buf.b, &whole), 0);
    printf("\n    %d bytes, %d asked for\n", (int)whole, (int)need);
    CU_ASSERT(whole > 0 && need > whole);
    for (size = 0; size <= whole + 1; size++) {
        LONG len = size;

        memset(part.b, 0xa5, size + 16);
        r = iflist(0, 0, part.b, &len);
        for (at = 0; at < len && (n = parse(part.b + at, part.b + len, &m)) > 0; at += n)
            ;
        n = at < whole ? ((struct if_msghdr *)(buf.b + at))->ifm_msglen : 0;    /* the next one */
        if (r != (size < whole ? ENOMEM : 0) || len > size || at != len ||
            (size < whole ? len + n <= size : len != whole))
            bad++;
        for (at = len; at < size + 16; at++)
            if ((unsigned char)part.b[at] != 0xa5) {
                bad++;
                break;
            }
    }
    CU_ASSERT_EQUAL(bad, 0);
    CU_ASSERT_EQUAL(many(0), 0);
}

/* The other end of a point-to-point address, and none where there is none;
 * lo0's own address says it has none. */
void testRTIFLIST_OTHEREND(void)
{
    char p2p[IFNAMSIZ] = "";
    LONG len = sizeof(buf);
    struct in6_addr here, there;
    struct msg m;
    int at, n, flags = 0, found = 0, wrong = 0, bcast = 0;

    CU_ASSERT_EQUAL_FATAL(iflist(AF_LINK, 0, buf.b, &len), 0);
    for (at = 0; at < len && (n = parse(buf.b + at, buf.b + len, &m)) > 0; at += n)
        if ((m.flags & IFF_POINTOPOINT) && p2p[0] == '\0')
            if_indextoname(m.index, p2p);
    if (p2p[0] == '\0')
        printf("\n    no point-to-point interface: its other end is not tested\n");
    else
        CU_ASSERT_EQUAL(change(1, p2p, "2001:db8:7a::", 1, "2001:db8:7a::2"), 0);
    inet_pton(AF_INET6, "2001:db8:7a::1", &here);
    inet_pton(AF_INET6, "2001:db8:7a::2", &there);
    len = sizeof(buf);
    CU_ASSERT_EQUAL_FATAL(iflist(0, 0, buf.b, &len), 0);
    for (at = 0; at < len && (n = parse(buf.b + at, buf.b + len, &m)) > 0; at += n) {
        const struct sockaddr *a = m.sa[RTAX_IFA], *o = m.sa[RTAX_BRD];

        if (m.type == RTM_IFINFO) {
            flags = m.flags;
            continue;
        }
        if (a == NULL)
            continue;
        if (o != NULL && (o->sa_family != a->sa_family || !(flags & (IFF_POINTOPOINT | IFF_BROADCAST))))
            wrong++;
        if (a->sa_family == AF_INET && (flags & IFF_BROADCAST) && o != NULL)
            bcast++;
        if (a->sa_family == AF_INET6 && memcmp(&((struct sockaddr_in6 *)a)->sin6_addr, &here, 16) == 0)
            found = o != NULL && memcmp(&((struct sockaddr_in6 *)o)->sin6_addr, &there, 16) == 0;
    }
    printf("\n    %s: other end %s; broadcast addresses %d\n", p2p[0] ? p2p : "-", found ? "found" : "not found", bcast);
    CU_ASSERT_EQUAL(wrong, 0);
    if (p2p[0] != '\0') {
        CU_ASSERT(found);
        CU_ASSERT_EQUAL(change(0, p2p, "2001:db8:7a::", 1, NULL), 0);
    }
}

int main(void)
{
    CU_pSuite p;

    SocketBase = OpenLibrary("bsdsocket.library", 4);
    MiamiBase = OpenLibrary("miami.library", 0);
    if (SocketBase == NULL || MiamiBase == NULL) {
        printf("bsdsocket.library or miami.library not available - skipping RTIFLIST tests\n");
        if (SocketBase != NULL)
            CloseLibrary(SocketBase);
        if (MiamiBase != NULL)
            CloseLibrary(MiamiBase);
        return 0;
    }
    if (st_skip_program("RTIFLIST", ST_V6)) {
        CloseLibrary(MiamiBase);
        CloseLibrary(SocketBase);
        return 0;
    }
    if (CU_initialize_registry() != CUE_SUCCESS) {
        CloseLibrary(MiamiBase);
        CloseLibrary(SocketBase);
        return CU_get_error();
    }
    p = CU_add_suite("RTIFLIST_Suite", init_suite, clean_suite);
    if (p == NULL ||
        !CU_add_test(p, "names that are refused", testRTIFLIST_NAMES) ||
        !CU_add_test(p, "the list is SIOCGIFCONF's", testRTIFLIST_CONTENT) ||
        !CU_add_test(p, "by family and by interface", testRTIFLIST_FILTERS) ||
        !CU_add_test(p, "buffers of every size", testRTIFLIST_SIZES) ||
        !CU_add_test(p, "other ends", testRTIFLIST_OTHEREND))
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
    CU_set_output_filename("Net-RTIFLIST");
    CU_automated_enable_junit_xml(CU_TRUE);
    CU_automated_run_tests();
    CU_cleanup_registry();
    CloseLibrary(MiamiBase);
    CloseLibrary(SocketBase);
    return CU_get_error();
}
