/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    CUnit tests for ioctl() (posixc) on a socket: it answers as IoctlSocket()
    does, with the same errors, on requests about interfaces and on those
    about the socket, also from a task that has no base of its own. Where
    IoctlSocket()'s types are not those portable programs have, ioctl() has
    theirs: FIONREAD and SIOCATMARK write an int and no more. The owner's
    requests, which take a struct Task *, are refused.
    Usage:  cunit-net-ioctl
*/

#include "socktest.h"

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <dos/dostags.h>
#include <proto/dos.h>
#include <sys/ioctl.h>
#include <net/if.h>
#include <net/route.h>

struct Library *SocketBase = NULL;

static int s = -1;

int init_suite(void)
{
    return (s = socket(AF_INET, SOCK_DGRAM, 0)) < 0 ? -1 : 0;
}

int clean_suite(void)
{
    CloseSocket(s);
    return 0;
}

/* The request on lo0 or another name, both ways: the same result, error and answer. */
static int same(ULONG request, const char *name, int error)
{
    struct ifreq a, b;
    int ra, rb;

    bzero(&a, sizeof(a));
    strncpy(a.ifr_name, name, sizeof(a.ifr_name) - 1);
    b = a;
    errno = 0;
    ra = ioctl(s, request, &a);
    rb = IoctlSocket(s, request, (char *)&b);
    if (ra != rb || ra != (error ? -1 : 0) || memcmp(&a, &b, sizeof(a)) != 0)
        return 0;
    return error == 0 || (errno == error && Errno() == error);
}

void testIOCTL_INTERFACE(void)
{
    CU_ASSERT(same(SIOCGIFFLAGS, "lo0", 0));
    CU_ASSERT(same(SIOCGIFINDEX, "lo0", 0));
    CU_ASSERT(same(SIOCGIFMTU, "lo0", 0));
    CU_ASSERT(same(SIOCGIFMETRIC, "lo0", 0));
    CU_ASSERT(same(SIOCGIFADDR, "lo0", 0));
    CU_ASSERT(same(SIOCGIFNETMASK, "lo0", 0));
    CU_ASSERT(same(SIOCGIFFLAGS, "nosuch0", ENXIO));
    CU_ASSERT(same(SIOCGIFADDR, "nosuch0", ENXIO));
}

/* The list as portable programs get it: a larger buffer until there is room
 * to spare. It ends, and has what IoctlSocket() has. */
void testIOCTL_IFCONF(void)
{
    struct ifconf a, b;
    int size, tries = 0;

    for (size = 256; ; size *= 2) {
        a.ifc_buf = calloc(1, size);
        CU_ASSERT_PTR_NOT_NULL_FATAL(a.ifc_buf);
        a.ifc_len = size;
        tries++;
        if (ioctl(s, SIOCGIFCONF, &a) == 0 && a.ifc_len < size - (int)sizeof(struct ifreq) - 128)
            break;
        free(a.ifc_buf);
        if (size >= 65536) {
            CU_FAIL("SIOCGIFCONF fails whatever the size");
            return;
        }
    }
    b.ifc_buf = calloc(1, size);
    b.ifc_len = size;
    CU_ASSERT_EQUAL(IoctlSocket(s, SIOCGIFCONF, (char *)&b), 0);
    CU_ASSERT(a.ifc_len > 0);
    CU_ASSERT_EQUAL(a.ifc_len, b.ifc_len);
    CU_ASSERT_EQUAL(memcmp(a.ifc_buf, b.ifc_buf, a.ifc_len), 0);
    printf("\n    %d bytes after %d tries\n", (int)a.ifc_len, tries);
    free(a.ifc_buf);
    free(b.ifc_buf);
}

void testIOCTL_SOCKET(void)
{
    struct sockaddr_in to;
    socklen_t len = sizeof(to);
    struct { int value, guard; } v;
    int r = socket(AF_INET, SOCK_DGRAM, 0), t = socket(AF_INET, SOCK_STREAM, 0), on = 1, off = 0;

    bzero(&to, sizeof(to));
    to.sin_len = sizeof(to);
    to.sin_family = AF_INET;
    to.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    CU_ASSERT_EQUAL_FATAL(bind(r, (struct sockaddr *)&to, sizeof(to)), 0);
    getsockname(r, (struct sockaddr *)&to, &len);
    sendto(s, "12345", 5, 0, (struct sockaddr *)&to, sizeof(to));
    Delay(10);
    v.value = v.guard = 0x5a5a5a5a;
    CU_ASSERT_EQUAL(ioctl(r, FIONREAD, &v.value), 0);
    CU_ASSERT(v.value >= 5 && v.value < 100);
    CU_ASSERT_EQUAL(v.guard, 0x5a5a5a5a);
    v.value = 0x5a5a5a5a;
    CU_ASSERT_EQUAL(ioctl(t, SIOCATMARK, &v.value), 0);
    CU_ASSERT_EQUAL(v.value, 0);
    CU_ASSERT_EQUAL(v.guard, 0x5a5a5a5a);
    /* non-blocking, and what fcntl() makes of it */
    CU_ASSERT_EQUAL(fcntl(r, F_GETFL) & O_NONBLOCK, 0);
    CU_ASSERT_EQUAL(ioctl(r, FIONBIO, NULL), 0);
    CU_ASSERT_EQUAL(ioctl(r, FIONBIO, &on), 0);
    CU_ASSERT_EQUAL(ioctl(r, FIONBIO, NULL), 1);
    CU_ASSERT(fcntl(r, F_GETFL) & O_NONBLOCK);
    CU_ASSERT_EQUAL(ioctl(r, FIONBIO, &off), 0);
    CU_ASSERT_EQUAL(ioctl(r, FIONREAD, NULL), 0);
    CU_ASSERT_EQUAL(ioctl(r, FIOASYNC, &off), 0);
    CloseSocket(r);
    CloseSocket(t);
}

