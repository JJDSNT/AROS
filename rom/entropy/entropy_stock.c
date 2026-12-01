/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: What entropy.resource gives: fresh, or of the stock for small
          requests. The caller holds eb_Lock.
*/

#include <exec/types.h>

#include "entropy_intern.h"

void Entropy_Fresh(struct EntropyBase *EntropyBase, UBYTE *out, ULONG len)
{
    UBYTE seed[128];
    ULONG n;

    /* Freshen the pool from the always-available software collector... */
    n = Entropy_GatherSoftware(EntropyBase, seed, sizeof(seed));
    Entropy_CRNG_Reseed(EntropyBase, seed, n);
    Entropy_Wipe(seed, sizeof(seed));

    /* ...and from the hardware source, when one is installed. */
    Entropy_CreditHardware(EntropyBase);

    Entropy_CRNG_Generate(EntropyBase, out, len);
}

void Entropy_DropStock(struct EntropyBase *EntropyBase)
{
    if (EntropyBase->eb_Left > 0)
        Entropy_Wipe(EntropyBase->eb_Stock, sizeof(EntropyBase->eb_Stock));
    EntropyBase->eb_Left = 0;
}

void Entropy_FromStock(struct EntropyBase *EntropyBase, UBYTE *out, ULONG len)
{
    UBYTE *from;
    ULONG i;

    if (EntropyBase->eb_Left < len)
    {
        /* Fresh first: a seed that comes with it drops the stock there was. */
        Entropy_Fresh(EntropyBase, EntropyBase->eb_Stock, ENTROPY_STOCKSZ);
        EntropyBase->eb_Left = ENTROPY_STOCKSZ;
    }

    from = EntropyBase->eb_Stock + ENTROPY_STOCKSZ - EntropyBase->eb_Left;
    for (i = 0; i < len; i++)
        out[i] = from[i];
    Entropy_Wipe(from, len);
    EntropyBase->eb_Left -= len;
}
