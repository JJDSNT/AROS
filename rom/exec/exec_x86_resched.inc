/*
    Copyright (C) 2017-2026, The AROS Development Team. All rights reserved.
*/

#if defined(__AROSEXEC_SMP__)
/* Runlist spinlock guarding a task in this state; NULL if it has no runlist. */
static spinlock_t *X86_TaskListSpinLock(ULONG state, struct ExecBase *SysBase)
{
    switch (state)
    {
        case TS_RUN:
            return &PrivExecBase(SysBase)->TaskRunningSpinLock;
        case TS_READY:
            return &PrivExecBase(SysBase)->TaskReadySpinLock;
        case TS_WAIT:
            return &PrivExecBase(SysBase)->TaskWaitSpinLock;
        case TS_SPIN:
            return &PrivExecBase(SysBase)->TaskSpinningLock;
        default:
            return NULL;
    }
}

#endif

#if defined(__AROSEXEC_SMP__)
/* Position of a run list lock in the order they are taken in; -1 for none */
static int X86_TaskListOrder(ULONG state)
{
    switch (state)
    {
        case TS_RUN:
            return 0;
        case TS_READY:
            return 1;
        case TS_WAIT:
            return 2;
        case TS_SPIN:
            return 3;
        default:
            return -1;
    }
}
#endif

/*
 * Put changeTask on the list for newState. On SMP tc_State is written under
 * that list's spinlock, in the same step as the Enqueue(), so another CPU
 * never sees the new state before the task is on the list. dolock is FALSE
 * when the caller holds that lock.
 */
static void X86_SetTaskState(struct Task *changeTask, ULONG newState, BOOL dolock,
                             struct ExecBase *SysBase)
{
#if defined(__AROSEXEC_SMP__)
    spinlock_t *task_listlock = X86_TaskListSpinLock(newState, SysBase);
#endif
    struct List *task_list = NULL;
    D(bug("[Exec:X86] %s(0x%p,%08x)\n", __func__, changeTask, newState));

    switch (newState)
    {
        case TS_RUN:
#if defined(__AROSEXEC_SMP__)
            task_list = &PrivExecBase(SysBase)->TaskRunning;
#endif
            break;
        case TS_READY:
            task_list = &SysBase->TaskReady;
            break;
        case TS_WAIT:
            task_list = &SysBase->TaskWait;
            break;
#if defined(__AROSEXEC_SMP__)
        case TS_SPIN:
            task_list = &PrivExecBase(SysBase)->TaskSpinning;
            break;
#endif
        default:
            break;
    }
    if (task_list)
    {
#if defined(__AROSEXEC_SMP__)
        if (dolock && task_listlock) EXEC_SPINLOCK_LOCK(task_listlock, NULL, SPINLOCK_MODE_WRITE);
#endif
        changeTask->tc_State = newState;
        Enqueue(task_list, &changeTask->tc_Node);
#if defined(__AROSEXEC_SMP__)
        if (dolock && task_listlock) EXEC_SPINLOCK_UNLOCK(task_listlock);
#endif
    }
    else
    {
        changeTask->tc_State = newState;
    }
}

/*
 * krnSysCallReschedTask(): move reschTask to the list for reschState.
 *
 * The caller keeps interrupts off, which is where the run
 * lists are changed. On SMP the rule is that a task's state and the list it
 * is on change together, under the lock of the list it is on. The state
 * says which lock that is, and it can change until the lock is held; so the
 * lock is taken and the state read again, and if it is not what it was the
 * lock is dropped and the whole test made again. Another CPU may have woken
 * the task in the meantime, and then there is nothing left to do.
 *
 * Both lists' locks are held across the move, taken in the order
 * TaskRunning, TaskReady, TaskWait, TaskSpinning, so the task is never on
 * no list with a state that names one.
 *
 * The caller chose this CPU to wake the task on by a mask that
 * SetTaskAffinity() may have changed since, and it asks no CPU to look for
 * a task it still saw waiting. A task is woken on a CPU that may run it, so
 * a task made ready is compared with this CPU here. SetTaskAffinity()
 * writes the mask and then reads the state, and here the state is written
 * before the mask is read: one of the two sees the other's. If the task may
 * not run here, the other CPUs are asked to look.
 */
static void Exec_X86RescheduleTask(struct Task *reschTask, ULONG reschState,
                                   struct ExecBase *SysBase)
{
#if defined(__AROSEXEC_SMP__)
#if defined(__AROS_KERNEL__)
    struct KernelBase *KernelBase = __kernelBase;
#endif
    ULONG oldState;
    spinlock_t *fromLock = NULL, *toLock, *first, *second;
    BOOL unspin = FALSE, elsewhere = FALSE;
#endif

