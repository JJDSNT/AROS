/*	$KAME: getifaddrs.c,v 1.9 2005/11/14 16:53:20 sonic Exp $	*/

/*
 * Copyright (C) 1995, 1999
 *	Berkeley Software Design, Inc.  All rights reserved.
 * Copyright (C) 2005 - 2006
 *	Pavel Fedin
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 *
 * THIS SOFTWARE IS PROVIDED BY Berkeley Software Design, Inc. ``AS IS'' AND
 * ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 * ARE DISCLAIMED.  IN NO EVENT SHALL Berkeley Software Design, Inc. BE LIABLE
 * FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
 * DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS
 * OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION)
 * HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT
 * LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY
 * OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF
 * SUCH DAMAGE.
 *
 *	BSDI getifaddrs.c,v 2.12 2000/02/23 14:51:59 dab Exp
 */
/*
 * The interfaces and their addresses, read from the stack's own lists
 * (ifnet, if_addrlist) in one go. Those lists are the one inventory there
 * is: SIOCGIFCONF and SIOCGLIFADDR give what is in them too, but into a
 * buffer of the caller's and without a word when it is too small. What else
 * is to list addresses (a getifaddrs() for programs, a NET_RT_IFLIST dump)
 * is to be made from this one's result.
 *
 * Every interface starts with its link-level address (if_attach()), which
 * has its name and index; then come its IPv4 and IPv6 addresses. Each entry
 * has the interface's name and flags. ifa_netmask is NULL for the link-level
 * address, else a whole address of the family. ifa_dstaddr is the other end
 * on a point-to-point interface, the broadcast address (ifa_broadaddr) on a
 * broadcast one, and NULL where there is none. ifa_data is a copy of the
 * interface's if_data with the link-level address, else NULL. A link-local
 * IPv6 address has its interface's index in sin6_scope_id.
 */

#include <conf.h>
#include <sys/cdefs.h>
#include <sys/types.h>
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/errno.h>
#include <sys/malloc.h>
#include <sys/socket.h>
#include <sys/synch.h>
#include <net/if.h>
#include <net/if_dl.h>
#include <net/if_protos.h>
#include <net/route.h>
#include <netinet/in.h>

#include <api/amiga_api.h>
#include <api/ifaddrs.h>
#include <api/amiga_libcallentry.h>

/* what an address takes, the next one aligned */
#define	SA_ROOM(sa)	(((sa)->sa_len + sizeof(long) - 1) & ~(sizeof(long) - 1))

static struct sockaddr *
otherend(const struct ifnet *ifp, const struct ifaddr *ifa)
{
    struct sockaddr *sa = ifa->ifa_dstaddr;     /* or ifa_broadaddr: one field */

    if(sa == NULL || sa->sa_family != ifa->ifa_addr->sa_family ||
            !(ifp->if_flags & (sa->sa_family == AF_INET6 ? IFF_POINTOPOINT :
                               IFF_POINTOPOINT | IFF_BROADCAST)))
        return NULL;
    return sa;
}

/* Copy sa to *to and move that past it. A netmask may be shorter than its
 * address, and of no family: it gets those of addr. */
static struct sockaddr *
putaddr(char **to, const struct sockaddr *sa, const struct sockaddr *addr)
{
    struct sockaddr *copy = (struct sockaddr *)*to;

    bcopy(sa, copy, MIN(sa->sa_len, addr->sa_len));
    copy->sa_len = addr->sa_len;
    copy->sa_family = addr->sa_family;
    *to += SA_ROOM(addr);
    return copy;
}

/* The same, for an address of the interface or its other end */
static struct sockaddr *
putzoned(char **to, const struct sockaddr *sa, const struct ifnet *ifp)
{
    struct sockaddr *copy = putaddr(to, sa, sa);
    struct sockaddr_in6 *sin6 = (struct sockaddr_in6 *)copy;

    if(sa->sa_family == AF_INET6 && IN6_IS_ADDR_LINKLOCAL(&sin6->sin6_addr))
        sin6->sin6_scope_id = ifp->if_index;
    return copy;
}

/* The caller holds the API lock and gets an errno value. */
int
if_getaddrs(struct ifaddrs **pif)
{
    struct ifnet *ifp;
    struct ifaddr *ifa;
    struct ifaddrs *list = NULL, *ift;
    unsigned long n = 0, room = 0, names = 0, nif = 0, lsize = 0;
    struct if_data *ifd;
    char *data, *name;
    spl_t s;

    *pif = NULL;
    s = splimp();
    for(ifp = ifnet; ifp; ifp = ifp->if_next) {
        names += IFNAMSIZ;
        nif++;
        for(ifa = ifp->if_addrlist; ifa; ifa = ifa->ifa_next) {
            n++;
            room += 3 * SA_ROOM(ifa->ifa_addr);     /* itself, netmask, other end */
        }
    }
    if(n != 0) {
        /* the entries, each interface's if_data, the addresses, the names */
        lsize = roundup(n * sizeof(*list), __alignof__(struct if_data));
        room += nif * sizeof(*ifd);
        list = bsd_malloc(lsize + room + names, M_TEMP, M_WAITOK);
        if(list == NULL) {
            splx(s);
            return (ENOMEM);
        }
        bzero(list, lsize + room + names);
    }
    ift = list;
    ifd = (struct if_data *)((char *)list + lsize);
    data = (char *)(ifd + nif);
    name = (char *)ifd + room;
    for(ifp = ifnet; ifp; ifp = ifp->if_next) {
        if_fullname(ifp, name, IFNAMSIZ);
        for(ifa = ifp->if_addrlist; ifa; ifa = ifa->ifa_next, ift++) {
            const struct sockaddr *addr = ifa->ifa_addr, *other = otherend(ifp, ifa);

            ift->ifa_next = --n != 0 ? ift + 1 : NULL;
            ift->ifa_name = name;
            ift->ifa_flags = ifp->if_flags;
            ift->ifa_addrflags = ifa->ifa_flags;
            ift->ifa_metric = ifa->ifa_metric;
            ift->ifa_addr = putzoned(&data, addr, ifp);
            if(ifa == ifp->if_addrlist) {
                *ifd = ifp->if_data;
                ift->ifa_data = ifd++;
            }
            if(addr->sa_family != AF_LINK && ifa->ifa_netmask != NULL)
                ift->ifa_netmask = putaddr(&data, ifa->ifa_netmask, addr);
            if(other != NULL)
                ift->ifa_dstaddr = putzoned(&data, other, ifp);
        }
        name += IFNAMSIZ;
    }
    splx(s);
    *pif = list;
    return (0);
}

