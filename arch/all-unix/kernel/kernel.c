/*
    Copyright (C) 1995-2026, The AROS Development Team. All rights reserved.

    Desc: Initialize the interface to the "hardware".
*/

#include <exec/interrupts.h>
#include <exec/execbase.h>
#include <aros/asmcall.h>
#include <aros/atomic.h>
#include <aros/symbolsets.h>
#include <hardware/intbits.h>
#include <proto/exec.h>
#include <proto/hostlib.h>
#include <proto/kernel.h>

#define timeval sys_timeval

#define __AROS_KERNEL__

#include "hostinterface.h"
#include "kernel_base.h"
#include "kernel_debug.h"
#include "kernel_globals.h"
#include "kernel_intr.h"
#include "kernel_intern.h"
#include "kernel_interrupts.h"
#include "kernel_scheduler.h"
#include <kernel_syscall.h>
#include "kernel_unix.h"
#include <kernel_ipicall.h>

#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <signal.h>
#include <unistd.h>

#undef timeval

#define D(x)
#define DSC(x)

#ifdef SIGCORE_NEED_SA_SIGINFO
#define SETHANDLER(sa, h)                       \
    sa.sa_sigaction = h ## _gate;       \
    sa.sa_flags |= SA_SIGINFO
#else
#define SETHANDLER(sa, h)                       \
    sa.sa_handler = h ## _gate;
#endif

static void core_TrapHandler(int sig, regs_t *regs)
{
    struct KernelBase *KernelBase = getKernelBase();
    const struct SignalTranslation *s;
    short amigaTrap;
    struct AROSCPUContext ctx;
    IPTR pc;

    SUPERVISOR_ENTER;

    /* Just for completeness */
    krnRunIRQHandlers(KernelBase, sig);

    bug("[KRN] Trap signal %d, SysBase %p, KernelBase %p\n", sig, SysBase, KernelBase);
    PRINT_SC(regs);

    /* Translate UNIX trap number to CPU and exec trap numbers */
    for (s = sigs; s->sig != -1; s++)
    {
        if (sig == s->sig)
            break;
    }

    /*
     * Trap handler expects struct ExceptionContext, so we have to convert regs_t to it.
     * But first initialize all context area to zero, this is important since it may include
     * pointers to FPU state buffers.
     * TODO: FPU state also can be interesting for debuggers, we need to prepare space for it
     * too. Needs to be enclosed in some macros.
     */
    memset(&ctx, 0, sizeof(ctx));
    SAVEREGS(&ctx, regs);
    pc = PC(regs);

    amigaTrap = s->AmigaTrap;
    if (s->CPUTrap != -1)
    {
        if (krnRunExceptionHandlers(KernelBase, s->CPUTrap, &ctx))
            /* Do not call exec trap handler */
            amigaTrap = -1;
    }

    /*
     * Call exec trap handler if needed.
     * Note that it may return, this means that the it has
     * fixed the problem somehow and we may safely continue.
     */
    if (amigaTrap != -1)
        core_Trap(amigaTrap, &ctx);

    /* Trap handler(s) have possibly modified the context, so
       we convert it back before returning */
    RESTOREREGS(&ctx, regs);

    /*
     * The program counter may have been redirected by the trap path into a
     * crash handling subroutine. Fix up the stack for the redirected entry:
     * - x86_64: the ABI expects (%rsp + 8) % 16 == 0 at a function entry (as
     *   if a return address was just pushed), so push a fake slot.
     * - aarch64 (and others): SP must stay 16-byte aligned at all times; any
     *   SP-relative access faults otherwise, killing the crash handler before
     *   it can run. Never subtract 8 here, just defensively re-align.
     */
    if (pc != PC(regs))
    {
#ifdef __x86_64__
        if ((SP(regs) & 0xf) == 0x0) SP(regs) -= 8;
#else
        if (SP(regs) & 0xf) SP(regs) &= ~(IPTR)0xf;
#endif
    }

    SUPERVISOR_LEAVE;
}

static void core_IRQ(int sig, regs_t *sc)
{
    struct KernelBase *KernelBase = getKernelBase();

#ifdef HOST_OS_darwin
    /*
     * A process-directed signal (e.g. ITIMER_REAL's SIGALRM) can be delivered
     * to any host thread with it unblocked, including workers that host
     * libraries spawn behind our back. Running the scheduler there races the
     * real AROS thread on the global supervisor state. Worse, under a
     * CPU-bound task the host can deliver essentially every tick to such a
     * worker, so simply dropping them disables preemption entirely. Forward
     * the signal to AROS's thread instead: pthread_kill() is
     * async-signal-safe, a pending classic signal coalesces (no storm), and
     * if AROS has it masked (Disable()) it is delivered on Enable().
     */
    {
        struct PlatformData *pd = KernelBase->kb_PlatformData;
        if (pd->aros_host_thread && pd->iface->pthread_self
            && pd->iface->pthread_self() != pd->aros_host_thread)
        {
            if (pd->iface->pthread_kill)
                pd->iface->pthread_kill(pd->aros_host_thread, sig);
            return;
        }
    }
#endif

    SUPERVISOR_ENTER;

    /* Just additional protection - what if there's more than 32 signals? */
    if (sig < IRQ_COUNT)
        krnRunIRQHandlers(KernelBase, sig);

    if (SUPERVISOR_COUNT(KernelBase) == 1)
        core_ExitInterrupt(sc);

    SUPERVISOR_LEAVE;
}

/*
 * This is from sigcore.h - it brings in the definition of the
 * systems initial signal handler, which simply calls
 * sighandler(int signum, regs_t sigcontext)
*/
GLOBAL_SIGNAL_INIT(core_TrapHandler)
GLOBAL_SIGNAL_INIT(core_SysCall)
GLOBAL_SIGNAL_INIT(core_IRQ)

/* libc functions that we use */
static const char *kernel_functions[] =
{
    "raise",
    "sigprocmask",
    "sigsuspend",
    "sigaction",
    "mprotect",
    "read",
    "fcntl",
    "mmap",
    "munmap",
#ifdef HOST_OS_linux
    "__errno_location",
#else
#ifdef HOST_OS_android
    "__errno",
#else
    "__error",
#endif
#endif
#ifdef HOST_OS_darwin
    "sys_icache_invalidate",
#endif
#ifdef HOST_OS_android
    "sigwait",
#else
    "sigemptyset",
    "sigfillset",
    "sigaddset",
    "sigdelset",
#endif
#ifdef HOST_OS_darwin
    "pthread_self",
    "pthread_kill",
    "pthread_sigmask",
#endif
    NULL
};

/*
 * Our post-SINGLETASK initialization code.
 * At this point we are starting up interrupt subsystem.
 * We have hostlib.resource and can use it in order to pick up all needed host OS functions.
 */
#ifdef AROS_LINUX_HOSTED_IPI
#include <utility/tagitem.h>
#include <aros/types/spinlock_s.h>
#include <kernel_x86_bootstrap.inc>
#include <kernel_cpumask.h>

static const struct HostedIPI *hosted_ipi;
static ULONG hosted_boot_polling;
static ULONG hosted_runtime_ipi;
static ULONG hosted_affinity_capacity;

ULONG core_HostedAffinityCapacity(void)
{
    return __atomic_load_n(&hosted_affinity_capacity, __ATOMIC_ACQUIRE);
}
unsigned int hosted_cpu_local;
unsigned int hosted_exec_slots;
#if defined(__AROSEXEC_SMP__)
struct HostedExecState hosted_boot_exec;
static ULONG hosted_online_cpus = 1;

ULONG core_HostedOnlineCPUCount(void)
{
    return __atomic_load_n(&hosted_online_cpus, __ATOMIC_ACQUIRE);
}

#endif

struct HostedExecState *core_SecondaryExecState(void)
{
    return hosted_ipi->exec_state();
}
unsigned int hosted_check_stack;

void core_CheckSignalStack(const void *address)
{
    if (!__atomic_exchange_n(&hosted_check_stack, 0, __ATOMIC_RELAXED))
        return;
#if defined(__AROSEXEC_SMP__)
    if (HostIFace->h2->on_boot_stack(address))
        nbug("[SMP] Exec context switch uses the boot CPU alternate stack\n");
    else
        nbug("[SMP] Exec context switch missed the boot CPU alternate stack\n");
#else
    if (HostIFace->h2->on_boot_stack(address))
        nbug("[H3] Exec syscall uses the boot CPU alternate stack\n");
    else
        nbug("[H3] Exec syscall missed the boot CPU alternate stack\n");
#endif
}

unsigned int *core_LocalSupervisor(void)
{
    return hosted_ipi->supervisor();
}

#if defined(__AROSEXEC_SMP__)
/*
 * The boot CPU's Exec state moves to its slot when the slots come into use,
 * and back when they go. Interrupts are off, and no other CPU is online.
 * SFF_SoftInt is not a CPU's own and stays in SysBase->SysFlags.
 */
static void hosted_enter_exec_slot(void)
{
    HOSTED_EXEC_SLOT(ThisTask) = hosted_boot_exec.ThisTask;
    HOSTED_EXEC_SLOT(Quantum) = hosted_boot_exec.Quantum;
    HOSTED_EXEC_SLOT(Elapsed) = hosted_boot_exec.Elapsed;
    HOSTED_EXEC_SLOT(IDNestCnt) = hosted_boot_exec.IDNestCnt;
    HOSTED_EXEC_SLOT(TDNestCnt) = hosted_boot_exec.TDNestCnt;
    HOSTED_EXEC_SLOT(SysFlags) = SysBase->SysFlags & ~SFF_SoftInt;
}

