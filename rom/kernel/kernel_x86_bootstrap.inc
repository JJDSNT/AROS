/*
    Copyright (C) 2017-2026, The AROS Development Team. All rights reserved.

    Desc: Bootstrap task storage shared by x86 CPU bring-up paths.
*/
#include <exec/rawfmt.h>

extern BOOL Exec_InitETask(struct Task *, struct Task *, struct ExecBase *);
extern void Exec_CleanupETask(struct Task *, struct ExecBase *);

/*
 * Build the bootstrap task for core cpuNo. Runs on the boot CPU before the
 * core enters Exec, so the core never allocates before it has a
 * task: if the allocator's semaphore were contended then, it would wait
 * on behalf of no task at all.
 */

static struct Task *krn_CreateBootstrapTask(ULONG cpuNo,
    struct KernelBase *KernelBase, struct ExecBase *SysBase)
{
    void *bsctx;
    struct MemList *ml;
    const IPTR listSize = sizeof(*ml) + sizeof(struct MemEntry);
    const IPTR nameSize = sizeof("CPU #4294967295 Bootstrap");
    struct Task *bstask;
    ULONG bstNameArg;

    /* Build bootstraps memory list */
    if ((ml = AllocMem(listSize, MEMF_PUBLIC|MEMF_CLEAR)) == NULL)
    {
        bug("[Kernel:%03u] FATAL : Failed to allocate memory for bootstrap task\n", cpuNo);
        return NULL;
    }

    D(bug("[Kernel:%03u] %s: Allocated memory list for bootstrap task\n", cpuNo, __func__);)

    ml->ml_ME[0].me_Length = sizeof(struct Task);
    if ((ml->ml_ME[0].me_Addr = AllocMem(sizeof(struct Task), MEMF_PUBLIC|MEMF_CLEAR)) == NULL)
    {
        bug("[Kernel:%03u] FATAL : Failed to allocate task for bootstrap\n", cpuNo);
        FreeMem(ml, listSize);
        return NULL;
    }

    bstask = (struct Task *)ml->ml_ME[0].me_Addr;
    D(bug("[Kernel:%03u] %s: Bootstrap task @ 0x%p\n", cpuNo, __func__, bstask);)

    NEWLIST(&bstask->tc_MemEntry);

    D(bug("[Kernel:%03u] %s: Allocating CPU context...\n", cpuNo, __func__);)
    if ((bsctx = KrnCreateContext()) == NULL)
    {
        bug("[Kernel:%03u] FATAL : Failed to create the bootstrap Task context\n", cpuNo);
        FreeMem(ml->ml_ME[0].me_Addr, ml->ml_ME[0].me_Length);
        FreeMem(ml, listSize);
        return NULL;
    }
    D(bug("[Kernel:%03u] %s: CPU Ctx @ 0x%p\n", cpuNo, __func__, bsctx);)

    ml->ml_ME[1].me_Length = nameSize;
    if ((ml->ml_ME[1].me_Addr = AllocMem(nameSize, MEMF_PUBLIC)) == NULL)
    {
        bug("[Kernel:%03u] FATAL : Failed to allocate the bootstrap Task name\n", cpuNo);
        KrnDeleteContext(bsctx);
        FreeMem(ml->ml_ME[0].me_Addr, ml->ml_ME[0].me_Length);
        FreeMem(ml, listSize);
        return NULL;
    }

    bstask->tc_Node.ln_Name = ml->ml_ME[1].me_Addr;
    bstNameArg = cpuNo;
    RawDoFmt("CPU #%03lu Bootstrap", (RAWARG)&bstNameArg, RAWFMTFUNC_STRING, bstask->tc_Node.ln_Name);

    ml->ml_NumEntries      = 2;
    AddTail(&bstask->tc_MemEntry, &ml->ml_Node);

    D(bug("[Kernel:%03u] %s: Task Memory Allocated\n", cpuNo, __func__);)

    bstask->tc_Node.ln_Type = NT_TASK;
    bstask->tc_Node.ln_Pri  = 0;
    bstask->tc_State        = TS_READY;
    bstask->tc_SigAlloc     = 0xFFFF;

    /* Create an ETask structure and attach CPU context */
    if (!Exec_InitETask(bstask, NULL, SysBase))
    {
        bug("[Kernel:%03u] FATAL : Failed to initialize bootstrap ETask\n", cpuNo);
        KrnDeleteContext(bsctx);
        FreeMem(ml->ml_ME[1].me_Addr, ml->ml_ME[1].me_Length);
        FreeMem(ml->ml_ME[0].me_Addr, ml->ml_ME[0].me_Length);
        FreeMem(ml, listSize);
        return NULL;
    }
    bstask->tc_UnionETask.tc_ETask->et_RegFrame = bsctx;

    D(bug("[Kernel:%03u] %s: ETask initialized\n", cpuNo, __func__);)

    return bstask;
}

/* Free an unpublished bootstrap task after all users have released it. */
static void krn_DisposeBootstrapTask(struct Task *bstask,
    struct KernelBase *KernelBase, struct ExecBase *SysBase)
{
    struct MemList *mb, *mbnext;

    KrnDeleteContext(bstask->tc_UnionETask.tc_ETask->et_RegFrame);
    Exec_CleanupETask(bstask, SysBase);

    /* The task itself is in one of these MemLists */
    bstask->tc_MemEntry.lh_TailPred->ln_Succ = NULL;
    for (mb = (struct MemList *)bstask->tc_MemEntry.lh_Head; mb; mb = mbnext)
    {
        mbnext = (struct MemList *)mb->ml_Node.ln_Succ;
        FreeEntry(mb);
    }
}
