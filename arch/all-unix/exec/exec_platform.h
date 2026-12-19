#ifndef __EXEC_PLATFORM_H
#define __EXEC_PLATFORM_H

#if defined(_WANT_UCONTEXT) && defined(_HAVE_CONFIG_H)
#include <aros/host-conf.h>
#endif

#define SCHEDQUANTUM_VALUE      4

#ifdef HOST_OS_android
/* Android is not a true Linux ;-) */
#undef HOST_OS_linux

#else

#ifndef _XOPEN_SOURCE
/* On Darwin this definition is required by ucontext.h (which is marked as deprecated) 
 * At least on Debian 8, _XOPEN_SOURCE is already defined in /usr/include/features.h 
 */
#define _XOPEN_SOURCE
#endif

#if defined(HAVE_UCONTEXT_H)
#define _HAVE_UCONTEXT
#include <ucontext.h>
#else
#if defined(HAVE_SYS_UCONTEXT_H)
#define _HAVE_UCONTEXT
#include <sys/ucontext.h>
#endif
#endif
#endif

#if defined(_WANT_UCONTEXT) && !defined(_HAVE_UCONTEXT)
#warning "missing support for ucontext_t on this platform"
#endif

#ifdef HOST_OS_linux
#define LIBC_NAME "libc.so.6"
#endif

#ifdef HOST_OS_darwin
#define LIBC_NAME "libSystem.dylib"
#endif

#ifndef LIBC_NAME
#define LIBC_NAME "libc.so"
#endif

struct LibCInterface
{
    void (*exit)(int status);
#ifdef HAVE_SWAPCONTEXT
    int  (*getcontext)(ucontext_t *ucp);
    void (*makecontext)(ucontext_t *ucp, void *func(), int argc, ...);
    int  (*swapcontext)(ucontext_t *oucp, ucontext_t *ucp);
#endif
};

struct Exec_PlatformData
{
    APTR HostLibBase;
    struct LibCInterface *SysIFace;
};

#ifndef __AROS_KERNEL__
#define HostLibBase PD(SysBase).HostLibBase
#endif

#ifdef AROS_LINUX_HOSTED_IPI
#include <hosted_exec_state.h>
extern unsigned int hosted_exec_slots;
struct HostedExecState *core_SecondaryExecState(void);

#if defined(__AROSEXEC_SMP__)
extern struct HostedExecState hosted_boot_exec;
#define HOSTED_EXEC_BOOT_ThisTask hosted_boot_exec.ThisTask
#define HOSTED_EXEC_BOOT_IDNestCnt hosted_boot_exec.IDNestCnt
#define HOSTED_EXEC_BOOT_TDNestCnt hosted_boot_exec.TDNestCnt
#define HOSTED_EXEC_BOOT_Quantum hosted_boot_exec.Quantum
#define HOSTED_EXEC_BOOT_Elapsed hosted_boot_exec.Elapsed
#define HOSTED_EXEC_BOOT_SysFlags SysBase->SysFlags
#define HOSTED_EXEC_BOOT(field) HOSTED_EXEC_BOOT_ ## field
#else
#define HOSTED_EXEC_BOOT(field) SysBase->field
#endif

/* In the UP build CPU 0 uses the legacy fields. Secondaries have private slots while
 * migration is disabled. A migratable path must use single GS accesses. */
#define HOSTED_EXEC_FIELD(field) (*({ \
    struct HostedExecState *state = __atomic_load_n(&hosted_exec_slots, __ATOMIC_ACQUIRE) ? \
        core_SecondaryExecState() : NULL; \
    state ? &state->field : &HOSTED_EXEC_BOOT(field); \
}))
#else
#define HOSTED_EXEC_FIELD(field) (SysBase->field)
#endif

