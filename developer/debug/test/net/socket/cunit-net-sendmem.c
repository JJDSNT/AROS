/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    CUnit tests for send() on a TCP socket while the stack is out of network
    buffers: what it returns is what it took. A write larger than the send
    buffer goes to TCP in several rounds; when the buffers ran out in a later
    one, send() returned ENOBUFS, although the peer got the earlier rounds.
    The caller could not know: sending again duplicated data, giving up cut
    the stream.

    Many connections over the loopback are filled, with nobody reading,
    until the stack has no buffers left; then a little is read here and
    there, so that writes of several sizes and ways fail at different
    points. At the end everything is read, and each connection must have
    delivered exactly the bytes its writes returned, by content, and none
    may stall. A datagram is sent whole or not at all.

    Usage:  cunit-net-sendmem
*/

#include "socktest.h"

#include <proto/dos.h>
#include <bsdsocket/socketbasetags.h>
#include <stdlib.h>
#include <unistd.h>

struct Library *SocketBase = NULL;

#define PAIRS       160             /* 256 KB each: more than the stack may use */
#define BIG         300000          /* several rounds of the send buffer */
#define STEPS       48              /* writes with only a little memory free */
#define STALL       20              /* seconds without a byte: a stall */

enum { W_SEND, W_SENDMSG, W_WRITE, W_BLOCKING };

struct conn {
    int c, s;
    long accepted, received;
    int bad, eof;
};

static struct conn conns[PAIRS];
static unsigned char *out, *in;
static long nobufs, shorts;

/* the byte at an offset of a connection's stream; no short period */
static unsigned char pattern(int i, long off)
{
    return (unsigned char)(off * 7 + (off >> 8) * 13 + (off >> 16) * 31 + i);
}

static void nonblocking(int fd, int on)
{
    IoctlSocket(fd, FIONBIO, (char *)&on);
}

/* One write of len bytes, counted as the stack says. 1 for ENOBUFS. */
static int put(int i, long len, int how)
{
    struct conn *k = &conns[i];
    struct msghdr mh;
    struct iovec iov[3];
    long n, j;
    int e = 0;

    for (j = 0; j < len; j++)
        out[j] = pattern(i, k->accepted + j);
    switch (how) {
    case W_SENDMSG:
        bzero(&mh, sizeof(mh));
        iov[0].iov_base = (void *)out;
        iov[0].iov_len = len / 3;
        iov[1].iov_base = (void *)(out + len / 3);
        iov[1].iov_len = 0;
        iov[2].iov_base = (void *)(out + len / 3);
        iov[2].iov_len = len - len / 3;
        mh.msg_iov = iov;
        mh.msg_iovlen = 3;
        n = sendmsg(k->c, &mh, 0);
        break;
    case W_WRITE:
        n = write(k->c, out, len);
        break;
    case W_BLOCKING:                /* SO_SNDTIMEO ends it */
        nonblocking(k->c, 0);
        n = send(k->c, out, len, 0);
        if (n < 0)
            e = Errno();
        nonblocking(k->c, 1);
        break;
    default:
        n = send(k->c, out, len, 0);
        break;
    }
    if (n < 0) {
        if (how != W_BLOCKING)
            e = how == W_WRITE ? ENOBUFS : Errno();
        if (e == ENOBUFS)
            nobufs++;
        return e == ENOBUFS;
    }
    if (n < len)
        shorts++;
    k->accepted += n;
    return 0;
}

/* Read up to max bytes of a connection; how many. */
static long get(int i, long max)
{
    struct conn *k = &conns[i];
    long n, j;

    n = recv(k->s, in, max, 0);
    if (n == 0)
        k->eof = 1;
    if (n <= 0)
        return 0;
    for (j = 0; j < n; j++)
        if (in[j] != pattern(i, k->received + j)) {
            k->bad = 1;
            break;
        }
    k->received += n;
    return n;
}

static long seconds(void)
{
    struct DateStamp ds;

    DateStamp(&ds);
    return (ds.ds_Days * 1440L + ds.ds_Minute) * 60L + ds.ds_Tick / TICKS_PER_SECOND;
}