static void hosted_leave_exec_slot(void)
{
    hosted_boot_exec.ThisTask = HOSTED_EXEC_SLOT(ThisTask);
    hosted_boot_exec.Quantum = HOSTED_EXEC_SLOT(Quantum);
    hosted_boot_exec.Elapsed = HOSTED_EXEC_SLOT(Elapsed);
    hosted_boot_exec.IDNestCnt = HOSTED_EXEC_SLOT(IDNestCnt);
    hosted_boot_exec.TDNestCnt = HOSTED_EXEC_SLOT(TDNestCnt);
    SysBase->SysFlags = (SysBase->SysFlags & SFF_SoftInt) | HOSTED_EXEC_SLOT(SysFlags);
}
#endif

static void hosted_stop_local_cpu(void)
{
    struct KernelBase *KernelBase = getKernelBase();
    UKB(KernelBase)->SupervisorCount = *core_LocalSupervisor();
#if defined(__AROSEXEC_SMP__)
    /* The bootstrap has every signal blocked here */
    if (__atomic_load_n(&hosted_exec_slots, __ATOMIC_ACQUIRE))
        hosted_leave_exec_slot();
#endif
    __atomic_store_n(&hosted_exec_slots, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&hosted_cpu_local, 0, __ATOMIC_RELEASE);
}
static void hosted_ipi_drain(void);
#if defined(__AROSEXEC_SMP__)
static void hosted_probe_runtime_request(void);
#endif

ULONG krnIPIPortThisCPU(void)
{
    return hosted_ipi ? hosted_ipi->cpu() : 0;
}

#if defined(__AROSEXEC_SMP__)
ULONG core_HostedOnlineCPUNumber(void)
{
    if (!__atomic_load_n(&hosted_exec_slots, __ATOMIC_ACQUIRE))
        return 0;
    ULONG cpu = krnIPIPortThisCPU();
    return cpu < core_HostedOnlineCPUCount() ? cpu : 0;
}
#endif

BOOL krnIPIPortAcquireTarget(ULONG cpu)
{
    return hosted_ipi &&
        (cpu != 0 || __atomic_load_n(&hosted_boot_polling, __ATOMIC_ACQUIRE) ||
         __atomic_load_n(&hosted_runtime_ipi, __ATOMIC_ACQUIRE)) &&
        hosted_ipi->acquire(cpu);
}

void krnIPIPortReleaseTarget(ULONG cpu)
{
    hosted_ipi->release(cpu);
}

void krnIPIPortRaise(ULONG cpu, ULONG bits)
{
    (void)bits;
    hosted_ipi->wake(cpu);
}

ULONG krnIPIPortIntrDisable(void)
{
    return hosted_ipi->disable();
}

void krnIPIPortIntrRestore(ULONG flags)
{
    hosted_ipi->restore(flags);
}

BOOL krnIPIPortCanServe(void)
{
    /* Boot-time Exec calls can leave the private signal masked. */
    return __atomic_load_n(&hosted_boot_polling, __ATOMIC_ACQUIRE) &&
        krnIPIPortThisCPU() == 0;
}

void krnIPIPortServe(void)
{
    struct KernelBase *KernelBase = getKernelBase();
    ULONG flags = krnIPIPortIntrDisable();
    SUPERVISOR_ENTER;
    hosted_ipi_drain();
    SUPERVISOR_LEAVE;
    krnIPIPortIntrRestore(flags);
}

BOOL core_HostedScheduleCPUs(void *mask, struct KernelBase *KernelBase)
{
    ULONG capacity = core_HostedAffinityCapacity();
    ULONG self = krnIPIPortThisCPU();
    BOOL local = !mask || KrnCPUInMask(self, mask);

    if (capacity == 1 && self == 0 && mask == (void *)TASKAFFINITY_ALL_BUT_SELF &&
        __atomic_load_n(&hosted_runtime_ipi, __ATOMIC_ACQUIRE))
        krnIPIPost(1, KRN_IPIF_RESCHED);

    if (capacity > 1 && hosted_ipi && __atomic_load_n(&hosted_exec_slots, __ATOMIC_ACQUIRE))
    {
        for (ULONG cpu = 0; cpu < capacity; cpu++)
            if (cpu != self && (!mask || KrnCPUInMask(cpu, mask)))
                krnIPIPost(cpu, KRN_IPIF_RESCHED);
    }
    return local;
}

/*
 * A reschedule request for the calling CPU, with the semantics of the
 * native self-IPI: mark the switch pending and switch now only where the
 * running task allows it. Inside Forbid() or Disable() the pending flag is
 * acted on by Permit() or Enable(); in supervisor mode by the interrupt
 * exit. SC_SCHEDULE itself does not check the nest counts, so it must
 * only be issued where Exec would call KrnSchedule() (see Reschedule()).
 */
void core_HostedRescheduleSelf(struct KernelBase *KernelBase)
{
    FLAG_SCHEDSWITCH_SET;
    if (!SUPERVISOR_COUNT(KernelBase) && GET_THIS_TASK &&
        TDNESTCOUNT_GET < 0 && IDNESTCOUNT_GET < 0)
        krnSysCall(SC_SCHEDULE);
}

static void hosted_ipi_drain(void)
{
    ULONG pending = krnIPIAck(KRN_IPIF_CALL | KRN_IPIF_RESCHED);

    if (pending & KRN_IPIF_RESCHED)
    {
#if defined(__AROSEXEC_SMP__)
        if (__atomic_load_n(&hosted_runtime_ipi, __ATOMIC_ACQUIRE) &&
            krnIPIPortThisCPU() == 1 && !GET_THIS_TASK)
            hosted_probe_runtime_request();
        else
#endif
            FLAG_SCHEDSWITCH_SET;
    }
    if (pending & KRN_IPIF_CALL)
        krnIPICallDrain();
}

AROS_UFH3(IPTR, hosted_resched_observe,
    AROS_UFHA(struct IPIHook *, call, A0),
    AROS_UFHA(APTR, object, A2),
    AROS_UFHA(APTR, message, A1))
{
    AROS_USERFUNC_INIT

    ULONG *flag = (ULONG *)call->ih_Args[0];

    (void)object;
    (void)message;
    *flag = !!FLAG_SCHEDSWITCH_ISSET;
    FLAG_SCHEDSWITCH_CLEAR;
    return 0;

    AROS_USERFUNC_EXIT
}

/* The call queue may already be draining when a separate IPI bit arrives. */
static BOOL hosted_resched_wait(struct Hook *hook)
{
    for (ULONG attempt = 0; attempt < 256; attempt++)
    {
        ULONG flag = (ULONG)-1;
        IPTR arg = (IPTR)&flag;
        if (krnIPICallCPU(hook, 1, FALSE, 1, &arg) != 1)
            return FALSE;
        if (flag == 1)
            return TRUE;
    }
    return FALSE;
}

static BOOL hosted_resched_test(void)
{
    struct KernelBase *KernelBase = getKernelBase();
    struct Hook hook = { .h_Entry = (HOOKFUNC)hosted_resched_observe };
    ULONG flag = (ULONG)-1;
    IPTR arg = (IPTR)&flag;
    BOOL bootSwitch = !!FLAG_SCHEDSWITCH_ISSET;
    void *mask = KrnAllocCPUMask();
    if (!mask)
        return FALSE;

    /* Broadcast to the other admitted CPU, then exercise concrete masks. */
    KrnScheduleCPU((void *)TASKAFFINITY_ALL_BUT_SELF);
    BOOL requested = hosted_resched_wait(&hook);
    KrnClearCPUMask(mask);
    KrnScheduleCPU(mask);
    flag = (ULONG)-1;
    BOOL empty = krnIPICallCPU(&hook, 1, FALSE, 1, &arg) == 1 && flag == 0;
    KrnGetCPUMask(1, mask);
    KrnScheduleCPU(mask);
    KrnScheduleCPU(mask);
    BOOL targeted = hosted_resched_wait(&hook);
    KrnFreeCPUMask(mask);

    if (!requested || !empty || !targeted || bootSwitch != !!FLAG_SCHEDSWITCH_ISSET)
        return FALSE;
    nbug("[H3] reschedule IPI marked only the selected secondary CPU\n");
    return TRUE;
}

AROS_UFH3(IPTR, hosted_ipi_check,
    AROS_UFHA(struct IPIHook *, call, A0),
    AROS_UFHA(APTR, object, A2),
    AROS_UFHA(APTR, message, A1))
{
    AROS_USERFUNC_INIT

    (void)object;
    (void)message;
    struct KernelBase *KernelBase = getKernelBase();
    ULONG *observed = (ULONG *)call->ih_Args[0];
    if (!hosted_cpu_local || KrnIsSuper() == 1)
        *observed = krnIPIPortThisCPU();
    return 0;

    AROS_USERFUNC_EXIT
}

AROS_UFH3(IPTR, hosted_ipi_roundtrip,
    AROS_UFHA(struct IPIHook *, call, A0),
    AROS_UFHA(APTR, object, A2),
    AROS_UFHA(APTR, message, A1))
{
    AROS_USERFUNC_INIT

    struct Hook reply = { .h_Entry = (HOOKFUNC)hosted_ipi_check };
    ULONG *observed = (ULONG *)call->ih_Args[0];
    IPTR arg = (IPTR)&observed[1];

    (void)object;
    (void)message;
    struct KernelBase *KernelBase = getKernelBase();
    if (!hosted_cpu_local || KrnIsSuper() == 1)
        observed[0] = krnIPIPortThisCPU();
    if (krnIPICallCPU(&reply, 0, FALSE, 1, &arg) != 1)
        observed[1] = (ULONG)-1;
    return 0;

    AROS_USERFUNC_EXIT
}

struct HostedCancelCheck
{
    ULONG cancelled;
    ULONG delivered;
    BOOL queued;
};

