/*
    Copyright (C) 2003-2013, The AROS Development Team. All rights reserved.
*/

#include <aros/debug.h>
#include <aros/libcall.h>
#include <proto/exec.h>
#include <exec/memheaderext.h>

#include "exec_intern.h"

/*****************************************************************************

    NAME */

        AROS_LH2(void, FreeVecPooled,

/*  SYNOPSIS */
        AROS_LHA(APTR, poolHeader, A0),
        AROS_LHA(APTR, memory, A1),

/* LOCATION */
        struct ExecBase *, SysBase, 170, Exec)

/*  FUNCTION
        Free memory that was allocated out of a private memory pool by
        AllocVecPooled().

    INPUTS
        poolHeader - Handle of the memory pool
        memory     - Pointer to the memory

    RESULT

    NOTES

    EXAMPLE

    BUGS

    SEE ALSO
        CreatePool(), DeletePool(), AllocVecPooled()

    INTERNALS
        In AROS memory allocated from pool remembers where it came from.
        Because of this poolHeader is effectively ignored and is present
        only for compatibility reasons. However, do not rely on this! For
        other operating systems of Amiga(tm) family this is not true!

******************************************************************************/
{
    AROS_LIBFUNC_INIT
    
    struct MemHeaderExt *mhe = (struct MemHeaderExt *)poolHeader;

    /* If there is nothing to free do nothing. */
    if(!memory)
        return;

    if (IsManagedMem(mhe))
    {
        /*
         * Name the caller before handing the pointer to the allocator.
         *
         * A bad free is noticed inside the allocator, long after whoever
         * passed the pointer has returned, and the block address on its own
         * says nothing about who is responsible. Here the caller is still
         * one frame away: this is a library entry point reached through a
         * jump table, so __builtin_return_address(0) is the caller itself.
         * That matters on m68k, where the build omits frame pointers and
         * there is no walk to fall back on -- level 0 is all there is, and
         * it is enough because this is the only door into mhe_FreeVec.
         *
         * mhe_InBounds is the allocator's own answer, so this asks rather
         * than assumes: TLSF walks its area list (tlsf_in_bounds), which is
         * the same check that refusing the free inside tlsf_freevec makes.
         */
        if (mhe->mhe_InBounds && !mhe->mhe_InBounds(mhe, memory, memory))
        {
            struct Task *task = SysBase->ThisTask;

            bug("[FreeVecPooled] REFUSED %p: not in pool %p '%s'"
                " -- caller %p, task %p '%s'\n",
                memory, mhe,
                mhe->mhe_MemHeader.mh_Node.ln_Name ?
                    mhe->mhe_MemHeader.mh_Node.ln_Name : "<unnamed>",
                __builtin_return_address(0), task,
                (task && task->tc_Node.ln_Name) ?
                    task->tc_Node.ln_Name : "<unnamed>");
            return;
        }

        if (mhe->mhe_FreeVec)
            mhe->mhe_FreeVec(mhe, memory);
    }
    else
    {
        if (memory != NULL)
        {
            IPTR *real = (IPTR *) memory;
            IPTR size  = *--real;

            FreePooled(poolHeader, real, size);
        }
    }
    AROS_LIBFUNC_EXIT
} /* FreeVecPooled() */
