/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    CUnit test for getifaddrs() (libnet.a) in a program whose freeifaddrs()
    is another's: this one, which has that function and no other of its own.
    It must never be given a list of the library's, whose memory it does not
    know: getifaddrs() refuses.

    Usage:  cunit-net-ifaddrspair
*/

#include "socktest.h"

#include <errno.h>
#include <stdlib.h>
#include <ifaddrs.h>

struct Library *SocketBase = NULL;

static int freed;

/* only counts: a list of the library's must not come here */
void freeifaddrs(struct ifaddrs *ifa)
{
    freed++;
}

int init_suite(void)
{
    return 0;
}

int clean_suite(void)
{
    return 0;
}

void testIFADDRSPAIR_REFUSED(void)
{
    struct ifaddrs *list = (struct ifaddrs *)&freed;
    ULONG before;
    int i, refused = 0;

    errno = 0;
    CU_ASSERT_EQUAL(getifaddrs(&list), -1);
    CU_ASSERT_EQUAL(errno, ENOTSUP);
    CU_ASSERT_PTR_NULL(list);

    /* and nothing is allocated for it */
    before = AvailMem(MEMF_ANY);
    for (i = 0; i < 1000; i++)
        refused += getifaddrs(&list) == -1 && list == NULL;
    CU_ASSERT_EQUAL(refused, 1000);
    CU_ASSERT((LONG)(before - AvailMem(MEMF_ANY)) < 65536);
    CU_ASSERT_EQUAL(freed, 0);
}

int main(void)
{
    CU_pSuite p;

    SocketBase = OpenLibrary("bsdsocket.library", 4);
    if (SocketBase == NULL) {
        printf("bsdsocket.library not available - skipping IFADDRSPAIR tests\n");
        return 0;
    }
    if (CU_initialize_registry() != CUE_SUCCESS) {
        CloseLibrary(SocketBase);
        return CU_get_error();
    }
    p = CU_add_suite("IFADDRSPAIR_Suite", init_suite, clean_suite);
    if (p == NULL || !CU_add_test(p, "no list for another's freeifaddrs()", testIFADDRSPAIR_REFUSED)) {
        CU_cleanup_registry();
        CloseLibrary(SocketBase);
        return CU_get_error();
    }
    CU_basic_set_mode(CU_BRM_VERBOSE);
    CU_basic_run_tests();
    CU_basic_set_mode(CU_BRM_SILENT);
    CU_automated_package_name_set("NetUnitTests");
    CU_set_output_filename("Net-IFADDRSPAIR");
    CU_automated_enable_junit_xml(CU_TRUE);
    CU_automated_run_tests();
    CU_cleanup_registry();
    CloseLibrary(SocketBase);
    return CU_get_error();
}