AROS_UFH3(IPTR, hosted_cancel_count,
    AROS_UFHA(struct IPIHook *, call, A0),
    AROS_UFHA(APTR, object, A2),
    AROS_UFHA(APTR, message, A1))
{
    AROS_USERFUNC_INIT

    ULONG *count = (ULONG *)call->ih_Args[1];
    (void)object;
    (void)message;
    (*count)++;
    return 0;

    AROS_USERFUNC_EXIT
}

AROS_UFH3(IPTR, hosted_cancel_queue,
    AROS_UFHA(struct IPIHook *, call, A0),
    AROS_UFHA(APTR, object, A2),
    AROS_UFHA(APTR, message, A1))
{
    AROS_USERFUNC_INIT

    struct HostedCancelCheck *check = (struct HostedCancelCheck *)call->ih_Args[0];
    struct Hook hook = { .h_Entry = (HOOKFUNC)hosted_cancel_count };
    ULONG cpu = krnIPIPortThisCPU();
    IPTR args[] = { 0, (IPTR)&check->cancelled };

    (void)object;
    (void)message;
    check->queued = krnIPICallCPU(&hook, cpu, TRUE, 2, args) == 1;
    args[1] = (IPTR)&check->delivered;
    check->queued = (krnIPICallCPU(&hook, cpu, TRUE, 2, args) == 1) && check->queued;
    /* Both hooks are still queued while this CPU finishes the current IPI. */
    krnIPICallCancel((APTR)hosted_cancel_count, (IPTR)&check->cancelled);
    return 0;

    AROS_USERFUNC_EXIT
}

static BOOL hosted_cancel_test(void)
{
    struct HostedCancelCheck check = { 0 };
    struct Hook hook = { .h_Entry = (HOOKFUNC)hosted_cancel_queue };
    struct Hook fence = { .h_Entry = (HOOKFUNC)hosted_ipi_check };
    IPTR arg = (IPTR)&check;
    ULONG observed = (ULONG)-1;

    BOOL queued = krnIPICallCPU(&hook, 1, FALSE, 1, &arg) == 1;
    arg = (IPTR)&observed;
    /* A later synchronous call waits for earlier entries on this CPU. */
    if (krnIPICallCPU(&fence, 1, FALSE, 1, &arg) != 1 ||
        !queued || !check.queued || observed != 1 ||
        check.cancelled != 0 || check.delivered != 1)
        return FALSE;
    nbug("[H3] directed IPI cancellation dropped only the matching request\n");
    return TRUE;
}

BOOL core_HostedSpinIsSuper(void)
{
    struct KernelBase *KernelBase = getKernelBase();

    return SUPERVISOR_COUNT(KernelBase) != 0;
}

struct Task *core_HostedSpinThisTask(void)
{
    return GET_THIS_TASK;
}

struct HostedSpinTest
{
    spinlock_t lock;
    BOOL expect_reader;
    BOOL expect_writer;
    BOOL observed;
};

AROS_UFH3(IPTR, hosted_spin_check,
    AROS_UFHA(struct IPIHook *, call, A0),
    AROS_UFHA(APTR, object, A2),
    AROS_UFHA(APTR, message, A1))
{
    AROS_USERFUNC_INIT

    struct KernelBase *KernelBase = getKernelBase();
    struct HostedSpinTest *test = (struct HostedSpinTest *)call->ih_Args[0];

    (void)object;
    (void)message;
    BOOL reader = KrnSpinTryLock(&test->lock, SPINLOCK_MODE_READ) != NULL;
    if (reader)
        KrnSpinUnLock(&test->lock);
    BOOL writer = KrnSpinTryLock(&test->lock, SPINLOCK_MODE_WRITE) != NULL;
    test->observed = reader == test->expect_reader &&
        writer == test->expect_writer && (!writer || test->lock.s_Owner == NULL);
    if (writer)
        KrnSpinUnLock(&test->lock);
    return 0;

    AROS_USERFUNC_EXIT
}

static BOOL hosted_spin_test(void)
{
    struct KernelBase *KernelBase = getKernelBase();
    struct HostedSpinTest test = { 0 };
    struct Hook hook = { .h_Entry = (HOOKFUNC)hosted_spin_check };
    ULONG secondary = 2;
    IPTR arg = (IPTR)&test;

    KrnSpinInit(&test.lock);
    if (KrnSpinLock(&test.lock, NULL, SPINLOCK_MODE_WRITE) != &test.lock)
        return FALSE;
    BOOL written = KrnSpinIsLocked(&test.lock) &&
        krnIPICall(&hook, &secondary, 1, FALSE, 1, &arg) == 1 && test.observed;
    KrnSpinUnLock(&test.lock);
    if (!written || KrnSpinLock(&test.lock, NULL, SPINLOCK_MODE_READ) != &test.lock)
        return FALSE;

    test.expect_reader = TRUE;
    test.observed = FALSE;
    BOOL read = krnIPICall(&hook, &secondary, 1, FALSE, 1, &arg) == 1 && test.observed;
    KrnSpinUnLock(&test.lock);
    if (!read || KrnSpinIsLocked(&test.lock))
        return FALSE;

    test.expect_writer = TRUE;
    test.observed = FALSE;
    if (krnIPICall(&hook, &secondary, 1, FALSE, 1, &arg) != 1 ||
        !test.observed || KrnSpinIsLocked(&test.lock))
        return FALSE;

    nbug("[H3] x86 spinlock atomics verified across both CPUs\n");
    nbug("[H3] shared kernel spinlock APIs enforced cross-CPU exclusion\n");
    return TRUE;
}

struct HostedExecCheck
{
    struct Task *task;
    BOOL direct;
    BOOL live;
    BOOL observed;
#if defined(__AROSEXEC_SMP__)
    struct Task *peer;
    ULONG peer_ran;
    BOOL switched;
    BOOL overlap_probe;
    ULONG secondary_ready;
    ULONG boot_progress;
    ULONG peer_overlap;
    struct Task *boot_task;
#endif
};

#if defined(__AROSEXEC_SMP__)
static ULONG hosted_dispatch_probe;
#endif
static struct Task *hosted_return_task;
static ULONG hosted_return_result;
static BOOL hosted_test_signal_return;

#if defined(__AROSEXEC_SMP__)
AROS_UFH3(IPTR, hosted_runtime_ipi_ack,
    AROS_UFHA(struct IPIHook *, call, A0),
    AROS_UFHA(APTR, object, A2),
    AROS_UFHA(APTR, message, A1))
{
    AROS_USERFUNC_INIT
    (void)call;
    (void)object;
    (void)message;
    if (krnIPIPortThisCPU() == 0)
        nbug("[SMP] post-bootstrap directed IPI round trip completed\n");
    return 0;
    AROS_USERFUNC_EXIT
}

static struct Hook hosted_runtime_ack_hook = { .h_Entry = (HOOKFUNC)hosted_runtime_ipi_ack };
static ULONG hosted_runtime_probe_sent;

static void hosted_probe_runtime_request(void)
{
    if (!__atomic_exchange_n(&hosted_runtime_probe_sent, 1, __ATOMIC_ACQ_REL))
        krnIPICallCPU(&hosted_runtime_ack_hook, 0, TRUE, 0, NULL);
}
#endif

static void hosted_ipi_signal_return(void *frame)
{
    struct KernelBase *KernelBase = getKernelBase();
    ULONG cpu = krnIPIPortThisCPU();
    regs_t *regs = frame;

#if defined(__AROSEXEC_SMP__)
    /* Startup diagnostics have transport admission but no scheduler ownership. */
    if (__atomic_load_n(&hosted_exec_slots, __ATOMIC_ACQUIRE) &&
        (!__atomic_load_n(&hosted_boot_polling, __ATOMIC_ACQUIRE) ||
         (cpu == 1 && __atomic_load_n(&hosted_dispatch_probe, __ATOMIC_ACQUIRE))) &&
        cpu < KrnGetCPUCount() && GET_THIS_TASK && FLAG_SCHEDSWITCH_ISSET)
    {
        SUPERVISOR_ENTER;
        core_RescheduleInterrupt(regs);
        SUPERVISOR_LEAVE;
        return;
    }
#endif

    struct Task *task = __atomic_load_n(&hosted_return_task, __ATOMIC_ACQUIRE);
    if (!task || cpu != 1 || !FLAG_SCHEDSWITCH_ISSET)
        return;

    IPTR sp = SP(regs);
    IPTR pc = PC(regs);
    BOOL valid = GET_THIS_TASK == task && TDNESTCOUNT_GET >= 0 && pc &&
        sp >= (IPTR)task->tc_SPLower && sp < (IPTR)task->tc_SPUpper;
    if (valid)
    {
        SUPERVISOR_ENTER;
        core_RescheduleInterrupt(regs);
        SUPERVISOR_LEAVE;
        valid = FLAG_SCHEDSWITCH_ISSET && GET_THIS_TASK == task &&
            PC(regs) == pc && SP(regs) == sp;
    }
    FLAG_SCHEDSWITCH_CLEAR;
    __atomic_store_n(&hosted_return_result, valid ? 1 : 2, __ATOMIC_RELAXED);
}

AROS_UFH3(IPTR, hosted_request_secondary_switch,
    AROS_UFHA(struct IPIHook *, call, A0),
    AROS_UFHA(APTR, object, A2),
    AROS_UFHA(APTR, message, A1))
{
    AROS_USERFUNC_INIT

    (void)call;
    (void)object;
    (void)message;
    KrnScheduleCPU((void *)TASKAFFINITY_ALL_BUT_SELF);
    return 0;

    AROS_USERFUNC_EXIT
}

