/*
    Copyright (C) 2017-2026, The AROS Development Team. All rights reserved.
*/

/* Pin a task that predates CPU affinity to the boot CPU */
static BOOL Exec_X86AssignBootMask(struct Task *task, struct ExecBase *SysBase)
{
    struct IntETask *iet;
    void *aff;

    if (!task || !(task->tc_Flags & TF_ETASK) || !task->tc_UnionETask.tc_ETask)
        return TRUE;

    iet = IntETask(task->tc_UnionETask.tc_ETask);
    if (iet->iet_CpuAffinity)
        return TRUE;

    if (!(aff = KrnAllocCPUMask()))
    {
        bug("[Kernel:SMP] no memory for task affinity masks - staying on one CPU\n");
        return FALSE;
    }
    KrnGetCPUMask(0, aff);
    iet->iet_CpuAffinity = aff;

    return TRUE;
}

static BOOL Exec_X86PrepareAffinity(struct ExecBase *SysBase)
{
    struct Task *currentTask;
    void *SystemCPUMask;

    /*
     * Setup the available CPU Mask in ExecBase,
     * and mark the boot CPU as available
    */
    SystemCPUMask = KrnAllocCPUMask();
    if (!SystemCPUMask)
        return FALSE;
    KrnGetCPUMask(0, SystemCPUMask);

    /*
     * make sure all current tasks have affinity masks. A NULL mask is
     * invalid, so affinity is only switched on once every one has one.
     */
    if (!Exec_X86AssignBootMask(FindTask(NULL), SysBase))
        goto fail;

    ForeachNode(&SysBase->TaskReady, currentTask)
    {
        if (!Exec_X86AssignBootMask(currentTask, SysBase))
            goto fail;
    }
    ForeachNode(&SysBase->TaskWait, currentTask)
    {
        if (!Exec_X86AssignBootMask(currentTask, SysBase))
            goto fail;
    }

    PrivExecBase(SysBase)->CPUMask = SystemCPUMask;
    PrivExecBase(SysBase)->IntFlags |= EXECF_CPUAffinity;
    return TRUE;

fail:
    KrnFreeCPUMask(SystemCPUMask);
    return FALSE;
}
