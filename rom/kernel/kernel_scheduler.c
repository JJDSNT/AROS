/*
    Copyright (C) 1995-2018, The AROS Development Team. All rights reserved.

    Desc:
*/

#include <exec/alerts.h>
#include <exec/execbase.h>
#include <proto/exec.h>

#include <kernel_base.h>
#include <kernel_debug.h>
#include <kernel_scheduler.h>
#if defined(AROS_LINUX_HOSTED_IPI) && defined(__AROSEXEC_SMP__)
#define __AROS_KERNEL__
#include <aros/atomic.h>
#include "exec_intern.h"
#include "etask.h"
#else
#define AROS_NO_ATOMIC_OPERATIONS
#endif
#include "exec_platform.h"

#undef D
#define D(x)

#ifdef AROS_LINUX_HOSTED_IPI
#define core_Schedule hosted_up_schedule
#define core_Switch hosted_up_switch
#define core_Dispatch hosted_up_dispatch
#endif

/*
 * Schedule the currently running task away. Put it into the TaskReady list
 * in some smart way. This function is subject of change and it will be probably replaced
 * by some plugin system in the future
 */
BOOL core_Schedule(void)
{
    struct Task *task = GET_THIS_TASK;

    D(bug("[KRN] core_Schedule()\n"));

    FLAG_SCHEDSWITCH_CLEAR;

    if (task->tc_State == TS_REMOVED)
        return FALSE;

    /* If task has pending exception, reschedule it so that the dispatcher may handle the exception */
    if (!(task->tc_Flags & TF_EXCEPT))
    {
        BYTE pri;

        /* Is the TaskReady empty? If yes, then the running task is the only one. Let it work */
        if (IsListEmpty(&SysBase->TaskReady))
            return FALSE;

        /* Does the TaskReady list contain tasks with priority equal to or lower than current task?
         * If so, then check further... */
        pri = ((struct Task*)GetHead(&SysBase->TaskReady))->tc_Node.ln_Pri;
        if (pri <= task->tc_Node.ln_Pri)
        {
            /* If the running task did not used it's whole quantum yet, let it work */
            if (!FLAG_SCHEDQUANTUM_ISSET)
                return FALSE;
        }
    }

    D(bug("[KRN] Rescheduling required\n"));

    /* Select new task to run */
    return TRUE;
}

/* Actually switch away from the task */
void core_Switch(void)
{
    struct Task *task = GET_THIS_TASK;
    ULONG showAlert = 0;

    D(bug("[KRN] core_Switch(): Old task = %p (%s)\n", task, task->tc_Node.ln_Name));

    if (task->tc_State != TS_RUN)
        Remove(&task->tc_Node);

    if ((task->tc_State != TS_WAIT) && (task->tc_State != TS_REMOVED))
        task->tc_State = TS_READY;

#ifndef __mc68000
    if (task->tc_SPReg <= task->tc_SPLower || task->tc_SPReg > task->tc_SPUpper)
    {
        bug("[KRN] Task %s went out of stack limits\n", task->tc_Node.ln_Name);
        bug("[KRN] Lower %p, upper %p, SP %p\n", task->tc_SPLower, task->tc_SPUpper, task->tc_SPReg);
        /*
         * Suspend the task to stop it from causing more harm. In some rare cases, if the task is holding
         * lock on some global/library semaphore it will most likelly mean immenent freeze. In most cases
         * however, user will be shown an alert.
         */
        task->tc_SigWait    = 0;
        task->tc_State      = TS_WAIT;

        showAlert = AN_StackProbe;
    }
#endif

    task->tc_IDNestCnt = IDNESTCOUNT_GET;

    if (task->tc_State == TS_READY)
    {
        if (task->tc_Flags & TF_SWITCH)
            AROS_UFC1NR(void, task->tc_Switch, AROS_UFCA(struct ExecBase *, SysBase, A6));
        Enqueue(&SysBase->TaskReady, &task->tc_Node);
    }
    else if (task->tc_State != TS_REMOVED)
    {
        D(bug("[KRN] Setting '%s' @ 0x%p to wait\n", task->tc_Node.ln_Name, task));
        Enqueue(&SysBase->TaskWait, &task->tc_Node);
    }
    if (showAlert)
        Alert(showAlert);
}

