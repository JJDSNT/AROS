/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    getifaddrs() and freeifaddrs(), from the stack's NET_RT_IFLIST sysctl.
*/

/****** net.lib/getifaddrs ****************************************************

    NAME
        getifaddrs, freeifaddrs - the network interfaces and their addresses

    SYNOPSIS
        #include <sys/types.h>
        #include <sys/socket.h>
        #include <ifaddrs.h>

        int getifaddrs(struct ifaddrs **ifap);
        void freeifaddrs(struct ifaddrs *ifa);

    FUNCTION
        getifaddrs() makes a list with an entry for every address of every
        interface, as it is at one moment. An interface's first entry is its
        link-level address (AF_LINK), whose ifa_data is a struct if_data
        (<net/if.h>); ifa_data is NULL in the others. A link-local IPv6
        address has its interface's index in sin6_scope_id.

        The list is the program's own memory: it stays when the stack ends
        and is given back, whole, with freeifaddrs().

        Any task may call it. No library base is needed.

    RESULT
        0 and the list in *ifap, or -1 with the reason in errno and NULL in
        *ifap. The list is never a part of what there is.

    ERRORS
        ENOSYS          there is no stack running, or not one with a
                        miami.library
        EOPNOTSUPP      the stack is too old to give the list
        ENOMEM          there is not enough memory
        ENOTSUP         the program's freeifaddrs() is not this library's

    NOTES
        Both functions are weak: a program that has its own pair, or gets one
        from another library, uses that. It has to be the pair. If the link
        took only freeifaddrs() from elsewhere, that one would be given memory
        it knows nothing of; getifaddrs() then fails with ENOTSUP and
        allocates nothing.

******************************************************************************/

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include <exec/types.h>
#include <proto/exec.h>
#include <sys/types.h>
#include <sys/param.h>
#include <sys/socket.h>
#include <sys/sysctl.h>
#include <net/if.h>
#include <net/if_dl.h>
#include <net/route.h>
#include <ifaddrs.h>
#include <defines/miami.h>

/* Weak: a program that brings its own pair (Rust's std has one) keeps it,
 * wherever this library stands in the link. */
int getifaddrs(struct ifaddrs **ifap) __attribute__((weak));
int __net_getifaddrs(struct ifaddrs **ifap);    /* this library's, for the library */
void __net_freeifaddrs(struct ifaddrs *ifa);    /* never another's */
void freeifaddrs(struct ifaddrs *ifa) __attribute__((weak, alias("__net_freeifaddrs")));

#define TRIES   5       /* while the list grows between its size and itself */

/* what an address takes, the next one aligned */
#define ROOM(n) (((n) + sizeof(long) - 1) & ~(sizeof(long) - 1))

/* The messages, malloc()ed, and their length. 0 or an errno value. */
static int iflist(char **bufp, LONG *lenp)
{
    LONG name[6] = { CTL_NET, PF_ROUTE, 0, 0, NET_RT_IFLIST, 0 };
    struct Library *MiamiBase = OpenLibrary((CONST_STRPTR)"miami.library", 0);
    char *buf = NULL;
    int error = ENOSYS, i;

    if (MiamiBase == NULL)
        return error;
    for (i = 0; i < TRIES; i++) {
        LONG len = 0;

        if ((error = MiamiSysCtl(name, 6, NULL, &len, NULL, 0, 0)) != 0)
            break;
        if ((buf = malloc(len > 0 ? len : 1)) == NULL) {
            error = ENOMEM;
            break;
        }
        if ((error = MiamiSysCtl(name, 6, buf, &len, NULL, 0, 0)) == 0) {
            *bufp = buf;
            *lenp = len;
            break;
        }
        free(buf);
        if (error != ENOMEM)
            break;
    }
    CloseLibrary(MiamiBase);
    return error;
}

/* Where the entries go; on the first pass (list NULL) only counted. */
struct out {
    struct ifaddrs *list;
    struct if_data *data;
    char           *addrs, *names;
    size_t          n, ndata, addrsize, namesize;
};

static struct sockaddr *putaddr(struct out *o, const struct sockaddr *sa)
{
    struct sockaddr *copy = NULL;

    if (sa == NULL)
        return NULL;
    if (o->list != NULL) {
        copy = (struct sockaddr *)(o->addrs + o->addrsize);
        memcpy(copy, sa, sa->sa_len);
    }
    o->addrsize += ROOM(sa->sa_len);
    return copy;
}

