/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: GetSeededEntropy() function.
*/

#include <exec/types.h>
#include <exec/semaphores.h>
#include <proto/exec.h>

#include "entropy_intern.h"

/*****************************************************************************

    NAME */
#include <proto/entropy.h>

        AROS_LH2(LONG, GetSeededEntropy,

/*  SYNOPSIS */
        AROS_LHA(APTR,  buffer, A0),
        AROS_LHA(ULONG, length, D0),

/*  LOCATION */
        struct EntropyBase *, EntropyBase, 4, Entropy)

/*  FUNCTION
        Fill a buffer with random bytes that cannot be guessed, or refuse.

        The bytes are GetEntropy()'s, given only once the resource has been
        seeded: once its own sources have brought as many bits of entropy,
        estimated low, as its key has.

    INPUTS
        buffer - where to store the random data.
        length - the number of bytes wanted.

    RESULT
        ENTROPYERR_OK        - all the bytes were written.
        ENTROPYERR_PARAM     - buffer is NULL.
        ENTROPYERR_NOTSEEDED - not seeded yet. Nothing was written. There is a
                               source, which may seed it later.
        ENTROPYERR_NOSOURCE  - not seeded, and the system has no source that
                               could. Nothing was written.

    NOTES
        Version 2 of the resource has it. OpenResource() takes no version:
        check lib_Version against ENTROPY_SEEDED_VERSION first.

        It does not wait.  Safe to call from multiple tasks; it must not be
        called from interrupts (it obtains a semaphore).

    EXAMPLE
        UBYTE key[32];
        struct Library *EntropyBase = OpenResource("entropy.resource");
        if (EntropyBase &&
            EntropyBase->lib_Version >= ENTROPY_SEEDED_VERSION &&
            GetSeededEntropy(key, sizeof(key)) == ENTROPYERR_OK)
            ; // key[] is a key

    BUGS

    SEE ALSO
        GetEntropy(), GetEntropyInfo()

    INTERNALS

******************************************************************************/
{
    AROS_LIBFUNC_INIT

    LONG result;

    if (buffer == NULL)
        return ENTROPYERR_PARAM;

    ObtainSemaphore(&EntropyBase->eb_Lock);

    /* A source that was late may bring what is missing. */
    if (!EntropyBase->eb_Seeded)
        Entropy_CreditHardware(EntropyBase);

    if (EntropyBase->eb_Seeded)
    {
        Entropy_Deliver(EntropyBase, (UBYTE *)buffer, length);
        result = ENTROPYERR_OK;
    }
    else
        result = EntropyBase->eb_HWGather ? ENTROPYERR_NOTSEEDED : ENTROPYERR_NOSOURCE;

    ReleaseSemaphore(&EntropyBase->eb_Lock);

    return result;

    AROS_LIBFUNC_EXIT
} /* GetSeededEntropy */
