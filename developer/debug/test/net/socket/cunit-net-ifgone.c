/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    CUnit tests for looking an interface up while interfaces come and go.
    Two 6in4 tunnels, sit8 and sit9, are added to the configuration and
    taken out again with reloads (NCMD_RELOAD); no peer is needed.

    - a packet filter hook on an interface that was removed is never called
      for another one, though that may be where the first was in memory;
    - an index is not given a second time, and the name and the index of an
      interface that is gone are refused;
    - a name several tasks look up at once is not written to;
    - miami.library's calls that take an interface's name, from several
      tasks, while it is added and removed.

    The "interfaces" file is put back at the end.
    Usage:  cunit-net-ifgone [FILE]
*/

#define __CONFIG_ROADSHOW__     /* inet_pton() */
#include "socktest.h"

#include <proto/dos.h>
#include <dos/dostags.h>
#include <dos/var.h>
#include <aros/asmcall.h>
#include <utility/hooks.h>
#include <libraries/miami.h>
#include <bsdsocket/netcontrol.h>
#include <net/if.h>
#include <netinet/in.h>
#include <defines/miami.h>      /* proto/miami.h and __CONFIG_ROADSHOW__ clash */

struct Library *SocketBase = NULL;
struct Library *MiamiBase = NULL;

#define LINE    " TUNNEL TDST=192.0.2.1 IP6=2001:db8:98::2 PREFIXLEN=64 UP\n"
#define ROUNDS  8

static char config[256];
static UBYTE *saved;
static LONG savedLength = -1;

/* The stack reads its configuration again; 0 when done. */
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

/* The saved file, with a tunnel of that name if there is one; then a reload. */
static LONG configure(const char *tunnel)
{
    BPTR fh = Open(config, MODE_NEWFILE);
    LONG ok;

    if (fh == BNULL)
        return -1;
    ok = Write(fh, saved, savedLength) == savedLength;
    if (tunnel != NULL)
        ok = ok && FPuts(fh, "\n") == 0 && FPuts(fh, tunnel) == 0 && FPuts(fh, LINE) == 0;
    ok = Close(fh) && ok;
    return ok ? reload() : -1;
}

static int load_config(void)
{
    BPTR fh;

    if (config[0] == '\0') {
        if (GetVar("AROSTCP/Config", config, sizeof(config) - 16, GVF_GLOBAL_ONLY) < 0)
            strcpy(config, "SYS:System/Network/AROSTCP/db");
        AddPart(config, "interfaces", sizeof(config));
    }
    if ((fh = Open(config, MODE_OLDFILE)) == BNULL)
        return -1;
    saved = AllocVec(65536, MEMF_ANY);
    savedLength = saved != NULL ? Read(fh, saved, 65536) : -1;
    Close(fh);
    return savedLength >= 0 && savedLength < 65536 ? 0 : -1;
}

static volatile ULONG calls, othername;
static const char *hooked;

AROS_UFH3(void, count_packet,
          AROS_UFHA(struct Hook *, hook, A0),
          AROS_UFHA(APTR, handle, A2),
          AROS_UFHA(struct MiamiPFBuffer *, pfb, A1))
{
    AROS_USERFUNC_INIT

    calls++;
    if (strcmp((const char *)pfb->name, hooked) != 0)
        othername++;

    AROS_USERFUNC_EXIT
}

static struct Hook hook;

static APTR add_hook(const char *ifname)
{
    struct TagItem tags[] = {
        { MIAMITAG_HOOKTYPE, MIAMICPU_M68KREG }, { MIAMITAG_IPV6, TRUE }, { TAG_DONE, 0 }
    };

    hook.h_Entry = (HOOKFUNC)count_packet;
    hooked = ifname;
    calls = othername = 0;
    return MiamiPFAddHook(&hook, (UBYTE *)ifname, tags);
}

/* n datagrams to the group of all nodes on that interface: no route is needed.
 * A hook sees them before the tunnel sends them, or has no IPv4 way to. */
static void traffic(const char *ifname, int n)
{
    struct sockaddr_in6 to;
    int s = socket(AF_INET6, SOCK_DGRAM, 0);

    bzero(&to, sizeof(to));
    to.sin6_len = sizeof(to);
    to.sin6_family = AF_INET6;
    to.sin6_port = htons(9);
    to.sin6_scope_id = if_nametoindex((char *)ifname);
    inet_pton(AF_INET6, "ff02::1", &to.sin6_addr);
    while (n-- > 0) {
        sendto(s, "x", 1, 0, (struct sockaddr *)&to, sizeof(to));
        Delay(5);
    }
    CloseSocket(s);
}

static int ready;
#define NEED_CONFIG() do { if (!ready) { CU_PASS("no configuration to change - skipping"); return; } } while (0)

