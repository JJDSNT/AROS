/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    CUnit tests for what IPv6 keeps of a link for its interface (RFC 4861
    section 6.3.2): an interface has it whatever its number, which grows
    with every interface added.

    The tests take an Ethernet interface out of the configuration and put it
    back (NCMD_RELOAD), after MANY others (6in4 tunnels, no peer needed) were
    added and removed. It is read with the retransmission time: a router's
    3 s, sent to the interface's own link-local address, make a neighbour
    that is not there be given up after three times that.

    Usage:  cunit-net-ndstate6 [IFNAME]  (default eth1). IFNAME needs a line
    of its own in the "interfaces" file, which is put back at the end, and
    nothing else should be using it.
*/

#define __CONFIG_ROADSHOW__     /* inet_pton() */
#include "socktest.h"

#include <proto/dos.h>
#include <dos/var.h>
#include <bsdsocket/netcontrol.h>
#include <sys/time.h>
#include <net/if.h>
#include <netinet/in_var.h>
#include <netinet/icmp6.h>

struct Library *SocketBase = NULL;

#define MANY    17

static const char *ifname = "eth1";
static char config[256];
static char *saved, *line, *rest;       /* the file; IFNAME's line; what follows it */
static LONG savedLength;
static struct in6_addr linklocal;
static unsigned ifindex;
static int ready;

#define NEED_IF() do { if (!ready) { CU_PASS("no interface with a line in the configuration - skipping"); return; } } while (0)

static LONG reload(void)
{
    struct MsgPort *reply = CreateMsgPort(), *ctrl;
    struct NetControlMsg msg;
    LONG result = -1;

    if (reply == NULL)
        return -1;
    bzero(&msg, sizeof(msg));
    msg.ncm_Msg.mn_Node.ln_Type = NT_MESSAGE;
    msg.ncm_Msg.mn_ReplyPort = reply;
    msg.ncm_Msg.mn_Length = sizeof(msg);
    msg.ncm_Command = NCMD_RELOAD;
    Forbid();
    ctrl = FindPort(AROSTCP_CTRLPORT_NAME);
    if (ctrl != NULL)
        PutMsg(ctrl, &msg.ncm_Msg);
    Permit();
    if (ctrl != NULL) {
        WaitPort(reply);
        GetMsg(reply);
        result = msg.ncm_Result;
    }
    DeleteMsgPort(reply);
    return result;
}

/* The saved file, with IFNAME's line or not, and one more; then a reload. */
static LONG configure(int with, const char *more)
{
    BPTR fh = Open(config, MODE_NEWFILE);
    LONG ok, n = with ? 0 : rest - line;

    if (fh == BNULL)
        return -1;
    ok = Write(fh, saved, line - saved) == line - saved &&
         Write(fh, line + n, savedLength - (line + n - saved)) == savedLength - (line + n - saved);
    if (more != NULL)
        ok = ok && FPuts(fh, more) == 0;
    ok = Close(fh) && ok;
    return ok ? reload() : -1;
}

static int load_config(void)
{
    LONG n = strlen(ifname);
    BPTR fh;
    char *p;

    if (GetVar("AROSTCP/Config", config, sizeof(config) - 16, GVF_GLOBAL_ONLY) < 0)
        strcpy(config, "SYS:System/Network/AROSTCP/db");
    AddPart(config, "interfaces", sizeof(config));
    if ((fh = Open(config, MODE_OLDFILE)) == BNULL)
        return -1;
    if ((saved = AllocVec(65536, MEMF_CLEAR)) != NULL)
        savedLength = Read(fh, saved, 65535);
    Close(fh);
    if (saved == NULL || savedLength <= 0 || savedLength >= 65535)
        return -1;
    for (p = saved; p != NULL && *p != '\0'; p = rest) {
        rest = strchr(p, '\n');
        rest = rest != NULL ? rest + 1 : p + strlen(p);
        if (strncmp(p, ifname, n) == 0 && (p[n] == ' ' || p[n] == '\t')) {
            line = p;
            return 0;
        }
    }
    return -1;
}