int
getifaddrs(struct ifaddrs **pif, struct SocketBase *SocketBase)
{
    int error;

    ObtainSyscallSemaphore(SocketBase);
    error = if_getaddrs(pif);
    ReleaseSyscallSemaphore(SocketBase);
    if(error) {
        writeErrnoValue(SocketBase, error);
        return (-1);
    }
    return (0);
}

void
freeifaddrs(struct ifaddrs *ifp)
{

    if(ifp != NULL)
        bsd_free(ifp, M_TEMP);
}

/* As the routing socket's: room for sa in a message, the next one aligned */
#define	SA_MSG(sa)	((sa) != NULL ? SA_ROOM(sa) : 0)

/*
 * The NET_RT_IFLIST sysctl, as the BSDs answer it: for each interface (only
 * that of the given index, if not 0) an RTM_IFINFO message with its flags,
 * if_data and link-level address, then an RTM_NEWADDR one for each of its
 * addresses (only those of family af, if not 0). The addresses in a message
 * are in the order of their RTAX_ numbers. Every message starts and ends
 * aligned to a long.
 *
 * With no buffer *oldlenp becomes what one needs, and a tenth more, as the
 * list may grow in between. In a buffer too small are the messages that fit,
 * whole, *oldlenp is their length, and the result is ENOMEM.
 */
int
sysctl_iflist(int af, int index, void *oldp, size_t *oldlenp)
{
    struct ifaddrs *list, *ift;
    size_t done = 0;
    int error, ifindex = 0;

    if((error = if_getaddrs(&list)) != 0)
        return (error);
    for(ift = list; ift; ift = ift->ifa_next) {
        const struct sockaddr *sas[3];
        union {
            struct if_msghdr ifm;
            struct ifa_msghdr ifam;
        } h;
        size_t hlen, len;
        int i;

        bzero(&h, sizeof(h));
        if(ift->ifa_addr->sa_family == AF_LINK) {
            ifindex = ((struct sockaddr_dl *)ift->ifa_addr)->sdl_index;
            sas[0] = ift->ifa_addr;
            sas[1] = sas[2] = NULL;
            hlen = sizeof(h.ifm);
        } else {
            if(af != 0 && af != ift->ifa_addr->sa_family)
                continue;
            sas[0] = ift->ifa_netmask;
            sas[1] = ift->ifa_addr;
            sas[2] = ift->ifa_dstaddr;
            hlen = sizeof(h.ifam);
        }
        if(index != 0 && index != ifindex)
            continue;
        len = roundup(hlen + SA_MSG(sas[0]) + SA_MSG(sas[1]) + SA_MSG(sas[2]),
                      sizeof(long));
        if(oldp != NULL) {
            char *to = (char *)oldp + done;

            if(len > *oldlenp - done) {
                error = ENOMEM;
                break;
            }
            if(ift->ifa_addr->sa_family == AF_LINK) {
                h.ifm.ifm_msglen = len;
                h.ifm.ifm_version = RTM_VERSION;
                h.ifm.ifm_type = RTM_IFINFO;
                h.ifm.ifm_addrs = RTA_IFP;
                h.ifm.ifm_flags = ift->ifa_flags;
                h.ifm.ifm_index = ifindex;
                h.ifm.ifm_data = *(struct if_data *)ift->ifa_data;
            } else {
                h.ifam.ifam_msglen = len;
                h.ifam.ifam_version = RTM_VERSION;
                h.ifam.ifam_type = RTM_NEWADDR;
                h.ifam.ifam_addrs = RTA_IFA | (sas[0] ? RTA_NETMASK : 0) |
                                    (sas[2] ? RTA_BRD : 0);
                h.ifam.ifam_flags = ift->ifa_addrflags;
                h.ifam.ifam_index = ifindex;
                h.ifam.ifam_metric = ift->ifa_metric;
            }
            bzero(to, len);
            bcopy(&h, to, hlen);
            to += hlen;
            for(i = 0; i < 3; i++)
                if(sas[i] != NULL) {
                    bcopy(sas[i], to, sas[i]->sa_len);
                    to += SA_ROOM(sas[i]);
                }
        }
        done += len;
    }
    freeifaddrs(list);
    *oldlenp = oldp != NULL ? done : done + done / 10;
    return (error);
}
