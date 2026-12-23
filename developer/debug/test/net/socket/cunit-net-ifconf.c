/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    CUnit tests for SIOCGIFCONF with buffers of every size, from none to
    more than enough: nothing is written past the buffer, the length given
    back is that of the entries written, and those are the first ones of the
    whole list, none cut. An entry is a name and an address, at least as
    long as a struct ifreq; an interface's link-level address and an IPv6
    one make it longer.

    Usage:  cunit-net-ifconf
*/

#include "socktest.h"

#include <net/if.h>

struct Library *SocketBase = NULL;

#define MOST    8192
#define MARK    0xa5

static union {
    char bytes[MOST];
    struct ifreq align;
} whole, part;
static int s = -1, length;

/* The list into buf, len bytes of it: the length given back, -1 on error. */
static int list(char *buf, int len)
{
    struct ifconf ifc;

    ifc.ifc_len = len;
    ifc.ifc_buf = buf;
    return IoctlSocket(s, SIOCGIFCONF, (char *)&ifc) == 0 ? ifc.ifc_len : -1;
}

/* The length of the entry at p. */
static int entry(const char *p)
{
    const struct ifreq *ifr = (const struct ifreq *)p;
    int n = sizeof(ifr->ifr_name) + ifr->ifr_addr.sa_len;

    return n < (int)sizeof(*ifr) ? (int)sizeof(*ifr) : n;
}

int init_suite(void)
{
    s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s < 0)
        s = socket(AF_INET6, SOCK_DGRAM, 0);
    return s < 0 ? -1 : 0;
}

int clean_suite(void)
{
    CloseSocket(s);
    return 0;
}

/* Room for all: whole entries, each with a name, up to the length. */
void testIFCONF_WHOLE(void)
{
    int at, n = 0, longer = 0;

    memset(whole.bytes, 0, sizeof(whole.bytes));
    length = list(whole.bytes, sizeof(whole.bytes));
    CU_ASSERT_FATAL(length > 0 && length < MOST / 2);
    for (at = 0; at < length; at += entry(whole.bytes + at)) {
        CU_ASSERT(whole.bytes[at] != '\0');
        n++;
        longer += entry(whole.bytes + at) > (int)sizeof(struct ifreq);
    }
    CU_ASSERT_EQUAL(at, length);
    CU_ASSERT(longer > 0);
    printf("\n    %d entries, %d of them longer than a struct ifreq, %d bytes\n", n, longer, length);
}

void testIFCONF_SIZES(void)
{
    int len, i, got, at, past = 0, most = 0, toolong = 0, cut = 0, other = 0;

    CU_ASSERT_FATAL(length > 0);
    for (len = 0; len <= length + (int)sizeof(struct ifreq) + 1; len++) {
        memset(part.bytes, MARK, sizeof(part.bytes));
        got = list(part.bytes, len);
        for (i = MOST; i > len && (unsigned char)part.bytes[i - 1] == MARK; i--)
            ;
        if (i > len) {
            past++;
            if (i - len > most)
                most = i - len;
        }
        if (got < 0 || got > len) {
            toolong++;
            continue;
        }
        for (at = 0; at < got; at += entry(whole.bytes + at))
            ;
        if (at != got)
            cut++;
        else if (memcmp(whole.bytes, part.bytes, got) != 0)
            other++;
    }
    printf("\n    %d sizes: %d written past the end (%d bytes at most), %d with too long a length,\n"
           "    %d with a length that is not the entries', %d with other entries\n",
           len, past, most, toolong, cut, other);
    CU_ASSERT_EQUAL(past, 0);
    CU_ASSERT_EQUAL(toolong, 0);
    CU_ASSERT_EQUAL(cut, 0);
    CU_ASSERT_EQUAL(other, 0);
}

int main(void)
{
    CU_pSuite p;

    SocketBase = OpenLibrary("bsdsocket.library", 3);
    if (SocketBase == NULL) {
        printf("bsdsocket.library not available - skipping IFCONF tests\n");
        return 0;
    }
    if (CU_initialize_registry() != CUE_SUCCESS) {
        CloseLibrary(SocketBase);
        return CU_get_error();
    }
    p = CU_add_suite("IFCONF_Suite", init_suite, clean_suite);
    if (p == NULL ||
        !CU_add_test(p, "the whole list", testIFCONF_WHOLE) ||
        !CU_add_test(p, "buffers of every size", testIFCONF_SIZES))
    {
        CU_cleanup_registry();
        CloseLibrary(SocketBase);
        return CU_get_error();
    }
    CU_basic_set_mode(CU_BRM_VERBOSE);
    CU_basic_run_tests();
    CU_basic_set_mode(CU_BRM_SILENT);
    CU_automated_package_name_set("NetUnitTests");
    CU_set_output_filename("Net-IFCONF");
    CU_automated_enable_junit_xml(CU_TRUE);
    CU_automated_run_tests();
    CU_cleanup_registry();
    CloseLibrary(SocketBase);
    return CU_get_error();
}
