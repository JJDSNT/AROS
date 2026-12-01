/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    CUnit tests for entropy.resource's mixing and crediting: its own source,
    built into the test and run on a state of the test's own.
*/

#include "../../../../rom/entropy/entropy_chacha.c"
#include "../../../../rom/entropy/entropy_stock.c"

#include <string.h>

#include <CUnit/Basic.h>
#include <CUnit/Automated.h>

static struct EntropyBase a, b;

static void fresh(struct EntropyBase *e)
{
    ULONG i;

    memset(e, 0, sizeof(*e));
    for (i = 0; i < ENTROPY_KEYSZ; i++)
        e->eb_Key[i] = e->eb_Pool[i] = (UBYTE)i;
}

/* RFC 8439 2.3.2: the block function's test vector. */
static void testVECTOR(void)
{
    static const UBYTE nonce[ENTROPY_NONCESZ] =
        { 0, 0, 0, 9, 0, 0, 0, 0x4a, 0, 0, 0, 0 };
    static const UBYTE want[64] = {
        0x10, 0xf1, 0xe7, 0xe4, 0xd1, 0x3b, 0x59, 0x15, 0x50, 0x0f, 0xdd, 0x1f, 0xa3, 0x20, 0x71, 0xc4,
        0xc7, 0xd1, 0xf4, 0xc7, 0x33, 0xc0, 0x68, 0x03, 0x04, 0x22, 0xaa, 0x9a, 0xc3, 0xd4, 0x6c, 0x4e,
        0xd2, 0x82, 0x64, 0x46, 0x07, 0x9f, 0xaa, 0x09, 0x14, 0xc2, 0xd7, 0x05, 0xd9, 0x8b, 0x02, 0xa2,
        0xb5, 0x12, 0x9c, 0xd1, 0xde, 0x16, 0x4e, 0xb9, 0xcb, 0xd0, 0x83, 0xe8, 0xa2, 0x50, 0x3c, 0x4e };
    UBYTE out[64];

    fresh(&a);
    chacha20_block(a.eb_Key, 1, nonce, out);
    CU_ASSERT(memcmp(out, want, sizeof(want)) == 0);
}

/* A sample that repeats a state's size further on must not undo itself. */
static void testCANCEL(void)
{
    UBYTE x[2 * ENTROPY_KEYSZ], y[2 * ENTROPY_KEYSZ];

    memset(x, 0x5a, sizeof(x));
    memset(y, 0xc3, sizeof(y));
    fresh(&a);
    fresh(&b);
    Entropy_CRNG_Reseed(&a, x, sizeof(x));
    Entropy_CRNG_Reseed(&b, y, sizeof(y));
    CU_ASSERT(memcmp(a.eb_Key, b.eb_Key, ENTROPY_KEYSZ) != 0);
}

/* The order of what is mixed in counts. */
static void testORDER(void)
{
    UBYTE x[2 * ENTROPY_KEYSZ], y[2 * ENTROPY_KEYSZ];

    memset(x, 0x5a, ENTROPY_KEYSZ);
    memset(x + ENTROPY_KEYSZ, 0xc3, ENTROPY_KEYSZ);
    memcpy(y, x + ENTROPY_KEYSZ, ENTROPY_KEYSZ);
    memcpy(y + ENTROPY_KEYSZ, x, ENTROPY_KEYSZ);
    fresh(&a);
    fresh(&b);
    Entropy_CRNG_Reseed(&a, x, sizeof(x));
    Entropy_CRNG_Reseed(&b, y, sizeof(y));
    CU_ASSERT(memcmp(a.eb_Key, b.eb_Key, ENTROPY_KEYSZ) != 0);
}

/* Nothing of the pool reaches the key before there is a seed's worth; then all. */
static void testBATCH(void)
{
    UBYTE key[ENTROPY_KEYSZ], x[16];

    memset(x, 0x11, sizeof(x));
    fresh(&a);
    memcpy(key, a.eb_Key, sizeof(key));
    Entropy_Credit(&a, x, sizeof(x), ENTROPY_SEED_BITS - 1);
    CU_ASSERT(memcmp(key, a.eb_Key, sizeof(key)) == 0);
    CU_ASSERT(!a.eb_Seeded);
    Entropy_Credit(&a, x, sizeof(x), 0);
    CU_ASSERT(!a.eb_Seeded);
    Entropy_Credit(&a, x, sizeof(x), 1);
    CU_ASSERT(a.eb_Seeded);
    CU_ASSERT(a.eb_Bits == 0);
    CU_ASSERT(memcmp(key, a.eb_Key, sizeof(key)) != 0);

    /* Seeded it stays, and the next seed is gathered from the beginning. */
    memcpy(key, a.eb_Key, sizeof(key));
    Entropy_Credit(&a, x, sizeof(x), 8);
    CU_ASSERT(a.eb_Seeded && a.eb_Bits == 8);
    CU_ASSERT(memcmp(key, a.eb_Key, sizeof(key)) == 0);
}

/* An estimate beyond a seed does not wrap. */
static void testLIMIT(void)
{
    UBYTE x[16];

    memset(x, 0x11, sizeof(x));
    fresh(&a);
    Entropy_Credit(&a, x, sizeof(x), 100);
    Entropy_Credit(&a, x, sizeof(x), ~(ULONG)0);
    CU_ASSERT(a.eb_Seeded && a.eb_Bits == 0);
}

/* What earns no credit does not seed. */
static void testNOCREDIT(void)
{
    UBYTE x[128];
    int i;

    memset(x, 0x11, sizeof(x));
    fresh(&a);
    for (i = 0; i < 100; i++)
        Entropy_CRNG_Reseed(&a, x, sizeof(x));
    CU_ASSERT(!a.eb_Seeded && a.eb_Bits == 0);
}