static unsigned index_of(const char *name)
{
    struct ifreq ifr;
    int s = socket(AF_INET6, SOCK_DGRAM, 0), r;

    if (s < 0)
        return 0;
    bzero(&ifr, sizeof(ifr));
    strncpy(ifr.ifr_name, name, sizeof(ifr.ifr_name) - 1);
    r = IoctlSocket(s, SIOCGIFINDEX, (char *)&ifr);
    CloseSocket(s);
    return r == 0 ? (unsigned short)ifr.ifr_index : 0;
}

/* Waits for IFNAME's link-local address to be there and tested. */
static int find_if(void)
{
    struct in6_ifreq req[16], f;
    struct in6_ifconf ifc;
    int s = socket(AF_INET6, SOCK_DGRAM, 0), i, t, found = 0;

    ifindex = index_of(ifname);
    for (t = 0; s >= 0 && ifindex != 0 && t < 100 && !found; t++) {
        bzero(req, sizeof(req));
        bzero(&ifc, sizeof(ifc));
        ifc.ifc6_len = sizeof(req);
        ifc.ifc6_req = req;
        if (IoctlSocket(s, SIOCGLIFADDR, (char *)&ifc) != 0)
            break;
        for (i = 0; i < (int)(ifc.ifc6_len / sizeof(req[0])); i++) {
            f = req[i];
            if (strcmp(f.ifr_name, ifname) == 0 &&
                    IN6_IS_ADDR_LINKLOCAL(&req[i].ifr_ifru.ifru_addr.sin6_addr) &&
                    IoctlSocket(s, SIOCGIFAFLAG_IN6, (char *)&f) == 0 &&
                    !(f.ifr_ifru.ifru_flags6 & IN6_IFF_TENTATIVE)) {
                linklocal = req[i].ifr_ifru.ifru_addr.sin6_addr;
                found = 1;
            }
        }
        if (!found)
            Delay(10);
    }
    if (s >= 0)
        CloseSocket(s);
    return found;
}

/* IFNAME taken out and put back: the same name, another interface. */
static int recreate(void)
{
    return configure(0, NULL) == 0 && index_of(ifname) == 0 && configure(1, NULL) == 0 && find_if();
}

/* A Router Advertisement, router lifetime 0, with this retransmission time. */
static int send_ra(u_int32_t retrans)
{
    struct nd_router_advert ra;
    struct sockaddr_in6 a;
    int s = socket(AF_INET6, SOCK_RAW, IPPROTO_ICMPV6), hops = 255, n = -1;

    bzero(&ra, sizeof(ra));
    ra.nd_ra_type = ND_ROUTER_ADVERT;
    ra.nd_ra_retransmit = htonl(retrans);
    bzero(&a, sizeof(a));
    a.sin6_len = sizeof(a);
    a.sin6_family = AF_INET6;
    a.sin6_addr = linklocal;
    a.sin6_scope_id = ifindex;
    if (s >= 0 && bind(s, (struct sockaddr *)&a, sizeof(a)) == 0 &&
            setsockopt(s, IPPROTO_IPV6, IPV6_UNICAST_HOPS, &hops, sizeof(hops)) == 0)
        n = sendto(s, (char *)&ra, sizeof(ra), 0, (struct sockaddr *)&a, sizeof(a));
    if (s >= 0)
        CloseSocket(s);
    Delay(25);
    return n == (int)sizeof(ra) ? 0 : -1;
}

/* Tenths of a second until a neighbour that is not there is given up; -1 if
 * it is not within 20 s. */