static BOOL hosted_check_signal_return(struct Task *task)
{
    struct Hook hook = { .h_Entry = (HOOKFUNC)hosted_request_secondary_switch };
    BYTE saved_nesting = TDNESTCOUNT_GET;
    TDNESTCOUNT_SET(0);
    __atomic_store_n(&hosted_return_result, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&hosted_return_task, task, __ATOMIC_RELEASE);

    BOOL sent = krnIPICallCPU(&hook, 0, FALSE, 0, NULL) == 1;
    ULONG observed = 0;
    for (ULONG spin = 0; sent && spin < 10000000 && !observed; spin++)
    {
        asm volatile("pause" ::: "memory");
        observed = __atomic_load_n(&hosted_return_result, __ATOMIC_RELAXED);
    }
    __atomic_store_n(&hosted_return_task, NULL, __ATOMIC_RELEASE);
    TDNESTCOUNT_SET(saved_nesting);

    if (observed != 1)
        return FALSE;
    nbug("[H3] reschedule signal captured the secondary Exec task context\n");
    nbug("[H3] IPI return deferred a forbidden switch and preserved the frame\n");
    return TRUE;
}

extern void *Exec_GetTaskCPUMask(struct Task *task);
extern void *Exec_AllocTaskCPUMask(struct Task *task, struct ExecBase *SysBase);
extern BOOL PrepareContext(struct Task *, APTR, APTR,
    const struct TagItem *, struct ExecBase *);
extern void krn_HostedEnterBootstrap(IPTR sp, IPTR pc, IPTR arg);
extern void krn_HostedReturnBootstrap(void);

/*
 * Enter the initial task frame and return through TaskExitStub. R12 holds
 * the caller stack pointer across the C entry and its exit stub.
 * The IPI remains masked throughout, including on the task's stack.
 */
asm(
    ".text\n"
    ".hidden krn_HostedEnterBootstrap\n"
    ".type krn_HostedEnterBootstrap,@function\n"
    "krn_HostedEnterBootstrap:\n"
    "pushq %rbp\n"
    "pushq %r12\n"
    "movq %rsp,%r12\n"
    "xorq %rbp,%rbp\n"
    "movq %rdi,%rsp\n"
    "movq %rdx,%rdi\n"
    "jmp *%rsi\n"
    ".size krn_HostedEnterBootstrap,.-krn_HostedEnterBootstrap\n"
    ".hidden krn_HostedReturnBootstrap\n"
    ".type krn_HostedReturnBootstrap,@function\n"
    "krn_HostedReturnBootstrap:\n"
    "movq %r12,%rsp\n"
    "popq %r12\n"
    "popq %rbp\n"
    "ret\n"
    ".size krn_HostedReturnBootstrap,.-krn_HostedReturnBootstrap\n"
);

#if defined(__AROSEXEC_SMP__)
void core_HostedBootstrapRunning(struct Task *task, ULONG cpu, BOOL enter);
BOOL core_HostedCheckBootstrapRunning(struct Task *task, BOOL expected);
BOOL core_HostedQueueDispatchProbe(struct Task *task, BOOL enter);

AROS_UFH3(IPTR, hosted_check_running,
    AROS_UFHA(struct IPIHook *, call, A0),
    AROS_UFHA(APTR, object, A2),
    AROS_UFHA(APTR, message, A1))
{
    AROS_USERFUNC_INIT

    struct Task *task = (struct Task *)call->ih_Args[0];
    BOOL *seen = (BOOL *)call->ih_Args[1];
    (void)object;
    (void)message;

    struct KernelBase *KernelBase = getKernelBase();
    *seen = KrnGetCPUNumber() == 0 && KrnGetCPUCount() == 2 &&
        core_HostedCheckBootstrapRunning(task, TRUE);
    return 0;

    AROS_USERFUNC_EXIT
}
#endif

#if defined(__AROSEXEC_SMP__)
static void hosted_quantum_expired(void)
{
    SCHEDELAPSED_SET(0);
    FLAG_SCHEDQUANTUM_SET;
    FLAG_SCHEDSWITCH_SET;
}

/*
 * The idle tick only has to make the idle loop look at the ready list
 * again: returning from the signal ends its sigsuspend().
 */
static void hosted_idle_tick(void)
{
}

static BOOL hosted_can_time_dispatch(void)
{
    return core_HostedOnlineCPUNumber() != 0 &&
        HostIFace->Version >= HOSTINTERFACE_QUANTUM_VERSION &&
        (__atomic_load_n(&hosted_dispatch_probe, __ATOMIC_ACQUIRE) ||
         !__atomic_load_n(&hosted_boot_polling, __ATOMIC_ACQUIRE));
}

void core_HostedCancelDispatchQuantum(void)
{
    if (hosted_can_time_dispatch())
    {
        hosted_ipi->disarm_quantum();
        AROS_HOST_BARRIER
    }
}

void core_HostedArmDispatchQuantum(void)
{
    if (hosted_can_time_dispatch())
    {
        struct KernelBase *KernelBase = getKernelBase();
        ULONG hz = SysBase->VBlankFrequency ? SysBase->VBlankFrequency : 50;
        UQUAD slice = 1000000000ULL * SCHEDQUANTUM_GET / hz;
        ULONG duration = __atomic_load_n(&hosted_dispatch_probe, __ATOMIC_ACQUIRE) ?
            5000000U : (slice > 0xffffffffU ? 0xffffffffU : (ULONG)slice);
        int armed = hosted_ipi->arm_quantum(duration, hosted_quantum_expired);
        AROS_HOST_BARRIER
        if (!armed)
            krnPanic(KernelBase, "Could not arm the hosted scheduler quantum");
    }
}

/*
 * A secondary has no periodic interrupt of its own. While it is idle it
 * wakes once a slice, as a native CPU's local timer would wake it, and
 * looks for work: a task made ready for it whose wake-up went to another
 * CPU, as one can while its affinity mask is being rewritten, is then
 * picked up within a slice instead of when the next IPI happens to come.
 */
void core_HostedArmIdleTick(void)
{
    if (hosted_can_time_dispatch())
    {
        struct KernelBase *KernelBase = getKernelBase();
        ULONG hz = SysBase->VBlankFrequency ? SysBase->VBlankFrequency : 50;
        UQUAD slice = 1000000000ULL * SCHEDQUANTUM_GET / hz;

        hosted_ipi->arm_quantum(slice > 0xffffffffU ? 0xffffffffU : (ULONG)slice, hosted_idle_tick);
        AROS_HOST_BARRIER
    }
}

static BOOL hosted_check_quantum(void)
{
    SCHEDELAPSED_SET(1);
    int armed = hosted_ipi->arm_quantum(5000000, hosted_quantum_expired);
    AROS_HOST_BARRIER
    if (!armed)
    {
        SCHEDELAPSED_SET(0);
        return FALSE;
    }

    ULONG observed = 0;
    for (ULONG spin = 0; spin < 10000000 && !observed; spin++)
    {
        asm volatile("pause" ::: "memory");
        observed = !!FLAG_SCHEDQUANTUM_ISSET;
    }
    int stopped = hosted_ipi->disarm_quantum();
    AROS_HOST_BARRIER
    BOOL expired = observed && FLAG_SCHEDSWITCH_ISSET && !SCHEDELAPSED_GET;
    FLAG_SCHEDQUANTUM_CLEAR;
    FLAG_SCHEDSWITCH_CLEAR;
    SCHEDELAPSED_SET(0);
    return stopped && expired;
}

static void hosted_boot_compute(struct HostedExecCheck *check)
{
    struct KernelBase *KernelBase = getKernelBase();
    struct Task *task = check->boot_task;
    IPTR sp;
    asm volatile("movq %%rsp,%0" : "=r"(sp));
    if (FindTask(NULL) != task || KrnIsSuper() || KrnGetCPUNumber() != 0 ||
        !KrnCPUInMask(0, Exec_GetTaskCPUMask(task)) ||
        sp < (IPTR)task->tc_SPLower || sp >= (IPTR)task->tc_SPUpper)
        return;

    for (ULONG spin = 0; spin < 50000000 &&
         !__atomic_load_n(&check->secondary_ready, __ATOMIC_ACQUIRE); spin++)
        asm volatile("pause" ::: "memory");
    if (!__atomic_load_n(&check->secondary_ready, __ATOMIC_ACQUIRE))
        return;

    for (ULONG spin = 0; spin < 50000000 &&
         !__atomic_load_n(&check->peer_overlap, __ATOMIC_ACQUIRE); spin++)
    {
        __atomic_add_fetch(&check->boot_progress, 1, __ATOMIC_RELAXED);
        asm volatile("pause" ::: "memory");
    }
}

static void hosted_boot_work(void *arg)
{
    struct HostedExecCheck *check = arg;
    struct KernelBase *KernelBase = getKernelBase();
    struct Task *task = check->boot_task;
    if (GET_THIS_TASK)
        return;

    ULONG flags = krnIPIPortIntrDisable();
    SUPERVISOR_ENTER;
    core_HostedBootstrapRunning(task, 0, TRUE);
    SUPERVISOR_LEAVE;
    krnIPIPortIntrRestore(flags);

    struct AROSCPUContext *ctx = GetETask(task)->et_RegFrame;
    krn_HostedEnterBootstrap(ctx->regs.rsp, ctx->regs.rip, ctx->regs.rdi);

    flags = krnIPIPortIntrDisable();
    SUPERVISOR_ENTER;
    core_HostedBootstrapRunning(task, 0, FALSE);
    SUPERVISOR_LEAVE;
    krnIPIPortIntrRestore(flags);
}

