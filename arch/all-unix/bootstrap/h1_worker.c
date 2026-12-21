/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
*/

#if defined(__linux__) && defined(__x86_64__) && !defined(__ANDROID__)

#include <asm/prctl.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <sched.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <threads.h>
#include <time.h>
#include <unistd.h>

#include "hostinterface.h"
#include "host_cpu_affinity.h"
#include "hosted_exec_state.h"

#define H2_CLOSED (UINT_MAX ^ (UINT_MAX >> 1))
#define H2_MASK_DEPTH 8
#define BOOT_SIGNAL_STACK_SIZE (256U * 1024U)

struct H1CPU
{
    struct H1CPU *self;
    unsigned int number;
    unsigned int supervisor_depth;
    int *host_errno;
    stack_t alternate;
    struct HostedExecState exec;
    int quantum_timer;
    volatile sig_atomic_t quantum_cookie;
    _Atomic(void (*)(void)) quantum_expire;
};

/* The SMP kernel reaches these through GS */
_Static_assert(offsetof(struct H1CPU, supervisor_depth) == HOSTED_CPU_SUPERVISOR,
               "supervisor_depth is not where the kernel looks for it");
_Static_assert(offsetof(struct H1CPU, exec) == HOSTED_CPU_EXEC,
               "exec is not where the kernel looks for it");

struct H1Ready
{
    char state;
    unsigned int cpu;
    unsigned int supervisor_depth;
    pid_t tid;
};

struct H1Worker
{
    thrd_t thread;
    int (*join)(thrd_t, int *);
    int (*mask)(int, const sigset_t *, sigset_t *);
    int readiness[2];
    int stop[2];
    int *boot_errno;
    unsigned int host_cpu;
    int inject_failure;
    int started;
    pid_t tid;
};

static struct H1Worker worker;
static void (*ipi_drain)(void);
static void (*ipi_return)(void *);
static void (*secondary_entry)(void *);
static void *secondary_arg;
/*
 * SECONDARY_RUN is a request the worker has not taken yet; it moves it to
 * SECONDARY_TAKEN before acting on it, so the boot thread can withdraw a
 * request that was never taken (h2_stop_online()) without racing it.
 */
enum SecondaryRequest { SECONDARY_IDLE, SECONDARY_RUN, SECONDARY_TAKEN, SECONDARY_FINISH };
static atomic_uint secondary_request;
/* Set by the worker once it no longer waits for requests. */
static atomic_uint worker_leaving;
/* The worker was left held in the host after a withdrawn online start. */
static int worker_abandoned;
/*
 * Set once a withdrawn start has been given up: the boot goes on with one
 * CPU and the worker is no longer a CPU of the kernel. It must not run
 * kernel code again, not even to drain IPIs on its way out.
 */
static atomic_uint worker_released;
static atomic_uint secondary_stop;
static int secondary_online_started;
static struct HostCpuAffinity online_boot_affinity;
static atomic_uint senders = H2_CLOSED;
static struct H1CPU boot_cpu;
static unsigned long boot_gs;
static int boot_gs_active;
static void (*deactivate_boot_cpu)(void);
static int ipi_signal;
static pid_t ipi_process, boot_tid;
static struct sigaction previous_ipi_action;
static _Thread_local volatile sig_atomic_t ipi_participant;
static atomic_uint ipi_signal_served;
static _Thread_local unsigned int mask_depth;
static _Thread_local sigset_t masks[H2_MASK_DEPTH];
struct GuardedSignalStack
{
    stack_t stack;
    void *mapping;
    size_t length;
};

static struct GuardedSignalStack boot_stack;
static stack_t previous_signal_stack;

