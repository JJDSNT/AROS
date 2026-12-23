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
 * broadcast one, and NULL where there is none.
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
#include <net/if_protos.h>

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

int
getifaddrs(struct ifaddrs **pif, struct SocketBase *SocketBase)
{
    struct ifnet *ifp;
    struct ifaddr *ifa;
    struct ifaddrs *list = NULL, *ift;
    unsigned long n = 0, room = 0, names = 0;
    char *data, *name;
    spl_t s;

    *pif = NULL;
    ObtainSyscallSemaphore(SocketBase);
    s = splimp();
    for(ifp = ifnet; ifp; ifp = ifp->if_next) {
        names += IFNAMSIZ;
        for(ifa = ifp->if_addrlist; ifa; ifa = ifa->ifa_next) {
            n++;
            room += 3 * SA_ROOM(ifa->ifa_addr);     /* itself, netmask, other end */
        }
    }
    if(n != 0) {
        list = bsd_malloc(n * sizeof(*list) + room + names, M_TEMP, M_WAITOK);
        if(list == NULL) {
            splx(s);
            ReleaseSyscallSemaphore(SocketBase);
            writeErrnoValue(SocketBase, ENOMEM);
            return (-1);
        }
        bzero(list, n * sizeof(*list) + room + names);
    }
    ift = list;
    data = (char *)(list + n);
    name = data + room;
    for(ifp = ifnet; ifp; ifp = ifp->if_next) {
        if_fullname(ifp, name, IFNAMSIZ);
        for(ifa = ifp->if_addrlist; ifa; ifa = ifa->ifa_next, ift++) {
            const struct sockaddr *addr = ifa->ifa_addr, *other = otherend(ifp, ifa);

            ift->ifa_next = --n != 0 ? ift + 1 : NULL;
            ift->ifa_name = name;
            ift->ifa_flags = ifp->if_flags;
            ift->ifa_addr = putaddr(&data, addr, addr);
            if(addr->sa_family != AF_LINK && ifa->ifa_netmask != NULL)
                ift->ifa_netmask = putaddr(&data, ifa->ifa_netmask, addr);
            if(other != NULL)
                ift->ifa_dstaddr = putaddr(&data, other, addr);
        }
        name += IFNAMSIZ;
    }
    splx(s);
    ReleaseSyscallSemaphore(SocketBase);
    *pif = list;
    return (0);
}

void
freeifaddrs(struct ifaddrs *ifp)
{

    if(ifp != NULL)
        bsd_free(ifp, M_TEMP);
}