static void hosted_peer_entry(struct HostedExecCheck *check)
{
    struct KernelBase *KernelBase = getKernelBase();
    if (check->overlap_probe)
    {
        ULONG start = __atomic_load_n(&check->boot_progress, __ATOMIC_ACQUIRE);
        for (ULONG spin = 0; spin < 50000000; spin++)
        {
            if (__atomic_load_n(&check->boot_progress, __ATOMIC_ACQUIRE) != start)
            {
                __atomic_store_n(&check->peer_overlap, 1, __ATOMIC_RELEASE);
                break;
            }
            asm volatile("pause" ::: "memory");
        }
    }
    if (GET_THIS_TASK != check->peer || KrnGetCPUNumber() != 1)
        krnPanic(KernelBase, "Hosted dispatch selected the wrong secondary task");
    *hosted_ipi->context_errno() = 83;
    AROS_HOST_BARRIER
    asm volatile("movq %0, %%xmm15" :: "r"((UQUAD)0xd760691ab98e10fc));
    __atomic_store_n(&check->peer_ran, 1, __ATOMIC_RELEASE);

    /* Only the timer can return execution to the first task. */
    for (ULONG spin = 0; spin < 10000000; spin++)
        asm volatile("pause" ::: "memory");
    krnPanic(KernelBase, "Secondary dispatch probe failed to switch back");
}

static BOOL hosted_check_dispatch(struct HostedExecCheck *check)
{
    struct KernelBase *KernelBase = getKernelBase();
    ULONG flags = krnIPIPortIntrDisable();
    SUPERVISOR_ENTER;
    BOOL queued = core_HostedQueueDispatchProbe(check->peer, TRUE);
    SUPERVISOR_LEAVE;
    krnIPIPortIntrRestore(flags);
    if (!queued)
        return FALSE;

    SCHEDQUANTUM_SET(SCHEDQUANTUM_VALUE);
    SCHEDELAPSED_SET(SCHEDQUANTUM_GET);
    if (check->overlap_probe)
        __atomic_store_n(&check->secondary_ready, 1, __ATOMIC_RELEASE);
    __atomic_store_n(&hosted_dispatch_probe, 1, __ATOMIC_RELEASE);
    int *host_errno = hosted_ipi->context_errno();
    AROS_HOST_BARRIER
    int saved_errno = *host_errno;
    *host_errno = 37;
    const UQUAD xmm_expected = 0x3a1f78c065b4e2d9ULL;
    UQUAD xmm_restored;
    /* Hosted kernel C code does not use SSE registers. */
    asm volatile("movq %0, %%xmm15" :: "r"(xmm_expected) : "memory");
    int armed = hosted_ipi->arm_quantum(5000000, hosted_quantum_expired);
    AROS_HOST_BARRIER
    for (ULONG spin = 0; armed && spin < 10000000 &&
         !__atomic_load_n(&check->peer_ran, __ATOMIC_ACQUIRE); spin++)
        asm volatile("pause" ::: "memory");

    asm volatile("movq %%xmm15, %0" : "=r"(xmm_restored) :: "memory");
    int restored_errno = *host_errno;
    flags = krnIPIPortIntrDisable();
    __atomic_store_n(&hosted_dispatch_probe, 0, __ATOMIC_RELEASE);
    int stopped = armed && hosted_ipi->disarm_quantum();
    AROS_HOST_BARRIER
    SUPERVISOR_ENTER;
    BOOL removed = core_HostedQueueDispatchProbe(check->peer, FALSE);
    SUPERVISOR_LEAVE;
    krnIPIPortIntrRestore(flags);
    if (!removed)
        krnPanic(KernelBase, "Secondary dispatch probe did not release its peer");

    FLAG_SCHEDQUANTUM_CLEAR;
    FLAG_SCHEDSWITCH_CLEAR;
    *host_errno = saved_errno;
    BOOL resumed = stopped && GET_THIS_TASK == check->task && restored_errno == 37 &&
        xmm_restored == xmm_expected &&
        __atomic_load_n(&check->peer_ran, __ATOMIC_ACQUIRE);
    if (!resumed)
        nbug("[SMP] dispatch probe resume failed: timer=%u task=%u errno=%u xmm=%u peer=%u\n",
             stopped, GET_THIS_TASK == check->task, restored_errno == 37,
             xmm_restored == xmm_expected, __atomic_load_n(&check->peer_ran, __ATOMIC_RELAXED));
    return resumed;
}
#endif

static void hosted_bootstrap_entry(struct HostedExecCheck *check)
{
    struct KernelBase *KernelBase = getKernelBase();
    struct Task *task = check->task;
    IPTR sp;

    asm volatile("movq %%rsp,%0" : "=r"(sp));
    if (sp < (IPTR)task->tc_SPLower || sp >= (IPTR)task->tc_SPUpper ||
        KrnIsSuper() != (check->direct ? 0 : 1) || FindTask(NULL) != task ||
        !KrnCPUInMask(krnIPIPortThisCPU(), Exec_GetTaskCPUMask(task)))
        return;

    if (check->live)
    {
        struct Hook hook = { .h_Entry = (HOOKFUNC)hosted_ipi_check };
        ULONG boot_mask = 1;
        ULONG observed = (ULONG)-1;
        IPTR arg = (IPTR)&observed;
        if (krnIPICall(&hook, &boot_mask, 1, FALSE, 1, &arg) != 1 || observed != 0)
            return;
    }

#if defined(__AROSEXEC_SMP__)
    if (check->live)
    {
        struct Hook hook = { .h_Entry = (HOOKFUNC)hosted_check_running };
        BOOL seen = FALSE;
        IPTR args[] = { (IPTR)task, (IPTR)&seen };
        if (KrnGetCPUNumber() != 1 || KrnGetCPUCount() != 2 ||
            krnIPICallCPU(&hook, 0, FALSE, 2, args) != 1 || !seen)
            return;

        /* Verify the actual thread mask after allowing guest interrupts. */
        struct PlatformData *pd = KernelBase->kb_PlatformData;
        sigset_t active, required;
        SIGEMPTYSET(&active);
        SIGEMPTYSET(&required);
        KrnSti();
        if (pd->iface->KRN_SIGMASK(SIG_SETMASK, NULL, &active) != 0)
            return;
        required = active;
        SIGADDSET(&required, SIGALRM);
        SIGADDSET(&required, SIGVTALRM);
        SIGADDSET(&required, SIGIO);
        if (memcmp(&active, &required, sizeof(active)) != 0)
            return;
    }
#endif

    if (check->live && hosted_test_signal_return && !hosted_check_signal_return(task))
        return;
#if defined(__AROSEXEC_SMP__)
    if (check->live && hosted_test_signal_return &&
        HostIFace->Version >= HOSTINTERFACE_QUANTUM_VERSION)
    {
        if (!hosted_check_quantum())
            return;
        nbug("[SMP] CPU 1 thread timer expired its Exec quantum\n");
    }
#endif

    if (check->live)
    {
        spinlock_t lock;
        KrnSpinInit(&lock);
        if (KrnSpinLock(&lock, NULL, SPINLOCK_MODE_WRITE) != &lock)
            return;
        BOOL owns_lock = KrnSpinIsLocked(&lock) && lock.s_Owner == task;
        KrnSpinUnLock(&lock);
        if (!owns_lock || KrnSpinIsLocked(&lock))
            return;
    }

#if defined(__AROSEXEC_SMP__)
    if (check->peer)
    {
        check->switched = hosted_check_dispatch(check);
        if (!check->switched)
            return;
    }
#endif

    /* Keep the nesting probe from enabling host IRQs on this CPU. */
    if (check->direct)
        SUPERVISOR_ENTER;

    Disable();
    Forbid();
    SCHEDQUANTUM_SET(7);
    SCHEDELAPSED_SET(3);
    FLAG_SCHEDSWITCH_SET;
    FLAG_SCHEDQUANTUM_SET;
    check->observed = FindTask(NULL) == task &&
        GET_THIS_TASK == task &&
        IDNESTCOUNT_GET == 0 && TDNESTCOUNT_GET == 0 &&
        SCHEDQUANTUM_GET == 7 && SCHEDELAPSED_GET == 3 &&
        FLAG_SCHEDSWITCH_ISSET && FLAG_SCHEDQUANTUM_ISSET;

    SCHEDQUANTUM_SET(0);
    SCHEDELAPSED_SET(0);
    FLAG_SCHEDSWITCH_CLEAR;
    FLAG_SCHEDQUANTUM_CLEAR;
    Permit();
    Enable();
    if (check->direct)
        SUPERVISOR_LEAVE;
}

static void hosted_run_bootstrap(void *arg)
{
    struct HostedExecCheck *check = arg;

    if (GET_THIS_TASK || IDNESTCOUNT_GET != -1 || TDNESTCOUNT_GET != -1 ||
        FLAG_SCHEDSWITCH_ISSET || FLAG_SCHEDQUANTUM_ISSET)
        return;

    struct Task *task = check->task;
    struct ETask *et = GetETask(task);
    ULONG cpu = krnIPIPortThisCPU();
    struct KernelBase *KernelBase = getKernelBase();
    if (!et || !KrnCPUInMask(cpu, Exec_GetTaskCPUMask(task)) ||
        !et->et_RegFrame || !et->et_UniqueID ||
        et->et_TaskMsgPort.mp_SigTask != task || task->tc_State != TS_READY)
        return;

#if defined(__AROSEXEC_SMP__)
    ULONG flags = krnIPIPortIntrDisable();
    SUPERVISOR_ENTER;
    core_HostedBootstrapRunning(task, cpu, TRUE);
    __atomic_store_n(&hosted_online_cpus, cpu + 1, __ATOMIC_RELEASE);
    SUPERVISOR_LEAVE;
    krnIPIPortIntrRestore(flags);
#else
    task->tc_State = TS_RUN;
    HOSTED_EXEC_FIELD(ThisTask) = task;
#endif
    struct AROSCPUContext *ctx = et->et_RegFrame;
    krn_HostedEnterBootstrap(ctx->regs.rsp, ctx->regs.rip, ctx->regs.rdi);
#if defined(__AROSEXEC_SMP__)
    flags = krnIPIPortIntrDisable();
    SUPERVISOR_ENTER;
    __atomic_store_n(&hosted_online_cpus, 1, __ATOMIC_RELEASE);
    core_HostedBootstrapRunning(task, cpu, FALSE);
    SUPERVISOR_LEAVE;
    krnIPIPortIntrRestore(flags);
#else
    HOSTED_EXEC_FIELD(ThisTask) = NULL;
    task->tc_State = TS_READY;
#endif
    check->observed = check->observed && FindTask(NULL) == NULL &&
        IDNESTCOUNT_GET == -1 && TDNESTCOUNT_GET == -1;
}