static int map_signal_stack(struct GuardedSignalStack *stack)
{
    long page = sysconf(_SC_PAGESIZE);
    if (page <= 0 || BOOT_SIGNAL_STACK_SIZE % (size_t)page != 0)
        return 0;

    stack->length = BOOT_SIGNAL_STACK_SIZE + 2 * (size_t)page;
    stack->mapping = mmap(NULL, stack->length, PROT_NONE,
                          MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (stack->mapping == MAP_FAILED)
        return 0;

    stack->stack.ss_sp = (char *)stack->mapping + page;
    stack->stack.ss_size = BOOT_SIGNAL_STACK_SIZE;
    if (mprotect(stack->stack.ss_sp, stack->stack.ss_size, PROT_READ | PROT_WRITE) != 0)
    {
        munmap(stack->mapping, stack->length);
        return 0;
    }
    return 1;
}

static void restore_boot_stack(void)
{
    sigset_t all;
    sigfillset(&all);
    if (sigprocmask(SIG_BLOCK, &all, NULL) != 0 ||
        sigaltstack(&previous_signal_stack, NULL) != 0 ||
        munmap(boot_stack.mapping, boot_stack.length) != 0)
        _Exit(EXIT_FAILURE);
}

static int install_boot_stack(void)
{
    if (!map_signal_stack(&boot_stack))
        return -1;
    if (sigaltstack(&boot_stack.stack, &previous_signal_stack) != 0)
    {
        munmap(boot_stack.mapping, boot_stack.length);
        return -1;
    }
    if (atexit(restore_boot_stack) != 0)
    {
        restore_boot_stack();
        return -1;
    }

    return 1;
}

static int prepare_boot_stack(void)
{
    const char *mode = getenv("AROS_HOSTED_H2");
    if (!mode || (strcmp(mode, "queue") != 0 && strcmp(mode, "signal") != 0 &&
                  strcmp(mode, "runtime-signal") != 0 && strcmp(mode, "online-signal") != 0))
        return 0;

    return install_boot_stack();
}

static int on_boot_stack(const void *address)
{
    uintptr_t start = (uintptr_t)boot_stack.stack.ss_sp;
    uintptr_t marker = (uintptr_t)address;

    return marker >= start && marker - start < boot_stack.stack.ss_size;
}

static int install_cpu(struct H1CPU *cpu, unsigned long *previous)
{
    cpu->self = cpu;
    return syscall(SYS_arch_prctl, ARCH_GET_GS, previous) == 0 &&
        syscall(SYS_arch_prctl, ARCH_SET_GS, (uintptr_t)cpu) == 0;
}

static struct H1CPU *local_cpu(void)
{
    struct H1CPU *cpu;
    asm volatile("movq %%gs:0, %0" : "=r"(cpu) :: "memory");
    return cpu;
}

static void drain_on_cpu(void)
{
    struct H1CPU *local = local_cpu();
    int saved_errno = *local->host_errno;

    local->supervisor_depth++;
    ipi_drain();
    local->supervisor_depth--;
    *local->host_errno = saved_errno;
}

static void h2_signal(int signo, siginfo_t *info, void *context)
{
    char marker;
    if (!ipi_participant || signo != ipi_signal)
        return;

    int timer = info->si_code == SI_TIMER;
    if (!timer && (info->si_code != SI_TKILL || info->si_pid != ipi_process))
        return;

    struct H1CPU *cpu = local_cpu();
    if (cpu->number != 0 && atomic_load_explicit(&worker_released, memory_order_acquire))
        return;
    uintptr_t start = (uintptr_t)cpu->alternate.ss_sp;
    uintptr_t address = (uintptr_t)&marker;
    if (address < start || address - start >= cpu->alternate.ss_size)
        _exit(EXIT_FAILURE);

    if (timer)
    {
        void (*expire)(void) = atomic_load_explicit(&cpu->quantum_expire, memory_order_acquire);
        if (!expire || info->si_value.sival_int != cpu->quantum_cookie)
            return;
        int saved_errno = *cpu->host_errno;
        expire();
        *cpu->host_errno = saved_errno;
    }
    else
    {
        atomic_fetch_or_explicit(&ipi_signal_served, 1U << cpu->number, memory_order_relaxed);
        drain_on_cpu();
    }
    if (ipi_return && cpu->supervisor_depth == 0)
        ipi_return(context);
}

static int h2_arm_quantum(unsigned int ns, void (*expire)(void))
{
    if (!ipi_participant || ns == 0 || !expire)
        return 0;

    struct H1CPU *cpu = local_cpu();
    if (!cpu->number || !atomic_is_lock_free(&cpu->quantum_expire) ||
        atomic_load_explicit(&cpu->quantum_expire, memory_order_relaxed) ||
        cpu->quantum_cookie == INT_MAX)
        return 0;

    struct sigevent event = {
        .sigev_notify = SIGEV_THREAD_ID,
        .sigev_signo = ipi_signal,
        .sigev_value.sival_int = ++cpu->quantum_cookie,
        ._sigev_un._tid = (pid_t)syscall(SYS_gettid),
    };
    const struct itimerspec quantum = {
        .it_value = { .tv_sec = ns / 1000000000U, .tv_nsec = ns % 1000000000U },
    };

    /*
     * The slice is wall-clock time, as the primary's periodic SIGALRM and a
     * native CPU's local timer measure it. A thread CPU clock does not
     * advance while the vCPU's thread sleeps in a blocking host call, so
     * the task making the call kept the CPU from every other task of its
     * priority for as long as the call lasted, and an idle vCPU could
     * never time out at all.
     *
     * Raw Linux timer IDs avoid a bootstrap dependency on librt.
     */
    if (syscall(SYS_timer_create, CLOCK_MONOTONIC, &event, &cpu->quantum_timer) != 0)
        return 0;
    atomic_store_explicit(&cpu->quantum_expire, expire, memory_order_release);
    if (syscall(SYS_timer_settime, cpu->quantum_timer, 0, &quantum, NULL) == 0)
        return 1;

    atomic_store_explicit(&cpu->quantum_expire, NULL, memory_order_release);
    if (syscall(SYS_timer_delete, cpu->quantum_timer) != 0)
        _Exit(EXIT_FAILURE);
    return 0;
}

static int h2_disarm_quantum(void)
{
    struct H1CPU *cpu = local_cpu();
    if (!atomic_exchange_explicit(&cpu->quantum_expire, NULL, memory_order_acq_rel))
        return 0;
    if (syscall(SYS_timer_delete, cpu->quantum_timer) != 0)
        _Exit(EXIT_FAILURE);
    return 1;
}

static int install_ipi_signal(void)
{
    struct sigaction action = { .sa_sigaction = h2_signal,
        .sa_flags = SA_SIGINFO | SA_ONSTACK | SA_RESTART };
    int signal = SIGRTMIN + 2;
    ipi_process = getpid();
    boot_tid = (pid_t)syscall(SYS_gettid);

    if (signal > SIGRTMAX || !atomic_is_lock_free(&ipi_signal_served) ||
        sigaction(signal, NULL, &previous_ipi_action) != 0 ||
        previous_ipi_action.sa_handler != SIG_DFL)
        return 0;
    sigfillset(&action.sa_mask);
    ipi_signal = signal;
    if (sigaction(signal, &action, NULL) != 0)
    {
        ipi_signal = 0;
        return 0;
    }
    return 1;
}

static int restore_ipi_signal(void)
{
    return !ipi_signal || sigaction(ipi_signal, &previous_ipi_action, NULL) == 0;
}

static unsigned int h2_cpu(void)
{
    return local_cpu()->number;
}

static unsigned int *h2_supervisor(void)
{
    return &local_cpu()->supervisor_depth;
}

static int h2_acquire(unsigned int cpu)
{
    if (cpu > 1)
        return 0;

    unsigned int state = atomic_load_explicit(&senders, memory_order_relaxed);
    while (!(state & H2_CLOSED) && state < H2_CLOSED - 1)
    {
        if (atomic_compare_exchange_weak_explicit(&senders, &state, state + 1,
                                                  memory_order_acquire, memory_order_relaxed))
            return 1;
    }
    return 0;
}

static void h2_release(unsigned int cpu)
{
    (void)cpu;
    atomic_fetch_sub_explicit(&senders, 1, memory_order_release);
}

static void notify_secondary(void)
{
    int saved_errno = errno;
    char byte = 0;
    ssize_t written;

    do
        written = write(worker.stop[1], &byte, sizeof(byte));
    while (written < 0 && errno == EINTR);

    /* A full pipe already has a notification waiting for the target. */
    if (written < 0 && errno != EAGAIN)
        _Exit(EXIT_FAILURE);
    errno = saved_errno;
}

static void h2_wake(unsigned int cpu)
{
    int saved_errno = errno;
    if (ipi_signal)
    {
        pid_t tid = cpu == 0 ? boot_tid : worker.tid;
        if (syscall(SYS_tgkill, ipi_process, tid, ipi_signal) != 0)
            _Exit(EXIT_FAILURE);
        errno = saved_errno;
        return;
    }

    /* The pipe transport uses the boot CPU's cooperative drain path. */
    if (cpu != 0)
        notify_secondary();
}

/*
 * The caller may be an AROS task, which a signal can move to the other
 * thread. The thread's mask stack is only looked at while every signal is
 * blocked; apart, so that its address is not taken any earlier.
 */
static __attribute__((noinline)) unsigned int push_mask(const sigset_t *mask)
{
    if (mask_depth == H2_MASK_DEPTH)
        _Exit(EXIT_FAILURE);
    masks[mask_depth] = *mask;
    return mask_depth++;
}

static __attribute__((noinline)) void pop_mask(unsigned int flags, sigset_t *mask)
{
    if (flags + 1 != mask_depth)
        _Exit(EXIT_FAILURE);
    *mask = masks[flags];
    mask_depth = flags;
}

static unsigned int h2_disable(void)
{
    sigset_t all, previous;
    sigfillset(&all);
    if (worker.mask(SIG_BLOCK, &all, &previous) != 0)
        _Exit(EXIT_FAILURE);
    return push_mask(&previous);
}

static void h2_restore(unsigned int flags)
{
    sigset_t previous;
    pop_mask(flags, &previous);
    if (worker.mask(SIG_SETMASK, &previous, NULL) != 0)
        _Exit(EXIT_FAILURE);
}

static void h2_close(void)
{
    atomic_fetch_or_explicit(&senders, H2_CLOSED, memory_order_acq_rel);
    while (atomic_load_explicit(&senders, memory_order_acquire) != H2_CLOSED)
        sched_yield();
}

static ssize_t read_event(int fd, void *event, size_t size)
{
    ssize_t result;

    do
        result = read(fd, event, size);
    while (result < 0 && errno == EINTR);

    return result;
}

static int h1_worker(void *arg)
{
    const struct H1Worker *state = arg;
    struct H1CPU cpu = { .number = 1, .host_errno = &errno,
        .exec = { .IDNestCnt = -1, .TDNestCnt = -1 } };
    unsigned long previous_gs;
    int gs_active = ipi_drain && install_cpu(&cpu, &previous_gs);
    struct GuardedSignalStack stack = { 0 };
    sigset_t mask;
    struct H1Ready report = { .state = 'E', .cpu = cpu.number,
        .supervisor_depth = cpu.supervisor_depth, .tid = (pid_t)syscall(SYS_gettid) };
    ssize_t notified;

    /* The bootstrap allocator has shared AROS reentrancy bookkeeping. */
    int mapped = map_signal_stack(&stack);
    int stack_active = mapped && sigaltstack(&stack.stack, NULL) == 0;

    int placed = !ipi_drain || (host_cpu_pin(state->host_cpu) &&
        host_cpu_running_on(state->host_cpu));
    if (!placed)
        report.state = 'A';

    if (placed && stack_active && (!ipi_drain || (gs_active && local_cpu() == &cpu)) &&
        cpu.host_errno != state->boot_errno &&
        state->mask(SIG_SETMASK, NULL, &mask) == 0 &&
        sigismember(&mask, SIGALRM) == 1 && sigismember(&mask, SIGVTALRM) == 1 &&
        sigismember(&mask, SIGIO) == 1 && sigismember(&mask, SIGUSR1) == 1 &&
        sigismember(&mask, SIGUSR2) == 1)
        report.state = state->inject_failure ? 'F' : 'R';

    sigset_t wake_mask;
    if (report.state == 'R' && ipi_signal)
    {
        cpu.alternate = stack.stack;
        sigemptyset(&wake_mask);
        sigaddset(&wake_mask, ipi_signal);
        ipi_participant = 1;
        if (state->mask(SIG_UNBLOCK, &wake_mask, NULL) != 0)
            report.state = 'E';
    }

    do
        notified = write(state->readiness[1], &report, sizeof(report));
    while (notified < 0 && errno == EINTR);
    close(state->readiness[1]);

    int clean = notified == sizeof(report);
    if (clean && report.state == 'R')
    {
        char events[64];
        ssize_t count;

        do
        {
            count = read_event(state->stop[0], events, sizeof(events));
            if (count > 0 && ipi_drain)
            {
                unsigned int request = SECONDARY_RUN;
                if (atomic_compare_exchange_strong_explicit(&secondary_request, &request, SECONDARY_TAKEN,
                                                            memory_order_acq_rel, memory_order_acquire))
                {
                    sigset_t saved;
                    if (state->mask(SIG_SETMASK, NULL, &saved) != 0)
                        _Exit(EXIT_FAILURE);
                    secondary_entry(secondary_arg);
                    if (!host_cpu_running_on(state->host_cpu))
                        _Exit(EXIT_FAILURE);
                    if (state->mask(SIG_SETMASK, &saved, NULL) != 0)
                        _Exit(EXIT_FAILURE);
                    atomic_store_explicit(&secondary_request, SECONDARY_IDLE, memory_order_release);
                }
                if (!ipi_participant)
                    drain_on_cpu();
            }
        } while (count > 0 && ipi_drain);
        clean = count == 0;
        if (ipi_participant)
        {
            if (state->mask(SIG_BLOCK, &wake_mask, NULL) != 0)
                _exit(EXIT_FAILURE);
            if (!atomic_load_explicit(&worker_released, memory_order_acquire))
                drain_on_cpu();
        }
        if (clean && atomic_load_explicit(&secondary_request, memory_order_acquire) == SECONDARY_FINISH)
            secondary_entry(secondary_arg);
    }
    atomic_store_explicit(&worker_leaving, 1, memory_order_release);
    if (gs_active && syscall(SYS_arch_prctl, ARCH_SET_GS, previous_gs) != 0)
        clean = 0;
    stack_t disabled = { .ss_flags = SS_DISABLE };
    if (stack_active && sigaltstack(&disabled, NULL) != 0)
        return 1;

    if (mapped && munmap(stack.mapping, stack.length) != 0)
        return 1;
    return clean ? 0 : 1;
}

static int stop_worker(void)
{
    int result = 1;
    if (worker_abandoned && !atomic_load_explicit(&worker_leaving, memory_order_acquire))
    {
        fputs("[SMP] secondary vCPU thread still held in the host; not joined\n", stderr);
        return 1;
    }
    if (ipi_drain)
        h2_close();
    if (secondary_online_started)
    {
        atomic_store_explicit(&secondary_stop, 1, memory_order_release);
        h2_wake(1);
    }
    if (worker.stop[1] >= 0)
    {
        close(worker.stop[1]);
        worker.stop[1] = -1;
    }
    /*
     * A worker held up in the host (for instance a secondary that never
     * answered its online request) cannot be joined: do not wait for it
     * forever. The process cannot continue without its vCPU thread's
     * cleanup, so it ends here, with a failure status.
     */
    for (unsigned int wait = 0; !atomic_load_explicit(&worker_leaving, memory_order_acquire); wait++)
    {
        if (wait == 10000)
        {
            fputs("[SMP] vCPU worker did not stop; exiting without joining it\n", stderr);
            _exit(EXIT_FAILURE);
        }
        struct timespec pause = { 0, 1000000 };
        nanosleep(&pause, NULL);
    }
    if (worker.join(worker.thread, &result) != thrd_success)
        return 0;
    close(worker.stop[0]);
    worker.started = 0;
    return result == 0;
}

static int h2_start_online(void (*entry)(void *), void *arg)
{
    if (!ipi_signal || secondary_online_started || !h2_acquire(1))
        return 0;
    unsigned int boot_cpu_id;
    if (!host_cpu_affinity(&online_boot_affinity))
    {
        h2_release(1);
        return 0;
    }
    if (online_boot_affinity.count < 2 ||
        !host_cpu_at(&online_boot_affinity, 0, &boot_cpu_id) ||
        boot_cpu_id == worker.host_cpu || !host_cpu_pin(boot_cpu_id))
    {
        host_cpu_affinity_release(&online_boot_affinity);
        h2_release(1);
        return 0;
    }
    if (!host_cpu_running_on(boot_cpu_id))
        _Exit(EXIT_FAILURE);
    fprintf(stderr, "[SMP] online placement Linux CPUs %u and %u\n", boot_cpu_id, worker.host_cpu);
    secondary_online_started = 1;
    secondary_entry = entry;
    secondary_arg = arg;
    atomic_store_explicit(&secondary_request, SECONDARY_RUN, memory_order_release);
    notify_secondary();
    h2_release(1);
    return 1;
}

/* Block the wake while testing shutdown so a wake cannot slip before sleep. */
static int h2_wait_online(void)
{
    sigset_t wake, saved;
    sigemptyset(&wake);
    sigaddset(&wake, ipi_signal);
    if (worker.mask(SIG_BLOCK, &wake, &saved) != 0)
        _Exit(EXIT_FAILURE);
    if (!atomic_load_explicit(&secondary_stop, memory_order_acquire))
        sigsuspend(&saved);
    if (worker.mask(SIG_SETMASK, &saved, NULL) != 0)
        _Exit(EXIT_FAILURE);
    return !atomic_load_explicit(&secondary_stop, memory_order_acquire);
}

/*
 * After a withdrawn online start the boot continues on one CPU: release
 * the vCPU thread, its alternate stack and its request pipe now rather
 * than at exit. From here the worker runs no kernel code: no IPI drain on
 * its way out, and its IPI signal handler returns at once. A thread that is still held in the host (it never took
 * the request) cannot be joined; it is marked abandoned. It can no longer
 * enter the scheduler, since the request it would act on is gone, and it
 * leaves on its own when it sees its pipe closed.
 */
static void release_withdrawn_worker(int withdrawn)
{
    atomic_store_explicit(&worker_released, 1, memory_order_release);
    if (ipi_drain)
        h2_close();
    if (worker.stop[1] >= 0)
    {
        close(worker.stop[1]);
        worker.stop[1] = -1;
    }
    for (unsigned int wait = 0; wait < 2000; wait++)
    {
        if (atomic_load_explicit(&worker_leaving, memory_order_acquire))
        {
            int result = 1;
            if (worker.join(worker.thread, &result) == thrd_success)
            {
                close(worker.stop[0]);
                worker.started = 0;
                fprintf(stderr, "[SMP] secondary %s; vCPU thread joined, its stack released\n",
                        withdrawn ? "request withdrawn before it was taken" : "returned");
                return;
            }
            break;
        }
        struct timespec pause = { 0, 1000000 };
        nanosleep(&pause, NULL);
    }
    worker_abandoned = 1;
    fputs("[SMP] secondary request withdrawn; vCPU thread held in the host, abandoned\n", stderr);
}

/*
 * Withdraw a secondary that did not report itself online in time. Its
 * idle loop returns as soon as it sees the stop request, and the worker
 * marks the request idle once the entry has returned; only then is the
 * bootstrap task the kernel's again. The boot thread's affinity is
 * restored. Returns 0 if the secondary did not return within the bound.
 */
static int h2_stop_online(void)
{
    if (!secondary_online_started)
        return 1;
    atomic_store_explicit(&secondary_stop, 1, memory_order_release);
    /* A request the worker never took is simply withdrawn. */
    unsigned int request = SECONDARY_RUN;
    int withdrawn = atomic_compare_exchange_strong_explicit(&secondary_request, &request, SECONDARY_IDLE,
                                                            memory_order_acq_rel, memory_order_acquire);
    if (!withdrawn)
        h2_wake(1);
    for (unsigned int wait = 0; wait < 2000; wait++)
    {
        if (atomic_load_explicit(&secondary_request, memory_order_acquire) == SECONDARY_IDLE)
        {
            int restored = syscall(SYS_sched_setaffinity, 0, online_boot_affinity.map_size,
                                   online_boot_affinity.words) == 0;
            host_cpu_affinity_release(&online_boot_affinity);
            secondary_online_started = 0;
            release_withdrawn_worker(withdrawn);
            return restored;
        }
        struct timespec pause = { 0, 1000000 };
        nanosleep(&pause, NULL);
    }
    return 0;
}

/* The boot thread submits one bounded entry and retains the worker until it returns. */
static int h2_run_secondary_common(void (*entry)(void *), void (*boot_work)(void *), void *arg)
{
    if (h2_cpu() != 0 || !entry || !h2_acquire(1))
        return 0;

    sigset_t saved;
    if (ipi_signal)
    {
        sigset_t wake;
        sigemptyset(&wake);
        sigaddset(&wake, ipi_signal);
        if (worker.mask(SIG_UNBLOCK, &wake, &saved) != 0)
        {
            h2_release(1);
            return 0;
        }
    }

    secondary_entry = entry;
    secondary_arg = arg;
    atomic_store_explicit(&secondary_request, SECONDARY_RUN, memory_order_release);
    notify_secondary();
    if (boot_work)
        boot_work(arg);
    while (atomic_load_explicit(&secondary_request, memory_order_acquire) != SECONDARY_IDLE)
    {
        if (!ipi_signal)
        {
            unsigned int flags = h2_disable();
            drain_on_cpu();
            h2_restore(flags);
        }
        sched_yield();
    }

    if (ipi_signal && worker.mask(SIG_SETMASK, &saved, NULL) != 0)
        _Exit(EXIT_FAILURE);
    secondary_entry = NULL;
    secondary_arg = NULL;
    h2_release(1);
    return 1;
}

static int h2_run_secondary(void (*entry)(void *), void *arg)
{
    return h2_run_secondary_common(entry, NULL, arg);
}

static int h2_run_secondary_with_boot_work(void (*entry)(void *),
                                          void (*boot_work)(void *), void *arg)
{
    struct HostCpuAffinity original;
    unsigned int cpu;

    if (!ipi_signal || !host_cpu_affinity(&original))
        return 0;
    if (original.count < 2 || !host_cpu_at(&original, 0, &cpu) || cpu == worker.host_cpu ||
        !host_cpu_pin(cpu))
    {
        host_cpu_affinity_release(&original);
        return 0;
    }

    int ran = host_cpu_running_on(cpu) && h2_run_secondary_common(entry, boot_work, arg) &&
        host_cpu_running_on(cpu);
    int restored = syscall(SYS_sched_setaffinity, 0, original.map_size, original.words) == 0;
    struct HostCpuAffinity current;
    if (restored && host_cpu_affinity(&current))
    {
        restored = current.word_count == original.word_count &&
            memcmp(current.words, original.words, original.word_count * sizeof(*original.words)) == 0;
        host_cpu_affinity_release(&current);
    }
    else
        restored = 0;
    host_cpu_affinity_release(&original);
    if (!restored)
        _Exit(EXIT_FAILURE);
    if (ran)
        fprintf(stderr, "[SMP] overlap placement Linux CPUs %u and %u; boot affinity restored\n",
                cpu, worker.host_cpu);
    return ran;
}

/* EOF hands the worker directly to the entry point after draining IPIs. */
static int h2_finish_secondary(void (*entry)(void *), void *arg)
{
    if (!worker.started || !entry)
        return 0;

    h2_close();
    secondary_entry = entry;
    secondary_arg = arg;
    atomic_store_explicit(&secondary_request, SECONDARY_FINISH, memory_order_release);
    int stopped = stop_worker();
    if (worker.started)
        _Exit(EXIT_FAILURE); /* The caller's entry and stack may still be in use. */
    secondary_entry = NULL;
    secondary_arg = NULL;
    atomic_store_explicit(&secondary_request, SECONDARY_IDLE, memory_order_relaxed);

    if (stopped)
        fputs("[H1] cpu=1 joined; alternate stack released\n", stderr);
    return stopped;
}

static void h1_shutdown(void)
{
    int join_needed = worker.started;
    if (!join_needed && !boot_gs_active)
        return;

    int stopped = !join_needed || stop_worker();
    if (secondary_online_started)
    {
        if (syscall(SYS_sched_setaffinity, 0, online_boot_affinity.map_size,
                    online_boot_affinity.words) != 0)
            stopped = 0;
        host_cpu_affinity_release(&online_boot_affinity);
    }
    if (boot_gs_active)
    {
        sigset_t all;
        sigfillset(&all);
        if (worker.mask(SIG_BLOCK, &all, NULL) != 0)
            _Exit(EXIT_FAILURE);
        ipi_participant = 0;
        if (deactivate_boot_cpu)
            deactivate_boot_cpu();
        if (syscall(SYS_arch_prctl, ARCH_SET_GS, boot_gs) != 0)
            stopped = 0;
    }
    if (ipi_signal)
    {
        if (!restore_ipi_signal() || atomic_load_explicit(&ipi_signal_served, memory_order_relaxed) != 3)
            stopped = 0;
        else
            fputs("[H2] directed IPIs ran on both alternate stacks\n", stderr);
    }
    if (!stopped)
    {
        fputs("[H1] secondary shutdown failed\n", stderr);
        _Exit(EXIT_FAILURE);
    }
    if (join_needed && !worker.started)
        fputs("[H1] cpu=1 joined; alternate stack released\n", stderr);
    else if (join_needed)
        fputs("[H1] cpu=1 not joined; the process exits with its thread held in the host\n", stderr);
}

static int start_worker(void)
{
    /* Keep the ordinary bootstrap independent of optional host thread symbols. */
    int (*create)(thrd_t *, thrd_start_t, void *) = dlsym(RTLD_DEFAULT, "thrd_create");
    worker.join = dlsym(RTLD_DEFAULT, "thrd_join");
    worker.mask = dlsym(RTLD_DEFAULT, "pthread_sigmask");
    worker.boot_errno = &errno;
    if (!create || !worker.join || !worker.mask || atexit(h1_shutdown) != 0)
        return 0;
    if (pipe(worker.readiness) != 0)
        return 0;
    if (pipe(worker.stop) != 0)
    {
        close(worker.readiness[0]);
        close(worker.readiness[1]);
        return 0;
    }

    if (ipi_drain && fcntl(worker.stop[1], F_SETFL, O_NONBLOCK) != 0)
    {
        close(worker.readiness[0]);
        close(worker.readiness[1]);
        close(worker.stop[0]);
        close(worker.stop[1]);
        return 0;
    }

    sigset_t all, saved;
    sigfillset(&all);
    int blocked = worker.mask(SIG_BLOCK, &all, &saved) == 0;
    int started = blocked && create(&worker.thread, h1_worker, &worker) == thrd_success;
    int restored = blocked && worker.mask(SIG_SETMASK, &saved, NULL) == 0;
    if (!started)
    {
        close(worker.readiness[0]);
        close(worker.readiness[1]);
        close(worker.stop[0]);
        close(worker.stop[1]);
        return 0;
    }

    worker.started = 1;
    struct H1Ready report;
    ssize_t count = read_event(worker.readiness[0], &report, sizeof(report));
    close(worker.readiness[0]);

    if (restored && count == sizeof(report) && report.state == 'R')
    {
        worker.tid = report.tid;
        fprintf(stderr, "[H1] local cpu=%u supervisor=%u\n", report.cpu, report.supervisor_depth);
        fputs("[H1] cpu=1 parked; host errno and signal mask checked\n", stderr);
        if (ipi_drain)
            fprintf(stderr, "[SMP] secondary guest CPU 1 pinned to Linux CPU %u\n", worker.host_cpu);
        return 1;
    }

    int stopped = stop_worker();
    if (stopped && count == sizeof(report) && report.state == 'A')
        fputs("[SMP] secondary CPU placement failed; worker joined\n", stderr);
    if (stopped && count == sizeof(report) && report.state == 'F')
        fputs("[H1] injected startup failure; cpu=1 joined without publishing readiness\n", stderr);
    return 0;
}

int Host_H1_Start(void)
{
    const char *mode = getenv("AROS_HOSTED_H1");
    if (!mode || !mode[0])
        return 1;

    worker.inject_failure = strcmp(mode, "fail-startup") == 0;
    if (!worker.inject_failure && strcmp(mode, "park") != 0)
    {
        fputs("[H1] invalid AROS_HOSTED_H1 mode\n", stderr);
        return 0;
    }
    return start_worker();
}

static unsigned int eligible_cpus;

static unsigned int h2_eligible_cpus(void)
{
    return eligible_cpus;
}

static int h2_start_with_return(void (*drain)(void), void (*on_return)(void *))
{
    const char *mode = getenv("AROS_HOSTED_H2");
    if (!mode || !mode[0])
        return 0;
    int runtime = strcmp(mode, "runtime-signal") == 0;
    int online = strcmp(mode, "online-signal") == 0;
    int directed = online || runtime || strcmp(mode, "signal") == 0;
    if ((!directed && strcmp(mode, "queue") != 0) || !atomic_is_lock_free(&senders))
        return -1;
    struct HostCpuAffinity affinity;
    if (!host_cpu_affinity(&affinity))
    {
        fputs("[SMP] cannot determine Linux CPU affinity\n", stderr);
        return -1;
    }
    eligible_cpus = affinity.count;
    fprintf(stderr, "[SMP] available host logical CPUs=%u\n", eligible_cpus);
    int mapped = host_cpu_at(&affinity, eligible_cpus > 1 ? 1 : 0, &worker.host_cpu);
    host_cpu_affinity_release(&affinity);
    if (!mapped)
        return -1;
    if (directed && !install_ipi_signal())
        return -1;

    boot_cpu.host_errno = &errno;
    boot_gs_active = install_cpu(&boot_cpu, &boot_gs);
    if (!boot_gs_active)
    {
        restore_ipi_signal();
        return -1;
    }

    ipi_drain = drain;
    ipi_return = on_return;
    if (!start_worker())
    {
        if (syscall(SYS_arch_prctl, ARCH_SET_GS, boot_gs) != 0)
            _Exit(EXIT_FAILURE);
        boot_gs_active = 0;
        restore_ipi_signal();
        return -1;
    }
    if (directed)
    {
        sigset_t wake_mask;
        boot_cpu.alternate = boot_stack.stack;
        if (!boot_cpu.alternate.ss_sp)
            return -1;
        sigemptyset(&wake_mask);
        sigaddset(&wake_mask, ipi_signal);
        ipi_participant = 1;
        if (worker.mask(SIG_UNBLOCK, &wake_mask, NULL) != 0)
            return -1;
    }

    atomic_store_explicit(&senders, 0, memory_order_release);
    return online ? 4 : runtime ? 3 : directed ? 2 : 1;
}

static int h2_start(void (*drain)(void))
{
    return h2_start_with_return(drain, NULL);
}

static void h2_on_exit(void (*deactivate)(void))
{
    deactivate_boot_cpu = deactivate;
}

static int *h2_context_errno(void)
{
    return local_cpu()->host_errno;
}

static struct HostedExecState *h2_exec_state(void)
{
    struct H1CPU *cpu = local_cpu();
    return cpu->number == 0 ? NULL : &cpu->exec;
}

const struct HostedIPI Host_H2_IPI =
{
    .start = h2_start,
    .cpu = h2_cpu,
    .acquire = h2_acquire,
    .release = h2_release,
    .wake = h2_wake,
    .disable = h2_disable,
    .restore = h2_restore,
    .close = h2_close,
    .supervisor = h2_supervisor,
    .on_exit = h2_on_exit,
    .prepare_boot_stack = prepare_boot_stack,
    .install_boot_stack = install_boot_stack,
    .on_boot_stack = on_boot_stack,
    .context_errno = h2_context_errno,
    .exec_state = h2_exec_state,
    .eligible_cpus = h2_eligible_cpus,
    .finish_secondary = h2_finish_secondary,
    .run_secondary = h2_run_secondary,
    .start_with_return = h2_start_with_return,
    .arm_quantum = h2_arm_quantum,
    .disarm_quantum = h2_disarm_quantum,
    .run_secondary_with_boot_work = h2_run_secondary_with_boot_work,
    .start_online = h2_start_online,
    .wait_online = h2_wait_online,
    .stop_online = h2_stop_online,
};
#endif
