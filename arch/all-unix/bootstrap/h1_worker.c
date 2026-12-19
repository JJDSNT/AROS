/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
*/

#if defined(__linux__) && defined(__x86_64__) && !defined(__ANDROID__)

#include <dlfcn.h>
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <threads.h>
#include <unistd.h>

struct H1CPU
{
    unsigned int number;
    unsigned int supervisor_depth;
    int *host_errno;
};

struct H1Ready
{
    char state;
    unsigned int cpu;
    unsigned int supervisor_depth;
};

struct H1Worker
{
    thrd_t thread;
    int (*join)(thrd_t, int *);
    int (*mask)(int, const sigset_t *, sigset_t *);
    int readiness[2];
    int stop[2];
    int *boot_errno;
    int inject_failure;
    int started;
};

static struct H1Worker worker;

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
    const struct H1CPU cpu = { .number = 1, .host_errno = &errno };
    stack_t stack = { .ss_size = SIGSTKSZ };
    sigset_t mask;
    struct H1Ready report = { .state = 'E', .cpu = cpu.number, .supervisor_depth = cpu.supervisor_depth };
    ssize_t notified;

    /* The bootstrap allocator has shared AROS reentrancy bookkeeping. */
    stack.ss_sp = mmap(NULL, stack.ss_size, PROT_READ | PROT_WRITE,
                       MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    int stack_active = stack.ss_sp != MAP_FAILED && sigaltstack(&stack, NULL) == 0;

    if (stack_active && cpu.host_errno != state->boot_errno &&
        state->mask(SIG_SETMASK, NULL, &mask) == 0 &&
        sigismember(&mask, SIGALRM) == 1 && sigismember(&mask, SIGVTALRM) == 1 &&
        sigismember(&mask, SIGIO) == 1 && sigismember(&mask, SIGUSR1) == 1 &&
        sigismember(&mask, SIGUSR2) == 1)
        report.state = state->inject_failure ? 'F' : 'R';

    do
        notified = write(state->readiness[1], &report, sizeof(report));
    while (notified < 0 && errno == EINTR);
    close(state->readiness[1]);

    char stop;
    int clean = notified == sizeof(report) &&
        (report.state != 'R' || read_event(state->stop[0], &stop, sizeof(stop)) == 0);
    stack_t disabled = { .ss_flags = SS_DISABLE };
    if (stack_active && sigaltstack(&disabled, NULL) != 0)
        return 1;

    if (stack.ss_sp != MAP_FAILED && munmap(stack.ss_sp, stack.ss_size) != 0)
        return 1;
    return clean ? 0 : 1;
}

static int stop_worker(void)
{
    int result = 1;
    if (worker.stop[1] >= 0)
    {
        close(worker.stop[1]);
        worker.stop[1] = -1;
    }
    if (worker.join(worker.thread, &result) != thrd_success)
        return 0;
    close(worker.stop[0]);
    worker.started = 0;
    return result == 0;
}

static void h1_shutdown(void)
{
    if (!worker.started)
        return;

    if (!stop_worker())
    {
        fputs("[H1] secondary shutdown failed\n", stderr);
        _Exit(EXIT_FAILURE);
    }
    fputs("[H1] cpu=1 joined; alternate stack released\n", stderr);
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
        fprintf(stderr, "[H1] local cpu=%u supervisor=%u\n", report.cpu, report.supervisor_depth);
        fputs("[H1] cpu=1 parked; host errno and signal mask checked\n", stderr);
        return 1;
    }

    int stopped = stop_worker();
    if (stopped && count == sizeof(report) && report.state == 'F')
        fputs("[H1] injected startup failure; cpu=1 joined without publishing readiness\n", stderr);
    return 0;
}
#endif
