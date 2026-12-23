#ifndef _IFADDRS_H_
#define _IFADDRS_H_

/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    getifaddrs(): the network interfaces and their addresses. The structure
    is the BSDs'. The functions are in libnet.a (-lnet).
*/

#include <sys/cdefs.h>

struct sockaddr;

struct ifaddrs {
    struct ifaddrs  *ifa_next;
    char            *ifa_name;      /* the interface's name */
    unsigned int     ifa_flags;     /* its IFF_ flags */
    struct sockaddr *ifa_addr;
    struct sockaddr *ifa_netmask;   /* NULL if there is none */
    struct sockaddr *ifa_dstaddr;   /* the other end's, or the broadcast
                                       address; NULL if there is none */
    void            *ifa_data;      /* struct if_data, with an AF_LINK address */
};

/* <net/if.h> may have it already */
#ifndef ifa_broadaddr
#define ifa_broadaddr ifa_dstaddr
#endif

__BEGIN_DECLS
int getifaddrs(struct ifaddrs **ifap);
void freeifaddrs(struct ifaddrs *ifa);
__END_DECLS

#endif /* _IFADDRS_H_ */
