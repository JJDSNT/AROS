/*
    Copyright (C) 1995-2021, The AROS Development Team. All rights reserved.
*/

#include <exec/alerts.h>
#include <exec/execbase.h>
#include <hardware/intbits.h>
#include <proto/exec.h>

#include "hostinterface.h"
#include "kernel_base.h"
#include "kernel_debug.h"
#include "kernel_globals.h"
#include "kernel_intern.h"
#include "kernel_intr.h"
#include "kernel_scheduler.h"
#include "kernel_unix.h"

#include <unistd.h>
#include <time.h>

#define D(x)
#define BILLION 1000000000L

extern struct HostInterface *HostIFace;
extern UQUAD getIETPriv1(struct Task *);
extern void setIETPriv1(struct Task *, UQUAD);
extern void setIETPrivTime(struct Task *, ULONG, ULONG, ULONG);

#define INVALID_CPU_STAMP (~0ULL)
static clockid_t task_clock = CLOCK_PROCESS_CPUTIME_ID;

static int *context_errno(struct PlatformData *pd)
{
#ifdef AROS_LINUX_HOSTED_IPI
    if (__atomic_load_n(&hosted_cpu_local, __ATOMIC_ACQUIRE) &&
        HostIFace->Version >= HOSTINTERFACE_CONTEXT_VERSION)
        return HostIFace->h2->context_errno();
#endif
    return pd->errnoPtr;
}

#ifdef AROS_LINUX_HOSTED_IPI
static unsigned int report_thread_clock;

BOOL cpu_SetupLocalAccounting(void)
{
    uint64_t seconds, ns;
    struct Task *task = GET_THIS_TASK;

    if (HostIFace->host_GetTime(CLOCK_THREAD_CPUTIME_ID, &seconds, &ns) != 0)
        return FALSE;
    if (task && (task->tc_Flags & TF_ETASK))
        setIETPriv1(task, (seconds << 32) | ns);
    task_clock = CLOCK_THREAD_CPUTIME_ID;
    report_thread_clock = 1;
    return TRUE;
}
#endif

#if defined(AROS_LINUX_HOSTED_IPI) && defined(__AROSEXEC_SMP__)
void core_HostedDeviceSignals(struct PlatformData *pd, sigset_t *mask, BOOL block)
{
    if (core_HostedOnlineCPUNumber() == 0)
        return;

    /* The hosted timer and UnixIO signals are process-directed. */
    if (block)
    {
        SIGADDSET(mask, SIGALRM);
        SIGADDSET(mask, SIGVTALRM);
        SIGADDSET(mask, SIGIO);
    }
    else
    {
        SIGDELSET(mask, SIGALRM);
        SIGDELSET(mask, SIGVTALRM);
        SIGDELSET(mask, SIGIO);
    }
}
#endif

/*
 * Task exception handler.
 * Exceptions work in a way similar to MinGW32 port. We can't manipulate stack inside
 * UNIX signal handler, because context's SP is set to a point where it was at the moment
 * when signal was caught. Signal handler uses some processes' stack space by itself, and
 * if we try to use some space below SP, we will clobber signal handler's stack.
 * In order to overcome this we disable interrupts and jump to exception handler. Since
 * interrupts are disabled, et_RegFrame of our task still contains original context (saved
 * at the moment of task switch). In our exception handler we already left the signal handler,
 * so we can allocate some storage on stack and place our context there. After this we call
 * exec's Exception().
 * When we return, we place our saved context back into et_RegFrame and cause a SysCall (SIGUSR1)
 * with a special TS_EXCEPT state. SysCall handler will know then that it needs just to dispatch
 * the same task with the saved context (see cpu_DispatchContext() routine).
 */
static void cpu_Exception(void)
{
    struct KernelBase *KernelBase = getKernelBase();
    /* Save return context and IDNestCnt on stack */
    struct Task *task = GET_THIS_TASK;
    char nestCnt = task->tc_IDNestCnt;
    char save[KernelBase->kb_ContextSize];
    APTR savesp;

    /* Save original context */
    CopyMem(task->tc_UnionETask.tc_ETask->et_RegFrame, save, KernelBase->kb_ContextSize);
    savesp = task->tc_SPReg;

    Exception();

    /* Restore saved task state and resume it. Note that interrupts are
       disabled again here */
    task->tc_IDNestCnt = nestCnt;
    IDNESTCOUNT_SET(nestCnt);

    /* Restore saved context */
    CopyMem(save, task->tc_UnionETask.tc_ETask->et_RegFrame, KernelBase->kb_ContextSize);
    task->tc_SPReg = savesp;

    /* This tells task switcher that we are returning from the exception */
    GET_THIS_TASK->tc_State = TS_EXCEPT;

    /* System call */
    KernelBase->kb_PlatformData->iface->raise(SIGUSR1);
    AROS_HOST_BARRIER
}