AROS_UFH3(IPTR, hosted_check_exec_slots,
    AROS_UFHA(struct IPIHook *, call, A0),
    AROS_UFHA(APTR, object, A2),
    AROS_UFHA(APTR, message, A1))
{
    AROS_USERFUNC_INIT

    (void)object;
    (void)message;
    hosted_run_bootstrap((void *)call->ih_Args[0]);
    return 0;

    AROS_USERFUNC_EXIT
}

static struct Task *hosted_create_task_with_stack(struct KernelBase *KernelBase, ULONG cpu)
{
    struct Task *task = krn_CreateBootstrapTask(cpu, KernelBase, SysBase);
    if (!task)
        return NULL;

    struct MemList stackRequest = {
        .ml_NumEntries = 1,
        .ml_ME = {{ .me_Reqs = MEMF_PUBLIC | MEMF_CLEAR,
                    .me_Length = AROS_STACKSIZE }}
    };
    ULONG memFlags;
    struct MemList *stack = NewAllocEntry(&stackRequest, &memFlags);
    if (!stack)
    {
        krn_DisposeBootstrapTask(task, KernelBase, SysBase);
        return NULL;
    }

    AddTail(&task->tc_MemEntry, &stack->ml_Node);
    task->tc_SPLower = stack->ml_ME[0].me_Addr;
    task->tc_SPUpper = (UBYTE *)task->tc_SPLower + stack->ml_ME[0].me_Length;
    task->tc_SPReg = (APTR)((IPTR)task->tc_SPUpper & ~(IPTR)(AROS_STACKALIGN - 1));

    return task;
}

#if defined(__AROSEXEC_SMP__)
#define HOSTED_OWN_FLAGS HOSTED_EXEC_GET(SysFlags)
#else
#define HOSTED_OWN_FLAGS SysBase->SysFlags
#endif

static BOOL hosted_exec_slots_test(int (*run)(void (*)(void *), void *), BOOL live,
                                   ULONG capacity)
{
    struct KernelBase *KernelBase = getKernelBase();
    struct Task *task = hosted_create_task_with_stack(KernelBase, 1);
    if (!task)
        return FALSE;

    const ULONG words = krnCPUMaskWords(capacity);
    void *affinity = Exec_AllocTaskCPUMask(task, SysBase);
    if (!affinity)
    {
        krn_DisposeBootstrapTask(task, KernelBase, SysBase);
        return FALSE;
    }

    KrnClearCPUMask(affinity);
    struct HostedExecCheck check = {
        .task = task,
        .direct = run != NULL, .live = live
    };
    const struct TagItem tags[] = {
        { TASKTAG_ARG1, (IPTR)&check },
        { TAG_DONE, 0 }
    };
    if (!PrepareContext(task, hosted_bootstrap_entry, krn_HostedReturnBootstrap, tags, SysBase))
    {
        krn_DisposeBootstrapTask(task, KernelBase, SysBase);
        return FALSE;
    }

#if defined(__AROSEXEC_SMP__)
    if (live && hosted_test_signal_return &&
        HostIFace->Version >= HOSTINTERFACE_QUANTUM_VERSION)
    {
        check.peer = hosted_create_task_with_stack(KernelBase, 1);
        void *peer_mask = check.peer ? Exec_AllocTaskCPUMask(check.peer, SysBase) : NULL;
        if (!peer_mask || !PrepareContext(check.peer, hosted_peer_entry,
            krn_HostedReturnBootstrap, tags, SysBase))
        {
            if (check.peer)
                krn_DisposeBootstrapTask(check.peer, KernelBase, SysBase);
            krn_DisposeBootstrapTask(task, KernelBase, SysBase);
            return FALSE;
        }
        KrnClearCPUMask(peer_mask);
        KrnGetCPUMask(1, peer_mask);
        check.peer->tc_IDNestCnt = -1;
        check.overlap_probe = HostIFace->Version >= HOSTINTERFACE_OVERLAP_VERSION &&
            hosted_ipi->run_secondary_with_boot_work && hosted_ipi->eligible_cpus() > 1;
        if (check.overlap_probe)
        {
            check.boot_task = hosted_create_task_with_stack(KernelBase, 0);
            void *boot_mask = check.boot_task ? Exec_AllocTaskCPUMask(check.boot_task, SysBase) : NULL;
            if (!boot_mask || !PrepareContext(check.boot_task, hosted_boot_compute,
                krn_HostedReturnBootstrap, tags, SysBase))
            {
                if (check.boot_task)
                    krn_DisposeBootstrapTask(check.boot_task, KernelBase, SysBase);
                krn_DisposeBootstrapTask(check.peer, KernelBase, SysBase);
                krn_DisposeBootstrapTask(task, KernelBase, SysBase);
                return FALSE;
            }
            KrnClearCPUMask(boot_mask);
            KrnGetCPUMask(0, boot_mask);
        }
    }
#endif

    const struct HostedExecState boot = {
        .ThisTask = GET_THIS_TASK, .Quantum = SCHEDQUANTUM_GET,
        .Elapsed = SCHEDELAPSED_GET, .SysFlags = HOSTED_OWN_FLAGS,
        .IDNestCnt = IDNESTCOUNT_GET,
        .TDNestCnt = TDNESTCOUNT_GET
    };
    /* Ask CPU 1 to enter a CPU 0-only bootstrap as a negative control. */
    BOOL rejected = TRUE;
    if (run)
    {
        KrnGetCPUMask(0, affinity);
        rejected = run(hosted_run_bootstrap, &check) && !check.observed;
        AROS_HOST_BARRIER
        KrnClearCPUMask(affinity);
    }

    KrnGetCPUMask(1, affinity);
    BOOL boot_excluded = !KrnCPUInMask(0, affinity);
    BOOL selectors_ok = !KrnCPUInMask(0, NULL) &&
        KrnCPUInMask(1, (void *)TASKAFFINITY_ANY) &&
        !KrnCPUInMask(capacity, (void *)TASKAFFINITY_ANY) &&
        !KrnCPUInMask(0, (void *)TASKAFFINITY_ALL_BUT_SELF) &&
        KrnCPUInMask(1, (void *)TASKAFFINITY_ALL_BUT_SELF);
    /* Out-of-range writes must leave the selected CPUs intact. */
    KrnGetCPUMask(capacity, affinity);
    struct Hook hook = { .h_Entry = (HOOKFUNC)hosted_check_exec_slots };
    IPTR arg = (IPTR)&check;

    BOOL ran;
    if (run)
    {
#if defined(__AROSEXEC_SMP__)
        if (check.overlap_probe)
            ran = hosted_ipi->run_secondary_with_boot_work(hosted_run_bootstrap, hosted_boot_work, &check);
        else
#endif
            ran = run(hosted_run_bootstrap, &check);
        AROS_HOST_BARRIER
    }
    else
        ran = krnIPICall(&hook, affinity, words, FALSE, 1, &arg) == 1;

    BOOL verified = rejected && selectors_ok && boot_excluded && ran && check.observed && boot.ThisTask == GET_THIS_TASK &&
        boot.IDNestCnt == IDNESTCOUNT_GET && boot.TDNestCnt == TDNESTCOUNT_GET &&
        boot.Quantum == SCHEDQUANTUM_GET && boot.Elapsed == SCHEDELAPSED_GET &&
        boot.SysFlags == HOSTED_OWN_FLAGS;
#if defined(__AROSEXEC_SMP__)
    if (!core_HostedCheckBootstrapRunning(task, FALSE))
        return FALSE;
    verified = verified && KrnGetCPUCount() == 1 && KrnGetCPUNumber() == 0;
    if (check.boot_task)
    {
        if (!core_HostedCheckBootstrapRunning(check.boot_task, FALSE))
            return FALSE;
        krn_DisposeBootstrapTask(check.boot_task, KernelBase, SysBase);
    }
    if (check.peer)
    {
        if (!core_HostedCheckBootstrapRunning(check.peer, FALSE))
            return FALSE;
        krn_DisposeBootstrapTask(check.peer, KernelBase, SysBase);
        if (check.overlap_probe && !__atomic_load_n(&check.peer_overlap, __ATOMIC_ACQUIRE))
            nbug("[SMP] no overlap observed: ready=%u boot progress=%u peer=%u\n",
                 check.secondary_ready, check.boot_progress, check.peer_ran);
        verified = verified && check.switched &&
            (!check.overlap_probe || __atomic_load_n(&check.peer_overlap, __ATOMIC_ACQUIRE));
        if (verified)
        {
            nbug("[SMP] CPU 1 preempted both bootstrap tasks and resumed the first context\n");
            if (check.overlap_probe)
                nbug("[SMP] CPU 0 and CPU 1 bootstrap tasks overlapped on distinct Linux CPUs\n");
        }
    }
    if (verified && live)
    {
        nbug("[SMP] CPU 0 observed the CPU 1 bootstrap on TaskRunning and verified its removal\n");
        nbug("[SMP] kernel CPU queries tracked secondary admission and withdrawal\n");
        nbug("[SMP] enabling guest interrupts kept host device signals blocked on CPU 1\n");
    }
#endif
    krn_DisposeBootstrapTask(task, KernelBase, SysBase);
    if (verified)
    {
        nbug("[H3] secondary bootstrap used its ETask-owned CPU mask\n");
        nbug("[H3] kernel CPU-mask API passed bootstrap and selector checks\n");
        nbug("[H3] bootstrap affinity selected guest CPU 1 and excluded CPU 0\n");
        if (run)
            nbug("[H3] secondary entered its Exec bootstrap outside the IPI handler\n");
        if (live)
        {
            nbug("[H3] secondary called CPU 0 from its Exec bootstrap stack\n");
            nbug("[H3] secondary bootstrap owned its write spinlock\n");
        }
        nbug("[H3] secondary bootstrap ran on its Exec stack; boot CPU state preserved\n");
    }
    return verified;
}

