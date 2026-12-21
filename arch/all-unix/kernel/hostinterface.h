#ifndef _HOSTINTERFACE_H
#define _HOSTINTERFACE_H

#include <stdint.h>

#define HOSTINTERFACE_VERSION 6
#define HOSTINTERFACE_H1_VERSION 7
#define HOSTINTERFACE_H2_VERSION 8
#define HOSTINTERFACE_LOCAL_VERSION 9
#define HOSTINTERFACE_STACK_VERSION 10
#define HOSTINTERFACE_CONTEXT_VERSION 11
#define HOSTINTERFACE_EXEC_STATE_VERSION 12
#define HOSTINTERFACE_TOPOLOGY_VERSION 13
#define HOSTINTERFACE_HANDOFF_VERSION 14
#define HOSTINTERFACE_LIVE_HANDOFF_VERSION 15
#define HOSTINTERFACE_SCHED_STACK_VERSION 16
#define HOSTINTERFACE_IPI_RETURN_VERSION 17
#define HOSTINTERFACE_QUANTUM_VERSION 18
#define HOSTINTERFACE_OVERLAP_VERSION 19
#define HOSTINTERFACE_ONLINE_VERSION 20
#define HOSTINTERFACE_ONLINE_STOP_VERSION 21
/* GS and the offsets in hosted_exec_state.h, for the boot CPU too */
#define HOSTINTERFACE_CPU_SLOT_VERSION 22

struct HostedExecState;

/* Private bootstrap transport for the experimental secondary. */
struct HostedIPI
{
    int (*start)(void (*drain)(void));
    unsigned int (*cpu)(void);
    int (*acquire)(unsigned int cpu);
    void (*release)(unsigned int cpu);
    void (*wake)(unsigned int cpu);
    unsigned int (*disable)(void);
    void (*restore)(unsigned int flags);
    void (*close)(void);
    unsigned int *(*supervisor)(void);
    void (*on_exit)(void (*deactivate)(void));
    int (*prepare_boot_stack)(void);
    int (*on_boot_stack)(const void *address);
    int *(*context_errno)(void);
    struct HostedExecState *(*exec_state)(void);
    unsigned int (*eligible_cpus)(void);
    int (*finish_secondary)(void (*entry)(void *), void *arg);
    int (*run_secondary)(void (*entry)(void *), void *arg);
    int (*install_boot_stack)(void);
    /* Called after the directed signal drain has restored interrupted errno. */
    int (*start_with_return)(void (*drain)(void), void (*on_return)(void *));
    int (*arm_quantum)(unsigned int ns, void (*expire)(void));
    int (*disarm_quantum)(void);
    int (*run_secondary_with_boot_work)(void (*entry)(void *), void (*boot_work)(void *), void *arg);
    int (*start_online)(void (*entry)(void *), void *arg);
    int (*wait_online)(void);
    int (*stop_online)(void);
};

struct HostInterface
{
    char *System;
    unsigned int Version;

    void *(*hostlib_Open)(const char *, char **);
    int   (*hostlib_Close)(void *, char **);
    void *(*hostlib_GetPointer)(void *, const char *, char **);
    int   (*KPutC)(int chr);
    int   (*host_GetTime)(int, uint64_t *, uint64_t *);
    struct MinList **ModListPtr;
    void  (*jit_write_protect)(int enabled);  /* W^X toggle for MAP_JIT (NULL if not needed) */

    /* Cocoa display (darwin-aarch64 only, NULL otherwise) */
    void *(*cocoa_display_init)(int w, int h);
    int   (*cocoa_display_get_pitch)(void);
    void  (*cocoa_display_refresh)(void);
    void  (*cocoa_runloop_step)(void);
    void  *cocoa_fb_base;   /* Framebuffer pixel base address */
    int    cocoa_fb_width;
    int    cocoa_fb_height;
    int    cocoa_fb_pitch;

    /* Input event ring buffer (written by Cocoa, read by AROS) */
    #define COCOA_EVENT_RING_SIZE 64
    #define COCOA_EVENT_MOUSE_MOVE   1
    #define COCOA_EVENT_MOUSE_PRESS  2
    #define COCOA_EVENT_MOUSE_RELEASE 3
    #define COCOA_EVENT_KEY_PRESS    4
    #define COCOA_EVENT_KEY_RELEASE  5
    volatile int cocoa_event_write;
    volatile int cocoa_event_read;
    /* button: the mouse button, or for key events the keyboard type (1 = ISO) */
    struct { int type; int x, y; int button; int keycode; } cocoa_events[COCOA_EVENT_RING_SIZE];

    /* Optional Linux x86_64 parked-worker hook, available since version 7. */
    int (*h1_start)(void);
    const struct HostedIPI *h2;
};

#endif /* !_HOSTINTERFACE_H */
