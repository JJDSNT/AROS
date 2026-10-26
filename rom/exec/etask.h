#ifndef _ETASK_H
#define _ETASK_H

/*
    Copyright (C) 1995-2017, The AROS Development Team. All rights reserved.
    $Id$

    Desc: Internal description of the ETask structure
    Lang: english
*/

#include <aros/config.h>
#include <aros/types/timespec_s.h>

#include <exec/interrupts.h>
#include <exec/tasks.h>
#include <devices/timer.h>

#include <exec_platform.h>

#include "alertextra.h"

#if defined(__AROSEXEC_SMP__)
#include <aros/types/spinlock_s.h>
#endif

/* Known alert context types */
#define AT_NONE     0x00
#define AT_CPU      0x01
#define AT_MUNGWALL 0x02
#define AT_MEMORY   0x03

/* Alert data. Can have different contents, depending on what actually happened */
struct AlertContext
{
    union
    {
        struct ExceptionContext acpu;
        struct MungwallContext  amw;
        struct MMContext        amm;
    } u;
};

/*
 * A classic m68k Amiga drops the per-task accounting fields and the separate
 * alert context to save memory. An emu68 machine keeps them: its kernel
 * fills iet_CpuUsage from Emu68's counters (arch/m68k-emu68/kernel/
 * cpuusage.c), and has the memory for the rest.
 */
struct IntETask
{
    struct ETask       iet_ETask;
    APTR                iet_RT;                 /* Structure for resource tracking         */
    struct timespec     iet_StartTime;          /* time the task was launched              */
    struct timespec     iet_CpuTime;            /* time the task has spent running         */
    ULONG               iet_CpuUsage;           /* CPU Usage of this task                  */
#if !defined(__mc68000) || defined(__EMU68__)
    UQUAD               iet_private1;
    UQUAD               iet_private2;
#endif
    ULONG               iet_AlertCode;          /* Alert code for crash handler            */
    UBYTE               iet_AlertType;          /* Type of the alert context               */
    UBYTE               iet_AlertFlags;         /* See below                               */
    APTR                iet_AlertLocation;      /* Alert location for crash handler        */
    APTR                iet_AlertStack;         /* Frame pointer for stack backtrace       */
#if !defined(__mc68000) || defined(__EMU68__)
    struct AlertContext iet_AlertData;          /* Extra data coming with the crash        */
#endif
#if defined(__AROSEXEC_SMP__)
    void                *iet_Session;
    spinlock_t          iet_TaskLock;
    IPTR                iet_CpuNumber;          /* core this task is currently running on  */
    cpumask_t           *iet_CpuAffinity;        /* bitmap of cores this task can run on    */
    spinlock_t          *iet_SpinLock;          /* pointer to spinlock task is spinning on */
#endif
#if !defined(__mc68000) || defined(__EMU68__)
    /* Last CPU-usage sample, for arches that sweep iet_CpuUsage. */
    UQUAD               iet_LastBusy;           /* iet_private2 at the last sample         */
    UQUAD               iet_LastUsageStamp;     /* when that sample was taken              */
    /*
     * Guest work done, for a target that runs the CPU under a translator and
     * can count its instructions. iet_CpuUsage is a share of wall clock; this
     * is a share of instructions actually executed, which is not the same
     * number whenever some code translates or runs more cheaply than other
     * code. Left at zero by every target that cannot count them.
     */
    UQUAD               iet_CpuInsn;            /* instructions this task has executed     */
    UQUAD               iet_LastInsn;           /* iet_CpuInsn at the last sample          */
    ULONG               iet_InsnUsage;          /* share of instructions, 0..0xffffffff    */
    ULONG               iet_QuantumLeft;        /* scheduler ticks left of this task's slice */
#endif
#ifdef DEBUG_ETASK
    STRPTR              iet_Me;
#endif
};

#define GetIntETask(task)   ((struct IntETask *)GetETask(task))
#define IntETask(etask)     ((struct IntETask *)(etask))
#if defined(__mc68000) && !defined(__EMU68__)
/* Integer task state lives on the task stack, leaving this context available
 * to retain alert details while the failed task is stopped. */
#define ETaskAlertData(iet) ((struct AlertContext *)(iet)->iet_ETask.et_RegFrame)
#else
#define ETaskAlertData(iet) (&(iet)->iet_AlertData)
#endif

/* iet_AlertFlags */
#define AF_Alert    0x01    /* The task is in alert state      */
#define AF_Location 0x02    /* iet_AlertLocation is filled in */

/*
 * This function resets a task's crash status:
 * - AF_Alert flag serves as an actual indicator of crash status.
 *   If we enter Alert() with this flag already set, this is
 *   considered a nested alert and is directed to supervisor-mode routine.
 * - AF_Location flag can also be set only once. It is either set explicitly
 *   before calling Alert(), or it is set by Alert() routine itself. So we clear
 *   it in order for Alert() to be able to remember it if task ever alerts again.
 * - iet_AlertType specifies type of alert context (if any). We make sure
 *   it is clear so as next time Alert() will not display old information.
 */
static inline void ResetETask(struct IntETask *etask)
{
    etask->iet_AlertType  = AT_NONE;
    etask->iet_AlertFlags = 0;
}

#endif /* _ETASK_H */