static BOOL hosted_ipi_test(BOOL retain_endpoint, BOOL online)
{
    struct Hook hook = { .h_Entry = (HOOKFUNC)hosted_ipi_roundtrip };
    ULONG mask = 2;
    ULONG observed[2] = { (ULONG)-1, (ULONG)-1 };
    IPTR arg = (IPTR)observed;

    ULONG capacity = 2;
    if (HostIFace->Version >= HOSTINTERFACE_TOPOLOGY_VERSION && hosted_ipi->eligible_cpus)
    {
        ULONG eligible = hosted_ipi->eligible_cpus();
        AROS_HOST_BARRIER
        /* H2 also runs with a single eligible host CPU as a control. */
        if (!online && eligible > capacity)
            capacity = eligible;
    }
    if (!krnIPICallInit(capacity))
        return FALSE;
    __atomic_store_n(&hosted_affinity_capacity, capacity, __ATOMIC_RELEASE);
    nbug("[H2] shared IPI queue capacity=%u\n", capacity);
    __atomic_store_n(&hosted_boot_polling, 1, __ATOMIC_RELEASE);
    ULONG sent = krnIPICall(&hook, &mask, 1, FALSE, 1, &arg);
    BOOL locks_ok = sent == 1 && hosted_spin_test();
    BOOL cancellation_ok = locks_ok && hosted_cancel_test();
    BOOL resched_ok = !__atomic_load_n(&hosted_exec_slots, __ATOMIC_ACQUIRE) ||
        (cancellation_ok && hosted_resched_test());
    BOOL direct = HostIFace->Version >= HOSTINTERFACE_HANDOFF_VERSION &&
        hosted_ipi->finish_secondary;
    BOOL live = HostIFace->Version >= HOSTINTERFACE_LIVE_HANDOFF_VERSION &&
        hosted_ipi->run_secondary;
    BOOL slots_ok = !hosted_exec_slots || direct || hosted_exec_slots_test(NULL, FALSE, capacity);
    BOOL first_roundtrip = sent == 1 && observed[0] == 1 && observed[1] == 0;
    BOOL retained = TRUE;
    if (live && first_roundtrip && locks_ok)
    {
        retained = hosted_exec_slots_test(hosted_ipi->run_secondary, TRUE, capacity);
        if (retained)
        {
            observed[0] = observed[1] = (ULONG)-1;
            retained = krnIPICall(&hook, &mask, 1, FALSE, 1, &arg) == 1 &&
                observed[0] == 1 && observed[1] == 0;
            if (retained)
                nbug("[H3] bootstrap handoff preserved the bidirectional IPI endpoint\n");
        }
    }
    ULONG parked_mask = 4;
    BOOL offline_ok = capacity <= 2 ||
        krnIPICall(&hook, &parked_mask, 1, FALSE, 1, &arg) == 0;
    __atomic_store_n(&hosted_boot_polling, 0, __ATOMIC_RELEASE);
    if (!first_roundtrip || !locks_ok || !cancellation_ok || !resched_ok || !slots_ok || !offline_ok || !retained)
        return FALSE;
    nbug("[H2] shared IPI queue: synchronous round trip cpu=0 -> cpu=1 -> cpu=0\n");
    if (hosted_cpu_local)
        nbug("[H3] kernel supervisor depth verified on both CPUs\n");

    if (retain_endpoint)
        return TRUE;

    hosted_ipi->close();
    if (krnIPICall(&hook, &mask, 1, FALSE, 1, &arg) != 0)
        return FALSE;
    nbug("[H2] shared IPI queue: synchronous call rejected after close\n");
    return live || !direct || hosted_exec_slots_test(hosted_ipi->finish_secondary, FALSE, capacity);
}
#endif

#if defined(AROS_LINUX_HOSTED_IPI) && defined(__AROSEXEC_SMP__)
static void hosted_online_idle(void *unused)
{
    (void)unused;
    __atomic_store_n(&hosted_online_cpus, 2, __ATOMIC_RELEASE);
    for (;;)
    {
        int waiting = hosted_ipi->wait_online();
        AROS_HOST_BARRIER
        if (!waiting)
            break;
    }
}

static void hosted_secondary_online(void *arg)
{
    struct Task *task = arg;
    struct KernelBase *KernelBase = getKernelBase();
    ULONG flags = krnIPIPortIntrDisable();
    SUPERVISOR_ENTER;
    core_HostedBootstrapRunning(task, 1, TRUE);
    SCHEDQUANTUM_SET(SCHEDQUANTUM_VALUE);
    SCHEDELAPSED_SET(SCHEDQUANTUM_GET);
    SUPERVISOR_LEAVE;
    krnIPIPortIntrRestore(flags);

    struct AROSCPUContext *ctx = GetETask(task)->et_RegFrame;
    krn_HostedEnterBootstrap(ctx->regs.rsp, ctx->regs.rip, ctx->regs.rdi);

    flags = krnIPIPortIntrDisable();
    SUPERVISOR_ENTER;
    core_HostedCancelDispatchQuantum();
    __atomic_store_n(&hosted_online_cpus, 1, __ATOMIC_RELEASE);
    core_HostedBootstrapRunning(task, 1, FALSE);
    SUPERVISOR_LEAVE;
    krnIPIPortIntrRestore(flags);
    nbug("[SMP] secondary left the scheduler before shutdown\n");
}

enum HostedOnlineStart { ONLINE_STARTED, ONLINE_UNAVAILABLE, ONLINE_LOST };

/*
 * Bring CPU 1 into the scheduler. ONLINE_UNAVAILABLE means nothing of the
 * attempt is left: the boot continues with one CPU, as the roadmap asks.
 * ONLINE_LOST means the secondary took the task and could not be confirmed
 * to have given it back, so the boot cannot continue safely.
 */
static enum HostedOnlineStart hosted_start_online_secondary(struct KernelBase *KernelBase)
{
    struct Task *task = hosted_create_task_with_stack(KernelBase, 1);
    const struct TagItem tags[] = {{ TAG_DONE, 0 }};
    void *mask = task ? Exec_AllocTaskCPUMask(task, SysBase) : NULL;
    if (mask && PrepareContext(task, hosted_online_idle, krn_HostedReturnBootstrap, tags, SysBase))
    {
        KrnClearCPUMask(mask);
        KrnGetCPUMask(1, mask);
        task->tc_Node.ln_Pri = -128;
        task->tc_IDNestCnt = -1;
        if (hosted_ipi->start_online(hosted_secondary_online, task))
        {
            AROS_HOST_BARRIER
            for (ULONG spin = 0; spin < 50000000; spin++)
            {
                if (KrnGetCPUCount() == 2)
                    return ONLINE_STARTED;
                asm volatile("pause" ::: "memory");
            }
            /* Ask the secondary to leave; it gives the task back on return. */
            if (HostIFace->Version < HOSTINTERFACE_ONLINE_STOP_VERSION ||
                !hosted_ipi->stop_online || !hosted_ipi->stop_online())
                return ONLINE_LOST;
            AROS_HOST_BARRIER
            if (KrnGetCPUCount() != 1)
                return ONLINE_LOST;
        }
    }
    if (task)
        krn_DisposeBootstrapTask(task, KernelBase, SysBase);
    return ONLINE_UNAVAILABLE;
}

extern BOOL Exec_HostedPrepareAffinity(struct ExecBase *SysBase);
#endif