static int given_up(int last)
{
    struct sockaddr_in6 a;
    struct timeval t0, t;
    int s = socket(AF_INET6, SOCK_DGRAM, 0), r = -1;
    char c;

    if (s < 0)
        return -1;
    bzero(&a, sizeof(a));
    a.sin6_len = sizeof(a);
    a.sin6_family = AF_INET6;
    a.sin6_port = htons(9);
    a.sin6_scope_id = ifindex;
    inet_pton(AF_INET6, "fe80::4d54:de00", &a.sin6_addr);
    a.sin6_addr.s6_addr[15] = last;
    gettimeofday(&t0, NULL);
    if (connect(s, (struct sockaddr *)&a, sizeof(a)) == 0 && send(s, "x", 1, 0) == 1 &&
            sock_wait(s, 0, 20) > 0 && recv(s, &c, 1, 0) < 0) {
        gettimeofday(&t, NULL);
        r = (t.tv_sec - t0.tv_sec) * 10 + (t.tv_usec - t0.tv_usec) / 100000;
    }
    CloseSocket(s);
    return r;
}

int init_suite(void) { return SocketBase != NULL ? 0 : -1; }
int clean_suite(void) { return 0; }

/* What a router announced goes with the interface: another one of the same
 * name begins with the defaults. */
void testNDSTATE6_DEFAULTS(void)
{
    int t;

    NEED_IF();
    CU_ASSERT_EQUAL(send_ra(3000), 0);
    CU_ASSERT_FATAL(recreate());
    t = given_up(1);
    printf("\n    %s, index %u: given up after %d.%d s\n", ifname, ifindex, t / 10, t % 10);
    CU_ASSERT(t >= 20 && t < 60);
}

/* An interface with a high number keeps what its router announces. */
void testNDSTATE6_HIGH_INDEX(void)
{
    int i, t;

    NEED_IF();
    for (i = 0; i < MANY; i++) {
        CU_ASSERT_EQUAL_FATAL(configure(1, "\nsit8 TUNNEL TDST=192.0.2.1 IP6=2001:db8:98::2 PREFIXLEN=64 UP\n"), 0);
        CU_ASSERT_NOT_EQUAL(index_of("sit8"), 0);
        CU_ASSERT_EQUAL_FATAL(configure(1, NULL), 0);
    }
    CU_ASSERT_FATAL(recreate());
    CU_ASSERT(ifindex > MANY);
    CU_ASSERT_EQUAL(send_ra(3000), 0);
    t = given_up(2);
    printf("\n    %s, index %u, 3 s announced: given up after %d.%d s\n", ifname, ifindex, t / 10, t % 10);
    CU_ASSERT(t >= 80 && t < 150);
    CU_ASSERT_EQUAL(send_ra(1000), 0);
}

int main(int argc, char **argv)
{
    CU_pSuite p;
    BPTR fh;

    if (argc > 1)
        ifname = argv[1];
    SocketBase = OpenLibrary("bsdsocket.library", 3);
    if (SocketBase == NULL) {
        printf("bsdsocket.library not available - skipping NDSTATE6 tests\n");
        return 0;
    }
    if (st_skip_program("cunit-net-ndstate6", ST_V6)) {
        CloseLibrary(SocketBase);
        return 0;
    }
    ready = load_config() == 0 && find_if();

    if (CU_initialize_registry() != CUE_SUCCESS) {
        CloseLibrary(SocketBase);
        return CU_get_error();
    }
    p = CU_add_suite("NDSTATE6_Suite", init_suite, clean_suite);
    if (p == NULL ||
        !CU_add_test(p, "an interface put back begins with the defaults", testNDSTATE6_DEFAULTS) ||
        !CU_add_test(p, "an interface with a high number keeps what its router announces", testNDSTATE6_HIGH_INDEX))
    {
        CU_cleanup_registry();
        CloseLibrary(SocketBase);
        return CU_get_error();
    }
    CU_basic_set_mode(CU_BRM_VERBOSE);
    CU_basic_run_tests();
    CU_basic_set_mode(CU_BRM_SILENT);
    CU_automated_package_name_set("NetUnitTests");
    CU_set_output_filename("Net-NDSTATE6");
    CU_automated_enable_junit_xml(CU_TRUE);
    CU_automated_run_tests();
    CU_cleanup_registry();
    if (ready && (fh = Open(config, MODE_NEWFILE)) != BNULL) {
        Write(fh, saved, savedLength);
        Close(fh);
        reload();
    }
    FreeVec(saved);
    CloseLibrary(SocketBase);
    return CU_get_error();
}