    D(bug("[Exec:X86] %s(0x%p,%08x)\n", __func__, reschTask, reschState));

#if defined(__AROSEXEC_SMP__)
    if (reschState == TS_UNSPIN)
    {
        reschState = TS_READY;
        unspin = TRUE;
    }

    if ((reschState != TS_READY) && (reschState != TS_SPIN) && (reschState != TS_REMOVED))
    {
        bug("[Exec:X86] %s: unexpected state %u for task 0x%p, ignored\n",
            __func__, (unsigned)reschState, reschTask);
        return;
    }

    for (;;)
    {
        oldState = reschTask->tc_State;

        if (reschState == TS_READY)
        {
            /* Only a waiting, spinning or new task is made ready. */
            switch (oldState)
            {
                case TS_WAIT:
                case TS_INVALID:
                case TS_ADDED:
                    break;
                case TS_SPIN:
                    if (unspin)
                        break;
                    /* Fall through */
                default:
                    return;
            }
        }
        else if (reschState == TS_SPIN)
        {
            /* Only a running task goes to the spinning list */
            if (oldState != TS_RUN)
                return;
        }
        else if ((oldState == TS_REMOVED) || (oldState == TS_TOMBSTONED))
        {
            /* Already on its way out, and on no list */
            return;
        }

        fromLock = X86_TaskListSpinLock(oldState, SysBase);
        toLock = (reschState == TS_REMOVED) ? NULL : X86_TaskListSpinLock(reschState, SysBase);

        /* Both locks, in their order */
        first = fromLock;
        second = toLock;
        if (fromLock && toLock && (X86_TaskListOrder(reschState) < X86_TaskListOrder(oldState)))
        {
            first = toLock;
            second = fromLock;
        }
        if (first == second)
            second = NULL;

        if (first)
            EXEC_SPINLOCK_LOCK(first, NULL, SPINLOCK_MODE_WRITE);
        if (second)
            EXEC_SPINLOCK_LOCK(second, NULL, SPINLOCK_MODE_WRITE);

        /*
         * A task on no list (a new one) is known to its creator alone.
         * Otherwise it is on the list its state names, and stays there
         * while that list's lock is held.
         */
        if (!fromLock || (reschTask->tc_State == oldState))
            break;

        if (second)
            EXEC_SPINLOCK_UNLOCK(second);
        if (first)
            EXEC_SPINLOCK_UNLOCK(first);
    }

    if ((reschState == TS_REMOVED) && (oldState == TS_RUN) &&
        (reschTask != GET_THIS_TASK) && GetIntETask(reschTask))
    {
        /*
         * It is running on another CPU, and only that CPU can take it off
         * itself. It stays on TaskRunning, marked: the CPU drops it the
         * next time it is about to return to it (core_EvictTask(),
         * rom/kernel/kernel_intr.c), and then makes it TS_INVALID.
         * RemTask() asks that CPU to reschedule and waits for that.
         */
        GetIntETask(reschTask)->iet_Evict = TRUE;
        __atomic_store_n(&reschTask->tc_State, TS_REMOVED, __ATOMIC_RELEASE);

        if (second)
            EXEC_SPINLOCK_UNLOCK(second);
        if (first)
            EXEC_SPINLOCK_UNLOCK(first);
        return;
    }

    if (fromLock)
        Remove(&reschTask->tc_Node);

    if (reschState == TS_REMOVED)
    {
        reschTask->tc_State = TS_TOMBSTONED;
    }
    else
    {
        /* The destination list's lock is held already */
        X86_SetTaskState(reschTask, reschState, FALSE, SysBase);
        if ((reschState == TS_READY) &&
            (PrivExecBase(SysBase)->IntFlags & EXECF_CPUAffinity) &&
            GetIntETask(reschTask))
        {
            __atomic_thread_fence(__ATOMIC_SEQ_CST);
            elsewhere = !KrnCPUInMask(KrnGetCPUNumber(),
                                      GetIntETask(reschTask)->iet_CpuAffinity);
        }
    }

    if (second)
        EXEC_SPINLOCK_UNLOCK(second);
    if (first)
        EXEC_SPINLOCK_UNLOCK(first);

    /* The task may be running or gone by now: nothing of it is read here */
    if (elsewhere)
        KrnScheduleCPU((void *)TASKAFFINITY_ALL_BUT_SELF);
#else
    if ((reschTask->tc_State != TS_INVALID) && (reschTask->tc_State != TS_RUN))
        Remove(&reschTask->tc_Node);
    X86_SetTaskState(reschTask, reschState, (BOOL)(reschTask->tc_State != reschState), SysBase);
#endif

    return;
}