void testIFGONE_HOOK(void)
{
    APTR old, new;
    LONG index8, index9;
    ULONG seen;
    int i, wrong = 0;

    NEED_CONFIG();
    CU_ASSERT_EQUAL_FATAL(configure("sit8"), 0);
    index8 = if_nametoindex("sit8");
    CU_ASSERT_FATAL(index8 != 0);
    old = add_hook("sit8");
    CU_ASSERT_PTR_NOT_NULL_FATAL(old);
    traffic("sit8", 20);
    seen = calls;
    CU_ASSERT(seen > 0);
    CU_ASSERT_EQUAL(othername, 0);
    for (i = 0; i < 3; i++) {
        CU_ASSERT_EQUAL(configure(NULL), 0);
        CU_ASSERT_EQUAL(configure("sit9"), 0);
        calls = 0;
        traffic("sit9", 20);
        wrong += calls;
    }
    index9 = if_nametoindex("sit9");
    /* there is something to see there */
    new = add_hook("sit9");
    traffic("sit9", 20);
    printf("\n    sit8's hook: %lu calls on sit8 (index %ld), %d on sit9 (index %ld) after sit8 was removed; sit9's own %lu\n",
           (unsigned long)seen, (long)index8, wrong, (long)index9, (unsigned long)calls);
    CU_ASSERT_PTR_NOT_NULL(new);
    CU_ASSERT(calls > 0);
    CU_ASSERT_EQUAL(wrong, 0);
    CU_ASSERT(index9 > index8);
    MiamiPFRemoveHook(new);
    MiamiPFRemoveHook(old);
    CU_ASSERT_EQUAL(configure(NULL), 0);
}

void testIFGONE_NAMES(void)
{
    char name[IFNAMSIZ];
    LONG index, again;

    NEED_CONFIG();
    CU_ASSERT_EQUAL_FATAL(configure("sit8"), 0);
    index = if_nametoindex("sit8");
    CU_ASSERT(index != 0);
    CU_ASSERT(if_indextoname(index, name) != NULL && strcmp(name, "sit8") == 0);
    CU_ASSERT(MiamiIsOnline("sit8") != 0);
    CU_ASSERT_EQUAL(configure(NULL), 0);
    CU_ASSERT_EQUAL(if_nametoindex("sit8"), 0);
    CU_ASSERT_EQUAL(Errno(), ENXIO);
    CU_ASSERT_PTR_NULL(if_indextoname(index, name));
    CU_ASSERT_EQUAL(MiamiIsOnline("sit8"), 0);
    CU_ASSERT_PTR_NULL(add_hook("sit8"));
    MiamiOnOffline("sit8", 0);
    CU_ASSERT_EQUAL(configure("sit8"), 0);
    again = if_nametoindex("sit8");
    CU_ASSERT(again != 0 && again != index);
    CU_ASSERT_EQUAL(configure(NULL), 0);
    /* a name is the whole name */
    CU_ASSERT(if_nametoindex("lo0") != 0);
    CU_ASSERT_EQUAL(if_nametoindex("lo"), 0);
    CU_ASSERT_EQUAL(if_nametoindex("lo0x"), 0);
    CU_ASSERT_EQUAL(if_nametoindex(""), 0);
}

/* MiamiOnOffline(name, TRUE) is online, FALSE offline, also when it is so already. */
void testIFGONE_ONOFF(void)
{
    static const int set[] = { 0, 0, 1, 1, 0, 1 };
    int i;

    NEED_CONFIG();
    CU_ASSERT_EQUAL_FATAL(configure("sit8"), 0);
    CU_ASSERT(MiamiIsOnline("sit8") != 0);
    for (i = 0; i < 6; i++) {
        MiamiOnOffline("sit8", set[i]);
        CU_ASSERT_EQUAL(MiamiIsOnline("sit8") != 0, set[i]);
    }
    CU_ASSERT_EQUAL(configure(NULL), 0);
}

/* Tasks that look names up until told to stop. */
static volatile char shared[IFNAMSIZ];
static volatile int stop, running, lookups, badindex;
static LONG lo;
#define SHARED  ((char *)shared)

static void looker(void)
{
    struct Library *MiamiBase = OpenLibrary("miami.library", 0);
    struct TagItem tags[] = { { MIAMITAG_HOOKTYPE, MIAMICPU_M68KREG }, { TAG_DONE, 0 } };
    static struct Hook none;

    while (MiamiBase != NULL && !stop) {
        LONG index = if_nametoindex(SHARED);
        APTR h;

        if (index != 0 && index == lo && strcmp(SHARED, "lo0") != 0)
            badindex++;
        MiamiIsOnline(SHARED);
        MiamiIsOnline(NULL);
        MiamiGetHardwareLen(SHARED);
        if (strcmp(SHARED, "lo0") != 0) {
            MiamiOnOffline(SHARED, lookups & 1);
            none.h_Entry = (HOOKFUNC)count_packet;
            if ((h = MiamiPFAddHook(&none, (UBYTE *)SHARED, tags)) != NULL)
                MiamiPFRemoveHook(h);
        }
        lookups++;
    }
    if (MiamiBase != NULL)
        CloseLibrary(MiamiBase);
    Forbid();                   /* until it has left the program's code */
    running--;
}