void cpu_Switch(regs_t *regs)
{
    struct KernelBase *KernelBase = getKernelBase();
    struct Task *task = GET_THIS_TASK;
    struct AROSCPUContext *ctx = task->tc_UnionETask.tc_ETask->et_RegFrame;
    uint64_t seconds, ns;
    u_int64_t diff;
    UQUAD tp1;

    D(bug("[KRN] cpu_Switch(), task %p (%s)\n", task, task->tc_Node.ln_Name));
    D(PRINT_SC(regs));

    int saved_errno = *context_errno(KernelBase->kb_PlatformData);
    int accounted = HostIFace->host_GetTime(task_clock, &seconds, &ns) == 0;

#if defined(AROS_LINUX_HOSTED_IPI) && defined(__AROSEXEC_SMP__)
    if (core_HostedOnlineCPUNumber() == 0 && __atomic_load_n(&hosted_check_stack, __ATOMIC_RELAXED))
    {
        char marker;
        core_CheckSignalStack(&marker);
    }
#endif

    SAVEREGS(ctx, regs);
    ctx->errno_backup = saved_errno;
    task->tc_SPReg = (APTR)SP(regs);

    tp1 = getIETPriv1(task);
    if (accounted && tp1 != INVALID_CPU_STAMP)
    {
        UQUAD now = BILLION * seconds + ns;
        UQUAD then = BILLION * (tp1 >> 32) + (tp1 & 0xFFFFFFFF);
        if (now >= then)
        {
            diff = now - then;
            setIETPrivTime(task, diff, diff / BILLION, diff % BILLION);
        }
    }

    core_Switch();
}

void cpu_Dispatch(regs_t *regs)
{
    struct KernelBase *KernelBase = getKernelBase();
    struct PlatformData *pd = KernelBase->kb_PlatformData;
    uint64_t seconds, ns;
    struct Task *task;
    sigset_t sigs;

#if defined(AROS_LINUX_HOSTED_IPI) && defined(__AROSEXEC_SMP__)
    core_HostedCancelDispatchQuantum();
#endif

    /* This macro relies on 'pd' being present */
    SIGEMPTYSET(&sigs);
#if defined(AROS_LINUX_HOSTED_IPI) && defined(__AROSEXEC_SMP__)
    core_HostedDeviceSignals(pd, &sigs, TRUE);
#endif

    while (!(task = core_Dispatch()))
    {
#if defined(AROS_LINUX_HOSTED_IPI) && defined(__AROSEXEC_SMP__)
        core_HostedArmIdleTick();
#endif
        /* Sleep almost forever ;) */
        KernelBase->kb_PlatformData->iface->sigsuspend(&sigs);
        AROS_HOST_BARRIER
#if defined(AROS_LINUX_HOSTED_IPI) && defined(__AROSEXEC_SMP__)
        core_HostedCancelDispatchQuantum();
#endif

        if (
#if defined(AROS_LINUX_HOSTED_IPI) && defined(__AROSEXEC_SMP__)
            core_HostedOnlineCPUNumber() == 0 &&
#endif
            (SysBase->SysFlags & SFF_SoftInt))
            core_Cause(INTB_SOFTINT, 1L << INTB_SOFTINT);
    }

    D(bug("[KRN] cpu_Dispatch(), task %p (%s)\n", task, task->tc_Node.ln_Name));

    if (HostIFace->host_GetTime(task_clock, &seconds, &ns) == 0)
    {
        setIETPriv1(task, (seconds << 32) | ns);
#ifdef AROS_LINUX_HOSTED_IPI
        if (__atomic_exchange_n(&report_thread_clock, 0, __ATOMIC_RELAXED))
            nbug("[H3] Exec dispatch uses the host thread CPU clock\n");
#endif
    }
    else
        setIETPriv1(task, INVALID_CPU_STAMP);

#if defined(AROS_LINUX_HOSTED_IPI) && defined(__AROSEXEC_SMP__)
    core_HostedArmDispatchQuantum();
#endif
    cpu_DispatchContext(task, regs, pd);
}

void cpu_DispatchContext(struct Task *task, regs_t *regs, struct PlatformData *pd)
{
    struct AROSCPUContext *ctx = task->tc_UnionETask.tc_ETask->et_RegFrame;

    RESTOREREGS(ctx, regs);
    *context_errno(pd) = ctx->errno_backup;

    D(PRINT_SC(regs));

    if (task->tc_Flags & TF_EXCEPT)
    {
        /* Disable interrupts, otherwise we may lose saved context */
        IDNESTCOUNT_SET(0);

        /* Manipulate the current cpu context so Exec_Exception gets
           excecuted after we leave the kernel resp. the signal handler. */
        PC(regs) = (IPTR)cpu_Exception;
    }

    /*
     * Adjust user mode interrupts state.
     * Brackets MUST present, these are complex macros.
     */
    if (IDNESTCOUNT_GET < 0)
    {
        SC_ENABLE(regs);
    }
    else
    {
        SC_DISABLE(regs);
    }
#if defined(AROS_LINUX_HOSTED_IPI) && defined(__AROSEXEC_SMP__)
    core_HostedDeviceSignals(pd, &regs->uc_sigmask, TRUE);
#endif
}
