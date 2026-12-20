/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
*/

#if defined(__AROSEXEC_SMP__) && defined(FLAG_SCHEDEVICT_SET)
#include <proto/kernel.h>
#include <aros/types/spinlock_s.h>
/* Hosted kernel translation units have already included glibc time types.
 * Keep the fixed-width AROS ETask time members distinct from those types. */
#define timespec aros_timespec
#define timeval aros_timeval
#define __time_t aros___time_t
#include "etask.h"
#undef __time_t
#undef timeval
#undef timespec
#include "exec_intern.h"

/*
 * RemTask() on another CPU wants the task this CPU runs. The reschedule
 * entry has marked it (TS_REMOVED and iet_Evict, under the TaskRunning
 * lock) and left it on TaskRunning, because only this CPU can take it off
 * itself. This is called where the CPU is about to return to the task, and
 * does not return to it: the task's Forbid() and Disable() counts do not
 * count, it is not coming back.
 *
 * cpu_Switch() takes it off TaskRunning (TS_TOMBSTONED). The CPU is on its
 * own stack, as on every SMP port in kernel context, so from the moment
 * TS_INVALID is published nothing of the task is in use here and the
 * RemTask() that waits for it may free everything. The scheduler is told
 * (FLAG_SCHEDEVICT) not to look at the task again.
 *
 * A task that removes itself is TS_REMOVED too, for a moment, but has no
 * iet_Evict: it has its RemTask() to finish.
 */
static BOOL core_EvictTask(regs_t *regs)
{
    struct Task *task;
    struct IntETask *iet;

    if (FLAG_SCHEDEVICT_ISSET)
        return FALSE;

    task = GET_THIS_TASK;
    if (!task || (__atomic_load_n(&task->tc_State, __ATOMIC_ACQUIRE) != TS_REMOVED) ||
        !(task->tc_Flags & TF_ETASK) || !(iet = IntETask(task->tc_UnionETask.tc_ETask)) ||
        !iet->iet_Evict)
        return FALSE;

    cpu_Switch(regs);
    /*
     * The CPU's Forbid() count was the task's, and goes with it; the next
     * task would inherit it otherwise. (The Disable() count is set from
     * the next task when it is dispatched.)
     */
    TDNESTCOUNT_SET(-1);
    FLAG_SCHEDEVICT_SET;
    __atomic_store_n(&task->tc_State, TS_INVALID, __ATOMIC_RELEASE);
    cpu_Dispatch(regs);

    return TRUE;
}
#else
#define core_EvictTask(regs) (FALSE)
#endif
