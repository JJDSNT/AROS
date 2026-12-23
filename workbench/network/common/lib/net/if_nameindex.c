/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    The names and the indices of the interfaces (RFC 3493, POSIX), from the
    list getifaddrs() makes.
*/

/****** net.lib/if_nameindex **************************************************

    NAME
        if_nametoindex, if_indextoname, if_nameindex, if_freenameindex -
        the network interfaces' names and indices

    SYNOPSIS
        #include <sys/types.h>
        #include <sys/socket.h>
        #include <net/if.h>

        unsigned int if_nametoindex(const char *ifname);
        char *if_indextoname(unsigned int ifindex, char *ifname);
        struct if_nameindex *if_nameindex(void);
        void if_freenameindex(struct if_nameindex *ptr);

    FUNCTION
        if_nametoindex() gives the index of the interface of that name;
        if_indextoname() puts the name of the interface of that index in
        ifname, which has room for IFNAMSIZ bytes, and returns it.

        if_nameindex() gives all interfaces, as they are at one moment: an
        array whose last entry has if_index 0 and if_name NULL. It is given
        back with if_freenameindex().

        An index is never 0, and that of an interface that was removed is
        not given to another while the stack runs.

        Any task may call them. No library base is needed.

    RESULT
        0 from if_nametoindex() and NULL from the others when they fail,
        with the reason in errno.

    ERRORS
        ENXIO           there is no such interface
        and those of getifaddrs().

    SEE ALSO
        getifaddrs()

******************************************************************************/

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include <sys/types.h>
#include <sys/socket.h>
#include <net/if.h>
#include <net/if_dl.h>
#include <ifaddrs.h>

/* Weak, as getifaddrs() is and for the same reason. The list is the
 * library's own getifaddrs()'s: a program's may leave AF_LINK out. */
unsigned int if_nametoindex(const char *ifname) __attribute__((weak));
char *if_indextoname(unsigned int ifindex, char *ifname) __attribute__((weak));
struct if_nameindex *if_nameindex(void) __attribute__((weak));
void if_freenameindex(struct if_nameindex *ptr) __attribute__((weak));
int __net_getifaddrs(struct ifaddrs **ifap);

/* The index of an interface's own entry; 0 for one of its addresses. */
static unsigned int link_index(const struct ifaddrs *ifa)
{
    return ifa->ifa_addr->sa_family == AF_LINK ?
           ((const struct sockaddr_dl *)ifa->ifa_addr)->sdl_index : 0;
}

unsigned int if_nametoindex(const char *ifname)
{
    struct ifaddrs *list, *ifa;
    unsigned int index = 0;

    if (__net_getifaddrs(&list) != 0)
        return 0;
    for (ifa = list; ifa != NULL && index == 0; ifa = ifa->ifa_next)
        if (strcmp(ifa->ifa_name, ifname) == 0)
            index = link_index(ifa);
    free(list);
    if (index == 0)
        errno = ENXIO;
    return index;
}

char *if_indextoname(unsigned int ifindex, char *ifname)
{
    struct ifaddrs *list, *ifa;

    if (__net_getifaddrs(&list) != 0)
        return NULL;
    for (ifa = list; ifa != NULL; ifa = ifa->ifa_next)
        if (ifindex != 0 && link_index(ifa) == ifindex)
            break;
    if (ifa != NULL)
        strlcpy(ifname, ifa->ifa_name, IFNAMSIZ);
    free(list);
    if (ifa == NULL) {
        errno = ENXIO;
        return NULL;
    }
    return ifname;
}

struct if_nameindex *if_nameindex(void)
{
    struct ifaddrs *list, *ifa;
    struct if_nameindex *array, *entry;
    size_t n = 1, names = 0;
    char *name;

    if (__net_getifaddrs(&list) != 0)
        return NULL;
    for (ifa = list; ifa != NULL; ifa = ifa->ifa_next)
        if (link_index(ifa) != 0) {
            n++;
            names += strlen(ifa->ifa_name) + 1;
        }
    if ((array = malloc(n * sizeof(*array) + names)) != NULL) {
        name = (char *)(array + n);
        for (ifa = list, entry = array; ifa != NULL; ifa = ifa->ifa_next)
            if (link_index(ifa) != 0) {
                entry->if_index = link_index(ifa);
                entry->if_name = strcpy(name, ifa->ifa_name);
                name += strlen(name) + 1;
                entry++;
            }
        entry->if_index = 0;
        entry->if_name = NULL;
    }
    free(list);
    if (array == NULL)
        errno = ENOMEM;
    return array;
}

void if_freenameindex(struct if_nameindex *ptr)
{
    free(ptr);
}