/* --- the stock ---------------------------------------------------------- */

static int gathers;             /* times it was freshened */
static int seedwith;            /* ...and a seed came with it, the next time */

ULONG Entropy_GatherSoftware(struct EntropyBase *e, UBYTE *buffer, ULONG length)
{
    gathers++;
    memset(buffer, (int)++e->eb_Sequence, 16);
    return 16;
}

BOOL Entropy_CreditHardware(struct EntropyBase *e)
{
    UBYTE x[16];

    if (!seedwith)
        return FALSE;
    seedwith = 0;
    memset(x, 0x77, sizeof(x));
    Entropy_Credit(e, x, sizeof(x), ENTROPY_SEED_BITS);
    return TRUE;
}

/* Each byte is given once, wiped, and the stock made again when it is used up. */
static void testSTOCK(void)
{
    static UBYTE got[ENTROPY_STOCKSZ], all[ENTROPY_STOCKSZ];
    ULONG n;

    fresh(&a);
    gathers = 0;
    seedwith = 0;
    Entropy_FromStock(&a, got, 4);
    CU_ASSERT(gathers == 1 && a.eb_Left == ENTROPY_STOCKSZ - 4);
    CU_ASSERT(a.eb_Stock[0] == 0 && a.eb_Stock[1] == 0 && a.eb_Stock[2] == 0 && a.eb_Stock[3] == 0);
    memcpy(all, a.eb_Stock, sizeof(all));
    for (n = 4; n + 4 <= ENTROPY_STOCKSZ; n += 4) {
        Entropy_FromStock(&a, got + n, 4);
        CU_ASSERT(memcmp(got + n, all + n, 4) == 0);
    }
    CU_ASSERT(gathers == 1 && a.eb_Left == 0);
    for (n = 0; n < ENTROPY_STOCKSZ && a.eb_Stock[n] == 0; n++)
        ;
    CU_ASSERT(n == ENTROPY_STOCKSZ);
    Entropy_FromStock(&a, got, 4);
    CU_ASSERT(gathers == 2 && a.eb_Left == ENTROPY_STOCKSZ - 4);
    CU_ASSERT(memcmp(got, all, 4) != 0);
    a.eb_Left = 3;                              /* not enough for 4: a new one */
    Entropy_FromStock(&a, got, 4);
    CU_ASSERT(gathers == 3 && a.eb_Left == ENTROPY_STOCKSZ - 4);
}

/* Nothing made before a seed is given after it. */
static void testSTOCKSEED(void)
{
    UBYTE got[8], x[16];
    ULONG n;

    memset(x, 0x11, sizeof(x));
    fresh(&a);
    gathers = 0;
    seedwith = 0;
    Entropy_FromStock(&a, got, 8);
    Entropy_Credit(&a, x, sizeof(x), ENTROPY_SEED_BITS - 1);
    CU_ASSERT(a.eb_Left == ENTROPY_STOCKSZ - 8);        /* not a seed yet */
    Entropy_Credit(&a, x, sizeof(x), 1);
    CU_ASSERT(a.eb_Seeded && a.eb_Left == 0);
    for (n = 0; n < ENTROPY_STOCKSZ && a.eb_Stock[n] == 0; n++)
        ;
    CU_ASSERT(n == ENTROPY_STOCKSZ);
    Entropy_FromStock(&a, got, 8);
    CU_ASSERT(gathers == 2);

    /* A seed that comes while the stock is made: it is made after that, whole. */
    fresh(&a);
    gathers = 0;
    seedwith = 1;
    Entropy_FromStock(&a, got, 8);
    CU_ASSERT(a.eb_Seeded && gathers == 1 && a.eb_Left == ENTROPY_STOCKSZ - 8);

    /* A later seed, too. */
    Entropy_Credit(&a, x, sizeof(x), ENTROPY_SEED_BITS);
    CU_ASSERT(a.eb_Left == 0);
}

/* What is asked for fresh does not touch it. */
static void testFRESH(void)
{
    UBYTE got[32];

    fresh(&a);
    gathers = 0;
    seedwith = 0;
    Entropy_FromStock(&a, got, 8);
    Entropy_Fresh(&a, got, 32);
    CU_ASSERT(gathers == 2 && a.eb_Left == ENTROPY_STOCKSZ - 8);
}

int main(void)
{
    CU_pSuite p;

    if (CU_initialize_registry() != CUE_SUCCESS)
        return CU_get_error();
    p = CU_add_suite("EntropyMix_Suite", NULL, NULL);
    if (p == NULL ||
        !CU_add_test(p, "the block function's vector", testVECTOR) ||
        !CU_add_test(p, "a repeated sample does not cancel", testCANCEL) ||
        !CU_add_test(p, "order counts", testORDER) ||
        !CU_add_test(p, "a seed goes in at once", testBATCH) ||
        !CU_add_test(p, "credit does not wrap", testLIMIT) ||
        !CU_add_test(p, "no credit, no seed", testNOCREDIT) ||
        !CU_add_test(p, "the stock is given once", testSTOCK) ||
        !CU_add_test(p, "no stock survives a seed", testSTOCKSEED) ||
        !CU_add_test(p, "fresh bytes are not of the stock", testFRESH))
    {
        CU_cleanup_registry();
        return CU_get_error();
    }
    CU_basic_set_mode(CU_BRM_VERBOSE);
    CU_basic_run_tests();
    CU_basic_set_mode(CU_BRM_SILENT);
    CU_automated_package_name_set("EntropyUnitTests");
    CU_set_output_filename("EntropyMix");
    CU_automated_enable_junit_xml(CU_TRUE);
    CU_automated_run_tests();
    CU_cleanup_registry();
    return CU_get_error();
}