#ifdef AROS_NO_ATOMIC_OPERATIONS
#define IDNESTCOUNT_INC                 HOSTED_EXEC_FIELD(IDNestCnt)++
#define IDNESTCOUNT_DEC                 HOSTED_EXEC_FIELD(IDNestCnt)--
#define TDNESTCOUNT_INC                 HOSTED_EXEC_FIELD(TDNestCnt)++
#define TDNESTCOUNT_DEC                 HOSTED_EXEC_FIELD(TDNestCnt)--
#define FLAG_SCHEDQUANTUM_CLEAR         HOSTED_EXEC_FIELD(SysFlags) &= ~SFF_QuantumOver
#define FLAG_SCHEDQUANTUM_SET           HOSTED_EXEC_FIELD(SysFlags) |= SFF_QuantumOver
#define FLAG_SCHEDSWITCH_CLEAR          HOSTED_EXEC_FIELD(SysFlags) &= ~SFF_AttnSwitch
#define FLAG_SCHEDSWITCH_SET            HOSTED_EXEC_FIELD(SysFlags) |= SFF_AttnSwitch
#define FLAG_SCHEDDISPATCH_CLEAR        SysBase->AttnResched &= ~ARF_AttnDispatch
#define FLAG_SCHEDDISPATCH_SET          SysBase->AttnResched |= ARF_AttnDispatch
#else
#define IDNESTCOUNT_INC                 AROS_ATOMIC_INC(HOSTED_EXEC_FIELD(IDNestCnt))
#define IDNESTCOUNT_DEC                 AROS_ATOMIC_DEC(HOSTED_EXEC_FIELD(IDNestCnt))
#define TDNESTCOUNT_INC                 AROS_ATOMIC_INC(HOSTED_EXEC_FIELD(TDNestCnt))
#define TDNESTCOUNT_DEC                 AROS_ATOMIC_DEC(HOSTED_EXEC_FIELD(TDNestCnt))
#define FLAG_SCHEDQUANTUM_CLEAR         AROS_ATOMIC_AND(HOSTED_EXEC_FIELD(SysFlags), ~SFF_QuantumOver)
#define FLAG_SCHEDQUANTUM_SET           AROS_ATOMIC_OR(HOSTED_EXEC_FIELD(SysFlags), SFF_QuantumOver)
#define FLAG_SCHEDSWITCH_CLEAR          AROS_ATOMIC_AND(HOSTED_EXEC_FIELD(SysFlags), ~SFF_AttnSwitch)
#define FLAG_SCHEDSWITCH_SET            AROS_ATOMIC_OR(HOSTED_EXEC_FIELD(SysFlags), SFF_AttnSwitch)
#define FLAG_SCHEDDISPATCH_CLEAR        AROS_ATOMIC_AND(SysBase->AttnResched, ~ARF_AttnDispatch)
#define FLAG_SCHEDDISPATCH_SET          AROS_ATOMIC_OR(SysBase->AttnResched, ARF_AttnDispatch)
#endif
#define SCHEDQUANTUM_SET(val)           (HOSTED_EXEC_FIELD(Quantum)=(val))
#define SCHEDQUANTUM_GET                (HOSTED_EXEC_FIELD(Quantum))
#define SCHEDELAPSED_SET(val)           (HOSTED_EXEC_FIELD(Elapsed)=(val))
#define SCHEDELAPSED_GET                (HOSTED_EXEC_FIELD(Elapsed))
#define IDNESTCOUNT_GET                 (HOSTED_EXEC_FIELD(IDNestCnt))
#define IDNESTCOUNT_SET(val)            (HOSTED_EXEC_FIELD(IDNestCnt)=(val))
#define TDNESTCOUNT_GET                 (HOSTED_EXEC_FIELD(TDNestCnt))
#define TDNESTCOUNT_SET(val)            (HOSTED_EXEC_FIELD(TDNestCnt)=(val))
#define FLAG_SCHEDQUANTUM_ISSET         (HOSTED_EXEC_FIELD(SysFlags) & SFF_QuantumOver)
#define FLAG_SCHEDSWITCH_ISSET          (HOSTED_EXEC_FIELD(SysFlags) & SFF_AttnSwitch)
#define FLAG_SCHEDDISPATCH_ISSET        (SysBase->AttnResched & ARF_AttnDispatch)

#define GET_THIS_TASK                   (HOSTED_EXEC_FIELD(ThisTask))
#if defined(__AROSEXEC_SMP__)
#include <aros/types/spinlock_s.h>

struct Hook;
#define TS_UNSPIN 0x10
#define EXEC_REMTASK_NEEDSSWITCH
void Exec_HostedRescheduleTask(struct Task *, ULONG, struct ExecBase *);
#define krnSysCallReschedTask(task, state) Exec_HostedRescheduleTask((task), (state), SysBase)

extern void Kernel_49_KrnSpinInit(spinlock_t *, void *);
extern spinlock_t *Kernel_52_KrnSpinLock(spinlock_t *, struct Hook *, ULONG, void *);
extern void Kernel_53_KrnSpinUnLock(spinlock_t *, void *);

#define EXEC_SPINLOCK_INIT(lock) Kernel_49_KrnSpinInit((lock), NULL)
#define EXEC_SPINLOCK_LOCK(lock, hook, mode) Kernel_52_KrnSpinLock((lock), (hook), (mode), NULL)
#define EXEC_SPINLOCK_UNLOCK(lock) Kernel_53_KrnSpinUnLock((lock), NULL)
#define EXEC_MEMORY_BARRIER() asm volatile("" ::: "memory")

/* Private SysFlags bits for the shared scheduler. */
#define HOSTED_SCHED_PARK (1U << 12)
#define HOSTED_SCHED_EVICT (1U << 11)
#define FLAG_SCHEDPARK_SET AROS_ATOMIC_OR(HOSTED_EXEC_FIELD(SysFlags), HOSTED_SCHED_PARK)
#define FLAG_SCHEDPARK_CLEAR AROS_ATOMIC_AND(HOSTED_EXEC_FIELD(SysFlags), ~HOSTED_SCHED_PARK)
#define FLAG_SCHEDPARK_ISSET (HOSTED_EXEC_FIELD(SysFlags) & HOSTED_SCHED_PARK)
#define FLAG_SCHEDEVICT_SET AROS_ATOMIC_OR(HOSTED_EXEC_FIELD(SysFlags), HOSTED_SCHED_EVICT)
#define FLAG_SCHEDEVICT_CLEAR AROS_ATOMIC_AND(HOSTED_EXEC_FIELD(SysFlags), ~HOSTED_SCHED_EVICT)
#define FLAG_SCHEDEVICT_ISSET (HOSTED_EXEC_FIELD(SysFlags) & HOSTED_SCHED_EVICT)

#define SET_THIS_TASK_LOCKED(task) do { \
    struct Task *nextTask = (task); \
    HOSTED_EXEC_FIELD(ThisTask) = nextTask; \
    if (nextTask) \
        AddHead(&PrivExecBase(SysBase)->TaskRunning, &nextTask->tc_Node); \
} while (0)

#define SET_THIS_TASK(task) do { \
    EXEC_SPINLOCK_LOCK(&PrivExecBase(SysBase)->TaskRunningSpinLock, NULL, SPINLOCK_MODE_WRITE); \
    SET_THIS_TASK_LOCKED(task); \
    EXEC_SPINLOCK_UNLOCK(&PrivExecBase(SysBase)->TaskRunningSpinLock); \
} while (0)
#else
#define SET_THIS_TASK(x)                (HOSTED_EXEC_FIELD(ThisTask)=(x))

#endif

#endif /* __EXEC_PLATFORM_H */