/*
 * Task dispatcher. Basically it may be the same one no matter
 * what scheduling algorithm is used (except SysBase->Elapsed reloading)
 */
struct Task *core_Dispatch(void)
{
    struct Task *task;

    D(bug("[KRN] core_Dispatch()\n"));

    task = (struct Task *)REMHEAD(&SysBase->TaskReady);
    if (!task)
    {
        /* Is the list of ready tasks empty? Well, go idle. */
        D(bug("[KRN] No ready tasks, entering sleep mode\n"));

        /*
         * Idle counter is incremented every time when we enter here,
         * not only once. This is correct.
         */
        SysBase->IdleCount++;
        FLAG_SCHEDSWITCH_SET;

        return NULL;
    }

    if (task->tc_State == TS_READY)
    {
        IDNESTCOUNT_SET(task->tc_IDNestCnt);
        SET_THIS_TASK(task);
        SCHEDELAPSED_SET(SCHEDQUANTUM_GET);
        FLAG_SCHEDQUANTUM_CLEAR;
        /*
         * Check the stack of the task we are about to launch.
         * Unfortunately original m68k programs can change stack manually without updating SPLower or SPUpper.
         * For example WB3.1 C:SetPatch adds exec/OpenDevice() patch that swaps stacks manually.
         * Result is that _all_ programs that call OpenDevice() crash if stack is checked.
         */
#ifndef __mc68000
        if (task->tc_SPReg <= task->tc_SPLower || task->tc_SPReg > task->tc_SPUpper)
            task->tc_State     = TS_WAIT;
        else
#endif
            task->tc_State     = TS_RUN;
    }

    if (task->tc_State != TS_RUN)
    {
        D(bug("[KRN] Skipping '%s' @ 0x%p (state %08x)\n", task->tc_Node.ln_Name, task, task->tc_State));

        core_Switch();
        task = core_Dispatch();
    }
    else
    {
        D(bug("[KRN] New task = %p (%s)\n", task, task->tc_Node.ln_Name));

        SysBase->DispCount++;
        if (task->tc_Flags & TF_LAUNCH)
            AROS_UFC1NR(void, task->tc_Launch, AROS_UFCA(struct ExecBase *, SysBase, A6));
    }

    /* Leave interrupt and jump to the new task */
    return task;
}


#ifdef AROS_LINUX_HOSTED_IPI
#undef core_Schedule
#undef core_Switch
#undef core_Dispatch

#define __KERNEL_NOLIBBASE__
#include <proto/kernel.h>
#include <aros/cpu.h>
#include <kernel_globals.h>

#if defined(__AROSEXEC_SMP__)
BOOL core_HostedQueueDispatchProbe(struct Task *task, BOOL enter)
{
    struct IntExecBase *exec = PrivExecBase(SysBase);
    BOOL changed = FALSE;
    KrnSpinLock(&exec->TaskReadySpinLock, NULL, SPINLOCK_MODE_WRITE);
    if (enter)
    {
        /* The boot CPU polls IPIs while the probe owns the ready queue. */
        if (IsListEmpty(&SysBase->TaskReady))
        {
            Enqueue(&SysBase->TaskReady, &task->tc_Node);
            changed = TRUE;
        }
    }
    else if (GetHead(&SysBase->TaskReady) == &task->tc_Node &&
             GetSucc(&task->tc_Node) == NULL && task->tc_State == TS_READY)
    {
        REMOVE(&task->tc_Node);
        changed = TRUE;
    }
    KrnSpinUnLock(&exec->TaskReadySpinLock);
    return changed;
}

void core_HostedBootstrapRunning(struct Task *task, ULONG cpu, BOOL enter)
{
    struct IntExecBase *exec = PrivExecBase(SysBase);
    KrnSpinLock(&exec->TaskRunningSpinLock, NULL, SPINLOCK_MODE_WRITE);
    if (enter)
    {
        GetIntETask(task)->iet_CpuNumber = cpu;
        SET_THIS_TASK_LOCKED(task);
        __atomic_store_n(&task->tc_State, TS_RUN, __ATOMIC_RELEASE);
    }
    else
    {
        REMOVE(&task->tc_Node);
        SET_THIS_TASK_LOCKED(NULL);
        /* Restore the private descriptor, which goes back to the boot CPU. */
        task->tc_State = TS_READY;
    }
    KrnSpinUnLock(&exec->TaskRunningSpinLock);
}