void testIOCTL_REFUSED(void)
{
    static const unsigned int owner[] = { FIOSETOWN, FIOGETOWN, SIOCSPGRP, SIOCGPGRP };
    struct { int value, guard; } v = { 0x5a5a5a5a, 0x5a5a5a5a };
    struct winsize w = { 1, 2, 3, 4 };
    int t = socket(AF_INET, SOCK_DGRAM, 0), i;

    for (i = 0; i < 4; i++) {
        errno = 0;
        CU_ASSERT(ioctl(s, owner[i], &v.value) == -1 && errno == EINVAL);
    }
    CU_ASSERT(v.value == 0x5a5a5a5a && v.guard == 0x5a5a5a5a);
    errno = 0;
    CU_ASSERT(ioctl(s, TIOCGWINSZ, &w) == -1 && errno == ENOTTY);
    CU_ASSERT(w.ws_row == 1 && w.ws_col == 2 && w.ws_xpixel == 3 && w.ws_ypixel == 4);
    errno = 0;
    CU_ASSERT(ioctl(s, SIOCGIFFLAGS, NULL) == -1 && errno == EFAULT);
    CU_ASSERT(IoctlSocket(s, SIOCGIFFLAGS, NULL) == -1 && Errno() == EFAULT);
    CU_ASSERT(IoctlSocket(s, SIOCGIFCONF, NULL) == -1 && Errno() == EFAULT);
    CloseSocket(t);
    errno = 0;
    CU_ASSERT(ioctl(t, SIOCGIFFLAGS, &w) == -1 && errno == EBADF);
}

/* A task without a base, on the program's socket. */
static volatile int running, good, done;

static void asker(void)
{
    int i;

    for (i = 0; i < 200; i++) {
        struct ifreq ifr;

        bzero(&ifr, sizeof(ifr));
        strcpy(ifr.ifr_name, "lo0");
        if (ioctl(s, SIOCGIFINDEX, &ifr) == 0 && ifr.ifr_index == 1)
            good++;
        done++;
    }
    Forbid();
    running--;
}

void testIOCTL_TASKS(void)
{
    int one;

    running = good = done = 0;
    Forbid();
    if (CreateNewProcTags(NP_Entry, (IPTR)asker, NP_Name, (IPTR)"ioctl asker", TAG_DONE) != NULL)
        running++;
    one = running;
    Permit();
    while (running > 0)
        Delay(5);
    CU_ASSERT_EQUAL(one, 1);
    CU_ASSERT_EQUAL(done, 200);
    CU_ASSERT_EQUAL(good, 200);
}

int main(void)
{
    CU_pSuite p;

    SocketBase = OpenLibrary("bsdsocket.library", 4);
    if (SocketBase == NULL) {
        printf("bsdsocket.library 4 not available - skipping IOCTL tests\n");
        return 0;
    }
    if (st_skip_program("IOCTL", ST_V4)) {
        CloseLibrary(SocketBase);
        return 0;
    }
    if (CU_initialize_registry() != CUE_SUCCESS) {
        CloseLibrary(SocketBase);
        return CU_get_error();
    }
    p = CU_add_suite("IOCTL_Suite", init_suite, clean_suite);
    if (p == NULL ||
        !CU_add_test(p, "requests about an interface", testIOCTL_INTERFACE) ||
        !CU_add_test(p, "SIOCGIFCONF", testIOCTL_IFCONF) ||
        !CU_add_test(p, "requests about the socket", testIOCTL_SOCKET) ||
        !CU_add_test(p, "a task without a base", testIOCTL_TASKS) ||
        !CU_add_test(p, "what is refused", testIOCTL_REFUSED))
    {
        CU_cleanup_registry();
        CloseLibrary(SocketBase);
        return CU_get_error();
    }
    CU_basic_set_mode(CU_BRM_VERBOSE);
    CU_basic_run_tests();
    CU_basic_set_mode(CU_BRM_SILENT);
    CU_automated_package_name_set("NetUnitTests");
    CU_set_output_filename("Net-IOCTL");
    CU_automated_enable_junit_xml(CU_TRUE);
    CU_automated_run_tests();
    CU_cleanup_registry();
    CloseLibrary(SocketBase);
    return CU_get_error();
}
