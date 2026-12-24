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

    And with its state an interface asks for routers three times, 4 s apart,
    or until one answers (RFC 4861 section 6.3.7): counted with a packet
    filter hook of miami.library's. It asks again when it was down and comes
    up with the address it had.

    Usage:  cunit-net-ndstate6 [IFNAME]  (default eth1). IFNAME needs a line
    of its own in the "interfaces" file, which is put back at the end, and
    nothing else should be using it.
*/

#define __CONFIG_ROADSHOW__     /* inet_pton() */
#include "socktest.h"

#include <proto/dos.h>
#include <dos/var.h>
#include <aros/asmcall.h>
#include <utility/hooks.h>
#include <libraries/miami.h>
#include <bsdsocket/netcontrol.h>
#include <sys/time.h>
#include <net/if.h>
#include <netinet/in_var.h>
#include <netinet/icmp6.h>
#include <defines/miami.h>      /* proto/miami.h and __CONFIG_ROADSHOW__ clash */

struct Library *SocketBase = NULL;
struct Library *MiamiBase = NULL;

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

/* A Router Advertisement with this retransmission time and router lifetime. */
static int send_ra(u_int32_t retrans, int lifetime)
{
    struct nd_router_advert ra;
    struct sockaddr_in6 a;
    int s = socket(AF_INET6, SOCK_RAW, IPPROTO_ICMPV6), hops = 255, n = -1;

    bzero(&ra, sizeof(ra));
    ra.nd_ra_type = ND_ROUTER_ADVERT;
    ra.nd_ra_retransmit = htonl(retrans);
    ra.nd_ra_router_lifetime = htons(lifetime);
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

/* The senders of the Router Solicitations on IFNAME's link: other hosts ask
 * as well when it comes up, and are seen arriving. */
#define SEEN    16
static struct in6_addr sender[SEEN];
static volatile ULONG seen;

AROS_UFH3(static void, note_rs,
          AROS_UFHA(struct Hook *, hook, A0),
          AROS_UFHA(APTR, handle, A2),
          AROS_UFHA(struct MiamiPFBuffer *, pfb, A1))
{
    AROS_USERFUNC_INIT

    if (pfb->ptype == MIAMIPFBPT_IP6 && pfb->length > 40 && seen < SEEN &&
            pfb->data[6] == IPPROTO_ICMPV6 && pfb->data[40] == ND_ROUTER_SOLICIT) {
        memcpy(&sender[seen], pfb->data + 8, sizeof(sender[0]));
        seen++;
    }

    AROS_USERFUNC_EXIT
}

/* IFNAME set down and up again, as SIOCSIFFLAGS does. */
static int bounce(void)
{
    struct ifreq ifr;
    int s = socket(AF_INET6, SOCK_DGRAM, 0), up, r = -1;

    bzero(&ifr, sizeof(ifr));
    strncpy(ifr.ifr_name, ifname, sizeof(ifr.ifr_name) - 1);
    for (up = 0; s >= 0 && up < 2; up++) {
        if ((r = IoctlSocket(s, SIOCGIFFLAGS, (char *)&ifr)) != 0)
            break;
        ifr.ifr_flags = up ? ifr.ifr_flags | IFF_UP : ifr.ifr_flags & ~IFF_UP;
        if ((r = IoctlSocket(s, SIOCSIFFLAGS, (char *)&ifr)) != 0)
            break;
        Delay(25);
    }
    if (s >= 0)
        CloseSocket(s);
    return r;
}

/* IFNAME recreated, or with again only down and up, and watched for `ticks'; with answer, a router answers its
 * first solicitation. How many it sent; the tenths of a second of each in
 * when[]. Its link-local address is a new one if its device's is. */
static int watch(int again, int ticks, int answer, int when[4])
{
    static struct Hook hook;
    struct TagItem tags[] = {
        { MIAMITAG_HOOKTYPE, MIAMICPU_M68KREG }, { MIAMITAG_IPV6, TRUE }, { TAG_DONE, 0 }
    };
    struct timeval t0, t;
    int at[SEEN], n = 0, k = 0, found = 0;
    APTR h;

    hook.h_Entry = (HOOKFUNC)note_rs;
    seen = 0;
    if (again)
        found = find_if();
    else if (configure(0, NULL) != 0 || configure(1, NULL) != 0)
        return -1;
    if ((h = MiamiPFAddHook(&hook, (UBYTE *)ifname, tags)) == NULL)
        return -1;
    if (again && bounce() != 0)
        ticks = found = 0;
    gettimeofday(&t0, NULL);
    for (; ticks > 0; ticks -= 5) {
        Delay(5);
        gettimeofday(&t, NULL);
        while (k < (int)seen)
            at[k++] = (t.tv_sec - t0.tv_sec) * 10 + (t.tv_usec - t0.tv_usec) / 100000;
        /* it asks when the address has been tested: found from then on */
        if (k > 0 && !found && !(found = find_if()))
            break;
        for (; found && n < k; n++)
            if (answer && memcmp(&sender[n], &linklocal, sizeof(linklocal)) == 0) {
                answer = 0;
                send_ra(0, 600);
            }
    }
    MiamiPFRemoveHook(h);
    if (!found)
        return -1;
    for (k = n = 0; k < (int)seen; k++)
        if (memcmp(&sender[k], &linklocal, sizeof(linklocal)) == 0) {
            if (n < 4)
                when[n] = at[k];
            n++;
        }
    printf("\n    Router Solicitations: %d, and %d of others on the link", n, (int)seen - n);
    return n;
}

int init_suite(void) { return SocketBase != NULL ? 0 : -1; }
int clean_suite(void) { return 0; }

/* What a router announced goes with the interface: another one of the same
 * name begins with the defaults. */
void testNDSTATE6_DEFAULTS(void)
{
    int t;

    NEED_IF();
    CU_ASSERT_EQUAL(send_ra(3000, 0), 0);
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
    CU_ASSERT_EQUAL(send_ra(3000, 0), 0);
    t = given_up(2);
    printf("\n    %s, index %u, 3 s announced: given up after %d.%d s\n", ifname, ifindex, t / 10, t % 10);
    CU_ASSERT(t >= 80 && t < 150);
    CU_ASSERT_EQUAL(send_ra(1000, 0), 0);
}

/* Nobody answers: three, 4 s apart, and no more. */
void testNDSTATE6_SOLICITS(void)
{
    int when[4] = { 0, 0, 0, 0 }, n;

    NEED_IF();
    CU_ASSERT_PTR_NOT_NULL_FATAL(MiamiBase);
    n = watch(0, 17 * TICKS_PER_SECOND, 0, when);
    printf(", at %d, %d and %d tenths of a second\n", when[0], when[1], when[2]);
    CU_ASSERT_EQUAL_FATAL(n, 3);
    CU_ASSERT(when[1] - when[0] >= 30 && when[1] - when[0] <= 60);
    CU_ASSERT(when[2] - when[1] >= 30 && when[2] - when[1] <= 60);
}

/* A router answers the first: no more. */
void testNDSTATE6_ANSWERED(void)
{
    int when[4], n;

    NEED_IF();
    CU_ASSERT_PTR_NOT_NULL_FATAL(MiamiBase);
    n = watch(0, 12 * TICKS_PER_SECOND, 1, when);
    printf("; the first was answered\n");
    CU_ASSERT_EQUAL(n, 1);
    CU_ASSERT_EQUAL(send_ra(0, 0), 0);
}

/* Down and up again, the address still there: asked for again. */
void testNDSTATE6_AGAIN(void)
{
    int when[4] = { 0, 0, 0, 0 }, n;

    NEED_IF();
    CU_ASSERT_PTR_NOT_NULL_FATAL(MiamiBase);
    n = watch(1, 14 * TICKS_PER_SECOND, 0, when);
    printf(" after down and up\n");
    CU_ASSERT_EQUAL(n, 3);
    n = watch(1, 7 * TICKS_PER_SECOND, 1, when);
    printf("; the first was answered\n");
    CU_ASSERT_EQUAL(n, 1);
    CU_ASSERT_EQUAL(send_ra(0, 0), 0);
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
    MiamiBase = OpenLibrary("miami.library", 0);
    ready = load_config() == 0 && find_if();

    if (CU_initialize_registry() != CUE_SUCCESS) {
        CloseLibrary(SocketBase);
        return CU_get_error();
    }
    p = CU_add_suite("NDSTATE6_Suite", init_suite, clean_suite);
    if (p == NULL ||
        !CU_add_test(p, "an interface put back begins with the defaults", testNDSTATE6_DEFAULTS) ||
        !CU_add_test(p, "an interface with a high number keeps what its router announces", testNDSTATE6_HIGH_INDEX) ||
        !CU_add_test(p, "routers are asked for three times", testNDSTATE6_SOLICITS) ||
        !CU_add_test(p, "and no more once one has answered", testNDSTATE6_ANSWERED) ||
        !CU_add_test(p, "and again when the interface was down", testNDSTATE6_AGAIN))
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
    if (MiamiBase != NULL)
        CloseLibrary(MiamiBase);
    CloseLibrary(SocketBase);
    return CU_get_error();
}