BOOL core_HostedCheckBootstrapRunning(struct Task *task, BOOL expected)
{
    struct IntExecBase *exec = PrivExecBase(SysBase);
    BOOL matches = !expected;
    KrnSpinLock(&exec->TaskRunningSpinLock, NULL, SPINLOCK_MODE_READ);
    for (struct Node *node = GetHead(&exec->TaskRunning); node; node = GetSucc(node))
        if (node == &task->tc_Node)
        {
            matches = expected && task->tc_State == TS_RUN && GetIntETask(task)->iet_CpuNumber == 1;
            break;
        }
    KrnSpinUnLock(&exec->TaskRunningSpinLock);
    return matches;
}
#endif

static void hosted_stack_alert(struct Task *task, struct ExecBase *base)
{
    (void)task;
    (void)base;
    Alert(AN_StackProbe);
}

/* The shared scheduler is first exercised on CPU 0. The ordinary hosted
 * boot keeps its existing scheduler while the SMP ownership code is gated. */
#define core_Schedule hosted_x86_schedule
#define core_Switch hosted_x86_switch
#define core_Dispatch hosted_x86_dispatch
#define Exec_StackProbe hosted_stack_alert
#undef DEBUG
#define DEBUG 0
#define DSCHED(x)
#define DEBUGCOLOR_SET
#define DEBUGCOLOR_RESET
#define KRN_SCHED_CPU_IN_MASK KrnCPUInMask
/* Unix returns to its signal wait when no eligible task is ready. */
#define KRN_SCHED_NO_REUSE_OUTGOING
#if defined(__AROSEXEC_SMP__)
#define KRN_SCHED_RELEASE_OUTGOING
/* A hosted idle CPU sleeps without a timer: migration must wake it. */
BOOL core_HostedScheduleCPUs(void *mask, struct KernelBase *KernelBase);
#define KRN_SCHED_LEAVE_EXCLUDED_CPU
#define KRN_SCHED_NOTIFY_MIGRATION() \
    core_HostedScheduleCPUs((void *)TASKAFFINITY_ALL_BUT_SELF, KernelBase)
#endif
#include <kernel_x86_scheduler.inc>
#undef core_Schedule
#undef core_Switch
#undef core_Dispatch

BOOL core_Schedule(void)
{
#if !defined(__AROSEXEC_SMP__)
    if (!__atomic_load_n(&hosted_exec_slots, __ATOMIC_ACQUIRE))
        return hosted_up_schedule();
#endif
    return hosted_x86_schedule();
}

void core_Switch(void)
{
#if !defined(__AROSEXEC_SMP__)
    if (!__atomic_load_n(&hosted_exec_slots, __ATOMIC_ACQUIRE))
    {
        hosted_up_switch();
        return;
    }
#endif
    hosted_x86_switch();
}

struct Task *core_Dispatch(void)
{
#if !defined(__AROSEXEC_SMP__)
    if (!__atomic_load_n(&hosted_exec_slots, __ATOMIC_ACQUIRE))
        return hosted_up_dispatch();
#endif

    static BOOL reported, idle_reported;
    BOOL boot_cpu = KrnGetCPUNumber() == 0;
    struct Task *task = hosted_x86_dispatch();
    if (task)
    {
        if (boot_cpu && !reported)
        {
            reported = TRUE;
            nbug("[H3] shared x86 scheduler dispatched an Exec task on CPU 0\n");
        }
        if (task->tc_Flags & TF_LAUNCH)
            AROS_UFC1NR(void, task->tc_Launch, AROS_UFCA(struct ExecBase *, SysBase, A6));
    }
    else if (boot_cpu && !idle_reported)
    {
        idle_reported = TRUE;
        nbug("[H3] shared x86 scheduler returned to hosted idle\n");
#if defined(__AROSEXEC_SMP__)
        if (!GET_THIS_TASK)
            nbug("[SMP] hosted idle has no current Exec task\n");
        else
            nbug("[SMP] hosted idle retained a current Exec task\n");
#endif
    }
    return task;
}
#endif