static void start(const char *name, int n)
{
    strcpy(SHARED, name);
    stop = lookups = badindex = running = 0;
    while (n-- > 0) {
        Forbid();
        if (CreateNewProcTags(NP_Entry, (IPTR)looker, NP_Name, (IPTR)"ifgone looker", TAG_DONE) != NULL)
            running++;
        Permit();
    }
}

static void finish(void)
{
    stop = 1;
    while (running > 0)
        Delay(2);
}

void testIFGONE_SHARED(void)
{
    struct DateStamp t0, t;
    static const char name[] = "lo0";
    unsigned long looks = 0, changed = 0;

    lo = if_nametoindex("lo0");
    start("lo0", 3);
    CU_ASSERT(running > 0);
    DateStamp(&t0);
    do {
        int i;

        for (i = 0; i < 20000; i++, looks++)
            changed += shared[0] != name[0] || shared[1] != name[1] || shared[2] != name[2];
        DateStamp(&t);
    } while ((t.ds_Minute - t0.ds_Minute) * 3000 + t.ds_Tick - t0.ds_Tick < 100);
    finish();
    printf("\n    %d lookups; the name was another in %lu of %lu looks, at the end \"%s\"\n",
           lookups, changed, looks, SHARED);
    CU_ASSERT(lookups > 0);
    CU_ASSERT_EQUAL(changed, 0);
    CU_ASSERT_STRING_EQUAL(SHARED, "lo0");
}

void testIFGONE_RELOADS(void)
{
    int i, bad = 0;

    NEED_CONFIG();
    lo = if_nametoindex("lo0");
    start("sit8", 3);
    for (i = 0; i < ROUNDS; i++) {
        bad += configure("sit8") != 0;
        bad += if_nametoindex("sit8") == 0;
        bad += configure(NULL) != 0;
        bad += if_nametoindex("sit8") != 0;
    }
    finish();
    printf("\n    %d lookups over %d reloads\n", lookups, 2 * ROUNDS);
    CU_ASSERT_EQUAL(bad, 0);
    CU_ASSERT_EQUAL(badindex, 0);
    CU_ASSERT(lookups > 0);
}

/* No name: nothing to do, and the stack goes on. */
void testIFGONE_NONAME(void)
{
    CU_ASSERT_PTR_NULL(add_hook(NULL));
    MiamiOnOffline(NULL, 0);
    CU_ASSERT(if_nametoindex("lo0") != 0);
}

int init_suite(void) { return 0; }

int clean_suite(void)
{
    if (ready)
        configure(NULL);
    return 0;
}

int main(int argc, char **argv)
{
    CU_pSuite p;

    if (argc > 1)
        snprintf(config, sizeof(config), "%s", argv[1]);
    SocketBase = OpenLibrary("bsdsocket.library", 4);
    MiamiBase = OpenLibrary("miami.library", 0);
    if (SocketBase == NULL || MiamiBase == NULL) {
        printf("bsdsocket.library or miami.library not available - skipping IFGONE tests\n");
        if (SocketBase != NULL)
            CloseLibrary(SocketBase);
        if (MiamiBase != NULL)
            CloseLibrary(MiamiBase);
        return 0;
    }
    if (st_skip_program("IFGONE", ST_V4 | ST_V6)) {
        CloseLibrary(MiamiBase);
        CloseLibrary(SocketBase);
        return 0;
    }
    ready = load_config() == 0;
    if (CU_initialize_registry() != CUE_SUCCESS) {
        CloseLibrary(MiamiBase);
        CloseLibrary(SocketBase);
        return CU_get_error();
    }
    p = CU_add_suite("IFGONE_Suite", init_suite, clean_suite);
    if (p == NULL ||
        !CU_add_test(p, "a removed interface's hook", testIFGONE_HOOK) ||
        !CU_add_test(p, "a removed interface's name and index", testIFGONE_NAMES) ||
        !CU_add_test(p, "online and offline", testIFGONE_ONOFF) ||
        !CU_add_test(p, "a name several tasks look up", testIFGONE_SHARED) ||
        !CU_add_test(p, "lookups while interfaces come and go", testIFGONE_RELOADS) ||
        !CU_add_test(p, "no name", testIFGONE_NONAME))
    {
        CU_cleanup_registry();
        CloseLibrary(MiamiBase);
        CloseLibrary(SocketBase);
        return CU_get_error();
    }
    CU_basic_set_mode(CU_BRM_VERBOSE);
    CU_basic_run_tests();
    CU_basic_set_mode(CU_BRM_SILENT);
    CU_automated_package_name_set("NetUnitTests");
    CU_set_output_filename("Net-IFGONE");
    CU_automated_enable_junit_xml(CU_TRUE);
    CU_automated_run_tests();
    CU_cleanup_registry();
    if (saved != NULL)
        FreeVec(saved);
    CloseLibrary(MiamiBase);
    CloseLibrary(SocketBase);
    return CU_get_error();
}