int core_Start(void *libc)
{
    struct KernelBase *KernelBase = getKernelBase();
    struct PlatformData *pd = KernelBase->kb_PlatformData;
    APTR HostLibBase;
    struct sigaction sa = {};
#ifdef AROS_LINUX_HOSTED_IPI
    BOOL retain_endpoint = FALSE;
    BOOL online = FALSE;
#endif
    const struct SignalTranslation *s;
    sigset_t tmp_mask;
    ULONG r;

    /* We have hostlib.resource. Obtain the complete set of needed functions. */
    HostLibBase = OpenResource("hostlib.resource");
    if (!HostLibBase)
    {
        krnPanic(KernelBase, "Failed to open hostlib.resource");
        return FALSE;
    }

    pd->iface = (struct KernelInterface *)HostLib_GetInterface(libc, kernel_functions, &r);
    if (!pd->iface)
    {
        krnPanic(KernelBase, "Failed to allocate host-side libc interface");
        return FALSE;
    }

    if (r)
    {
        krnPanic(KernelBase, "Failed to resove %u functions from host libc", r);
        return FALSE;
    }

    /* Cache errno pointer, for context switching */
    pd->errnoPtr = pd->iface->__error();
    AROS_HOST_BARRIER

#ifdef HOST_OS_darwin
    /* core_Start runs on AROS's host thread; remember it so core_IRQ can
     * detect and forward ticks delivered to any other host thread. */
    pd->aros_host_thread = pd->iface->pthread_self();
    AROS_HOST_BARRIER
#endif

#if DEBUG
    /* Pass unhandled exceptions to the debugger, if present */
    SIGEMPTYSET(&pd->sig_int_mask);
#else
    /* We only want signal that we can handle at the moment */
    SIGFILLSET(&pd->sig_int_mask);
#endif
    SIGEMPTYSET(&sa.sa_mask);
    sa.sa_flags = SA_RESTART;
#ifdef AROS_LINUX_HOSTED_IPI
    int prepared = 0;
#if defined(__AROSEXEC_SMP__)
    /* The interrupted task's stack must be reusable as soon as it is queued. */
    if (HostIFace->Version < HOSTINTERFACE_SCHED_STACK_VERSION ||
        !HostIFace->h2 || !HostIFace->h2->install_boot_stack)
    {
        nbug("[SMP] bootstrap does not provide a scheduler signal stack\n");
        return FALSE;
    }
    prepared = HostIFace->h2->install_boot_stack();
#else
    if (HostIFace->Version >= HOSTINTERFACE_STACK_VERSION && HostIFace->h2)
        prepared = HostIFace->h2->prepare_boot_stack();
#endif
    AROS_HOST_BARRIER
    if (prepared < 0)
        return FALSE;
    if (prepared > 0)
    {
        sa.sa_flags |= SA_ONSTACK;
        __atomic_store_n(&hosted_check_stack, 1, __ATOMIC_RELAXED);
    }
#endif

    /*
     * These ones we consider as processor traps.
     * They are not be blocked by KrnCli()
     */
    SETHANDLER(sa, core_TrapHandler);
    for (s = sigs; s->sig != -1; s++)
    {
        pd->iface->sigaction(s->sig, &sa, NULL);
        AROS_HOST_BARRIER
        SIGDELSET(&pd->sig_int_mask, s->sig);
    }

    /* SIGUSRs are software interrupts, we also never block them */
    SIGDELSET(&pd->sig_int_mask, SIGUSR1);
    SIGDELSET(&pd->sig_int_mask, SIGUSR2);
    /* We want to be able to interrupt AROS using Ctrl-C in its console,
       so exclude SIGINT too. */
    SIGDELSET(&pd->sig_int_mask, SIGINT);

    /*
     * Any interrupt including software one must disable
     * all interrupts. Otherwise one interrupt may happen
     * between interrupt handler entry and supervisor count
     * increment. This can cause bad things in cpu_Dispatch()
     */
    sa.sa_mask = pd->sig_int_mask;

    /* Install interrupt handlers */
    SETHANDLER(sa, core_IRQ);
#if DEBUG
    /* Use VTALRM instead of ALRM during debugging, so
     * that stepping though code won't have to deal
     * with constant SIGALRM processing.
     *
     * NOTE: This will cause the AROS clock to march slower
     *       than the host clock in debug builds!
     */
    pd->iface->sigaction(SIGVTALRM, &sa, NULL);
    AROS_HOST_BARRIER
#else
    pd->iface->sigaction(SIGALRM, &sa, NULL);
    AROS_HOST_BARRIER
#endif
    pd->iface->sigaction(SIGIO  , &sa, NULL);
    AROS_HOST_BARRIER

    /* Software IRQs do not need to block themselves. Anyway we know when we send them. */
    sa.sa_flags |= SA_NODEFER;

    pd->iface->sigaction(SIGUSR2, &sa, NULL);
    AROS_HOST_BARRIER

    SETHANDLER(sa, core_SysCall);
    pd->iface->sigaction(SIGUSR1, &sa, NULL);
    AROS_HOST_BARRIER

    /* We need to start up with disabled interrupts */
    pd->iface->KRN_SIGMASK(SIG_BLOCK, &pd->sig_int_mask, NULL);
    AROS_HOST_BARRIER

    /*
     * Explicitly make sure that SIGUSR1 and SIGUSR2 are enabled.
     * This effectively kicks DalvikVM's ass on Android and takes SIGUSR1 away
     * from its "signal catcher". On other platforms this at least should not harm.
     * I also added SIGUSR2, just in case.
     */
    SIGEMPTYSET(&tmp_mask);
    SIGADDSET(&tmp_mask, SIGUSR1);
    SIGADDSET(&tmp_mask, SIGUSR2);
    pd->iface->KRN_SIGMASK(SIG_UNBLOCK, &tmp_mask, NULL);
    AROS_HOST_BARRIER

#if defined(HOST_OS_linux) && defined(__x86_64__)
    if (!LinuxProbeFPState(pd->iface))
    {
        krnPanic(KernelBase, "Unsupported Linux x86_64 signal FP state");
        return FALSE;
    }
#ifdef AROS_LINUX_HOSTED_IPI
    if (HostIFace->Version >= HOSTINTERFACE_H2_VERSION && HostIFace->h2)
    {
        hosted_ipi = HostIFace->h2;
        BOOL context_return = HostIFace->Version >= HOSTINTERFACE_IPI_RETURN_VERSION &&
            hosted_ipi->start_with_return;
        int h2 = context_return ?
            hosted_ipi->start_with_return(hosted_ipi_drain, hosted_ipi_signal_return) :
            hosted_ipi->start(hosted_ipi_drain);
        AROS_HOST_BARRIER
        hosted_test_signal_return = context_return && h2 >= 2;
        retain_endpoint = h2 >= 3;
        online = h2 == 4;
#if !defined(__AROSEXEC_SMP__)
        if (retain_endpoint)
        {
            hosted_ipi->close();
            return FALSE;
        }
#endif
        if (h2 != 0)
        {
#if defined(__AROSEXEC_SMP__)
            if (!context_return || !hosted_ipi->run_secondary)
            {
                hosted_ipi->close();
                nbug("[SMP] bootstrap does not provide the live secondary diagnostic\n");
                return FALSE;
            }
#endif
            if (h2 > 0 && HostIFace->Version >= HOSTINTERFACE_LOCAL_VERSION &&
                hosted_ipi->supervisor && hosted_ipi->on_exit)
            {
                hosted_ipi->on_exit(hosted_stop_local_cpu);
                AROS_HOST_BARRIER
                *core_LocalSupervisor() = UKB(KernelBase)->SupervisorCount;
                __atomic_store_n(&hosted_cpu_local, 1, __ATOMIC_RELEASE);
#if defined(__AROSEXEC_SMP__)
                if (HostIFace->Version < HOSTINTERFACE_CPU_SLOT_VERSION)
                {
                    nbug("[SMP] bootstrap does not provide the CPU slots\n");
                    return FALSE;
                }
                ULONG flags = krnIPIPortIntrDisable();
                hosted_enter_exec_slot();
                __atomic_store_n(&hosted_exec_slots, 1, __ATOMIC_RELEASE);
                krnIPIPortIntrRestore(flags);
#else
                if (HostIFace->Version >= HOSTINTERFACE_EXEC_STATE_VERSION &&
                    hosted_ipi->exec_state)
                    __atomic_store_n(&hosted_exec_slots, 1, __ATOMIC_RELEASE);
#endif
            }
            BOOL ipi_ok = h2 > 0 && hosted_ipi_test(retain_endpoint, online);
            if (!online)
                __atomic_store_n(&hosted_affinity_capacity, 0, __ATOMIC_RELEASE);
            if (!ipi_ok || (HostIFace->Version >= HOSTINTERFACE_CONTEXT_VERSION &&
                !cpu_SetupLocalAccounting()))
            {
                nbug("[H2] experimental IPI startup failed\n");
                return FALSE;
            }
#if !defined(__AROSEXEC_SMP__)
            return TRUE;
#endif
        }
        else
            hosted_ipi = NULL;
    }
#endif
    if (HostIFace->Version >= HOSTINTERFACE_H1_VERSION && HostIFace->h1_start)
    {
        int started = HostIFace->h1_start();
        AROS_HOST_BARRIER
        if (!started)
        {
            nbug("[H1] experimental startup failed\n");
            return FALSE;
        }
    }
#endif
#if defined(AROS_LINUX_HOSTED_IPI) && defined(__AROSEXEC_SMP__)
    if (!online)
        __atomic_store_n(&hosted_affinity_capacity, 1, __ATOMIC_RELEASE);
    if (!Exec_HostedPrepareAffinity(SysBase))
    {
        nbug("[SMP] could not initialize boot CPU affinity\n");
        return FALSE;
    }
    if (retain_endpoint)
        __atomic_store_n(&hosted_runtime_ipi, 1, __ATOMIC_RELEASE);
    if (online)
    {
        enum HostedOnlineStart start = ONLINE_UNAVAILABLE;

        if (HostIFace->Version >= HOSTINTERFACE_ONLINE_VERSION &&
            hosted_ipi->start_online && hosted_ipi->wait_online)
            start = hosted_start_online_secondary(KernelBase);
        if (start == ONLINE_LOST)
        {
            nbug("[SMP] secondary CPU kept its bootstrap task; cannot continue\n");
            return FALSE;
        }
        if (start == ONLINE_UNAVAILABLE)
        {
            /* Continue as the one-CPU SMP build: no CPU 1 to schedule or signal. */
            __atomic_store_n(&hosted_runtime_ipi, 0, __ATOMIC_RELEASE);
            __atomic_store_n(&hosted_affinity_capacity, 1, __ATOMIC_RELEASE);
            online = FALSE;
            nbug("[SMP] secondary CPU unavailable; continuing with one online CPU\n");
        }
    }
    if (online)
        nbug("[SMP] Exec scheduler active on two online CPUs\n");
    else
        nbug("[SMP] Exec scheduler affinity active on one online CPU\n");
#endif
    return TRUE;
}

/*
 * All syscalls are mapped to single SIGUSR1. We look at task's tc_State
 * to determine the needed action.
 * This is not inlined because actual SIGUSR1 number is host-specific, it can
 * differ between different UNIX variants, and even between different ports of the same
 * OS (e. g. Linux). We need host OS includes in order to get the proper definition, and
 * we include them only in arch-specific code.
 */
void unix_SysCall(unsigned char n, struct KernelBase *KernelBase)
{
    DSC(bug("[KRN] SysCall %d\n", n));

    KernelBase->kb_PlatformData->iface->raise(SIGUSR1);
    AROS_HOST_BARRIER
}
