/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
*/

#if defined(__AROSEXEC_SMP__) && defined(FLAG_SCHEDEVICT_SET)
#include <proto/kernel.h>
#include <aros/types/spinlock_s.h>
#include "kernel_evict.h"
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
 * RemTask() that waits for it may free everything (core_EvictComplete()).
 * A scheduler that completes the eviction itself, for a task marked after
 * the CPU's entry check, does it within cpu_Switch(); then it is not done
 * again here.
 *
 * A task that removes itself is TS_REMOVED too, for a moment, but has no
 * iet_Evict: it has its RemTask() to finish.
 */
static BOOL core_EvictTask(regs_t *regs)
{
    struct Task *task;

    if (FLAG_SCHEDEVICT_ISSET)
        return FALSE;

    task = GET_THIS_TASK;
    if (!task || (__atomic_load_n(&task->tc_State, __ATOMIC_ACQUIRE) != TS_REMOVED) ||
        !CORE_TASK_EVICTION_PENDING(task))
        return FALSE;

    cpu_Switch(regs);
    /* The flag was clear on entry: set, the eviction is complete already */
    if (!FLAG_SCHEDEVICT_ISSET)
        core_EvictComplete(task);
    cpu_Dispatch(regs);

    return TRUE;
}
#else
#define core_EvictTask(regs) (FALSE)
#endif