static void exhaust(int how)
{
    struct sockaddr_storage dst;
    socklen_t dlen;
    unsigned short port;
    struct timeval tv = { 0, 200000 };
    int i, u, r, made = 0, partial = 0, wrong = 0, bad = 0, stalled = 0, left;
    long last;

    nobufs = shorts = 0;
    bzero(conns, sizeof(conns));
    for (i = 0; i < PAIRS; i++) {
        if (st_tcp_pair(st_any_family(), &conns[i].c, &conns[i].s) != 0)
            break;
        nonblocking(conns[i].c, 1);
        nonblocking(conns[i].s, 1);
        setsockopt(conns[i].c, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
        made++;
    }
    CU_ASSERT_EQUAL(made, PAIRS);
    r = st_bound(st_any_family(), SOCK_DGRAM, &port);
    u = socket(st_any_family(), SOCK_DGRAM, 0);
    dlen = st_loopback(st_any_family(), &dst, port);

    /* nobody reads: until there are no buffers */
    for (i = 0; i < made && nobufs < 4; i++)
        put(i, BIG, how == W_BLOCKING ? W_SEND : how);
    CU_ASSERT(nobufs > 0 || shorts > 0);

    /* a little is free each time, more and more of it */
    for (i = 0; i < STEPS && made > 0; i++) {
        int n;

        get(i % made, 1500L * (i + 1));
        put((i * 7 + 3) % made, i & 1 ? BIG : 1000L * (i + 1), how);
        n = sendto(u, out, 8000, 0, (struct sockaddr *)&dst, dlen);
        if (n != 8000 && n != -1)
            partial++;
    }
    CU_ASSERT_EQUAL(partial, 0);

    /* everything is read; what was taken arrives, and nothing else */
    CloseSocket(u);
    CloseSocket(r);
    for (i = 0; i < made; i++)
        shutdown(conns[i].c, 1);
    last = seconds();
    do {
        long got = 0;

        left = 0;
        for (i = 0; i < made; i++)
            if (!conns[i].eof) {
                got += get(i, BIG);
                left += !conns[i].eof;
            }
        if (got > 0)
            last = seconds();
        else if (left)
            Delay(1);
    } while (left && seconds() - last < STALL);
    for (i = 0; i < made; i++) {
        struct conn *k = &conns[i];

        if (k->bad)
            bad++;
        if (!k->eof)
            stalled++;
        else if (k->received != k->accepted) {
            if (wrong++ < 3)
                printf("\n    connection %d: %ld bytes taken, %ld arrived",
                       i, k->accepted, k->received);
        }
        CloseSocket(k->c);
        CloseSocket(k->s);
    }
    printf("\n    %d connections, %ld ENOBUFS, %ld short; %d wrong counts, %d bad, %d stalled ",
           made, nobufs, shorts, wrong, bad, stalled);
    CU_ASSERT_EQUAL(wrong, 0);
    CU_ASSERT_EQUAL(bad, 0);
    CU_ASSERT_EQUAL(stalled, 0);
}

void testSENDMEM_SEND(void) { exhaust(W_SEND); }
void testSENDMEM_SENDMSG(void) { exhaust(W_SENDMSG); }
void testSENDMEM_WRITE(void) { exhaust(W_WRITE); }
void testSENDMEM_BLOCKING(void) { exhaust(W_BLOCKING); }

/* and the stack is none the worse for it */
void testSENDMEM_AFTER(void)
{
    int c = -1, s = -1;

    CU_ASSERT_FATAL(st_tcp_pair(st_any_family(), &c, &s) == 0);
    CU_ASSERT_EQUAL(st_oneway(c, s, 1000000), 0);
    CloseSocket(c);
    CloseSocket(s);
}

int init_suite(void)
{
    return SocketBase == NULL || out == NULL || in == NULL ? -1 : 0;
}

int clean_suite(void)
{
    return 0;
}

int main(void)
{
    CU_pSuite p;

    SocketBase = OpenLibrary("bsdsocket.library", 3);
    if (SocketBase == NULL) {
        printf("bsdsocket.library not available - skipping SENDMEM tests\n");
        return 0;
    }
    SocketBaseTags(SBTM_SETVAL(SBTC_DTABLESIZE), 2 * PAIRS + 16, TAG_DONE);
    out = malloc(BIG);
    in = malloc(BIG);
    if (CU_initialize_registry() != CUE_SUCCESS)
        goto end;
    p = CU_add_suite("SENDMEM_Suite", init_suite, clean_suite);
    if (p == NULL ||
        !st_add_test(p, "send(): takes what it says, out of buffers", testSENDMEM_SEND, ST_ANY) ||
        !st_add_test(p, "sendmsg(), three vectors", testSENDMEM_SENDMSG, ST_ANY) ||
        !st_add_test(p, "write() on the descriptor", testSENDMEM_WRITE, ST_ANY) ||
        !st_add_test(p, "send() on a blocking socket", testSENDMEM_BLOCKING, ST_ANY) ||
        !st_add_test(p, "a transfer afterwards", testSENDMEM_AFTER, ST_ANY))
    {
        CU_cleanup_registry();
        goto end;
    }
    /* once, without the automated run of the others: it takes all the stack's buffers */
    CU_basic_set_mode(CU_BRM_VERBOSE);
    CU_basic_run_tests();
    CU_cleanup_registry();
end:
    free(in);
    free(out);
    CloseLibrary(SocketBase);
    return CU_get_error();
}