static void walk(struct out *o, const char *buf, LONG len)
{
    const char *p, *end = buf + len;
    char *name = NULL;
    unsigned int flags = 0;
    int msglen;

    o->n = o->ndata = o->addrsize = o->namesize = 0;
    for (p = buf; p < end; p += msglen) {
        const struct if_msghdr *ifm = (const struct if_msghdr *)p;
        const struct ifa_msghdr *ifam = (const struct ifa_msghdr *)p;
        const struct sockaddr *sa[RTAX_MAX], *addr;
        struct ifaddrs *ifa = o->list != NULL ? o->list + o->n : NULL;
        const char *at;
        int addrs, i;

        if ((msglen = ifm->ifm_msglen) == 0)
            break;
        if (ifm->ifm_version != RTM_VERSION)
            continue;
        if (ifm->ifm_type == RTM_IFINFO) {
            addrs = ifm->ifm_addrs;
            at = (const char *)(ifm + 1);
        } else if (ifm->ifm_type == RTM_NEWADDR) {
            addrs = ifam->ifam_addrs;
            at = (const char *)(ifam + 1);
        } else
            continue;
        for (i = 0; i < RTAX_MAX; i++) {
            sa[i] = NULL;
            if (addrs & (1 << i)) {
                sa[i] = (const struct sockaddr *)at;
                at += ROOM(sa[i]->sa_len);
            }
        }
        addr = sa[ifm->ifm_type == RTM_IFINFO ? RTAX_IFP : RTAX_IFA];
        if (addr == NULL)
            continue;
        if (ifm->ifm_type == RTM_IFINFO) {
            const struct sockaddr_dl *sdl = (const struct sockaddr_dl *)addr;

            flags = ifm->ifm_flags;
            if (ifa != NULL) {
                name = o->names + o->namesize;
                memcpy(name, sdl->sdl_data, sdl->sdl_nlen);
                name[sdl->sdl_nlen] = '\0';
                ifa->ifa_data = memcpy(o->data + o->ndata, &ifm->ifm_data, sizeof(ifm->ifm_data));
            }
            o->namesize += sdl->sdl_nlen + 1;
            o->ndata++;
        } else if (ifa != NULL)
            ifa->ifa_data = NULL;
        addr = putaddr(o, addr);
        sa[RTAX_NETMASK] = putaddr(o, sa[RTAX_NETMASK]);
        sa[RTAX_BRD] = putaddr(o, sa[RTAX_BRD]);
        if (ifa != NULL) {
            ifa->ifa_next = NULL;
            if (o->n > 0)
                ifa[-1].ifa_next = ifa;
            ifa->ifa_name = name;
            ifa->ifa_flags = flags;
            ifa->ifa_addr = (struct sockaddr *)addr;
            ifa->ifa_netmask = (struct sockaddr *)sa[RTAX_NETMASK];
            ifa->ifa_dstaddr = (struct sockaddr *)sa[RTAX_BRD];
        }
        o->n++;
    }
}

int __net_getifaddrs(struct ifaddrs **ifap)
{
    struct out o;
    char *buf;
    LONG len;
    int error;

    *ifap = NULL;
    if ((error = iflist(&buf, &len)) != 0) {
        errno = error;
        return -1;
    }
    o.list = NULL;
    walk(&o, buf, len);
    if (o.n > 0) {
        /* the entries, each interface's if_data, the addresses, the names */
        size_t head = roundup(o.n * sizeof(struct ifaddrs), __alignof__(struct if_data));
        char *block = malloc(head + o.ndata * sizeof(struct if_data) + o.addrsize + o.namesize);

        if (block == NULL) {
            free(buf);
            errno = ENOMEM;
            return -1;
        }
        o.list = (struct ifaddrs *)block;
        o.data = (struct if_data *)(block + head);
        o.addrs = (char *)(o.data + o.ndata);
        o.names = o.addrs + o.addrsize;
        walk(&o, buf, len);
    }
    free(buf);
    *ifap = o.list;
    return 0;
}

int getifaddrs(struct ifaddrs **ifap)
{
    /* another provider's would be given our block */
    if (freeifaddrs != __net_freeifaddrs) {
        *ifap = NULL;
        errno = ENOTSUP;
        return -1;
    }
    return __net_getifaddrs(ifap);
}

void __net_freeifaddrs(struct ifaddrs *ifa)
{
    free(ifa);
}
