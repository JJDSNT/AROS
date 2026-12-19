/*
    Copyright (C) 2017-2026, The AROS Development Team. All rights reserved.
*/

#include <aros/config.h>

#if defined(__AROSEXEC_SMP__)
#include <proto/exec.h>
#define __KERNEL_NOLIBBASE__
#include <proto/kernel.h>

#include "kernel_base.h"
#include "kernel_intern.h"
#include "kernel_debug.h"
#include "apic.h"

#define __AROS_KERNEL__

#include "exec_intern.h"

#include "etask.h"


#include "exec_x86_affinity.inc"

void cpu_PrepareExec(struct ExecBase *SysBase)
{
    Exec_X86PrepareAffinity(SysBase);
}

/* Runs on the core itself: the control registers are per core */
static void cpu_SMPInitAVX(cpuid_t cpuNo)
{
    if (KernelBase->kb_ContextSize > CPUSSEContxtSize)
    {
        D(
            bug("[Kernel:%03u] %s: Enabling AVX ...\n", cpuNo, __func__);
            bug("[Kernel:%03u] %s: Adjusting CR0 flags\n", cpuNo, __func__);
        )
        /* Enable monitoring media instruction to generate #NM when CR0.TS is set.
         * Disable coprocessor emulation.
         */
        wrcr(cr0, (rdcr(cr0) & ~_CR0_EM) | _CR0_MP);
        
        D(bug("[Kernel:%03u] %s: Enable #XF & XGETVB\n", cpuNo, __func__);)
        /* Enable #XF instead of #UD when a SIMD exception occurs
         * Enable xgetvb/xsetvb
         */
        wrcr(cr4, rdcr(cr4) | _CR4_OSXMMEXCPT | _CR4_OSXSBV);
        D(bug("[Kernel:%03u] %s: Enable Saving AVX context\n", cpuNo, __func__);)
        asm volatile (
            "    xor        %%rcx, %%rcx\n\t"
            "    xgetbv\n\t"                                                            /* Load XCR0 register                           */
            "    or         $0b111, %%eax\n\t"                                          /* Set FPU, XMM, YMM bits                       */
            "    xsetbv\n\t"                                                            /* Save back to XCR0                            */
            : : : "%rax",  "%rcx",  "%rdx"
            );
        D(bug("[Kernel:%03u] %s: AVX Ready!\n", cpuNo, __func__);)
    }
}

#include <kernel_x86_bootstrap.inc>

struct Task *cpu_InitBootStrap(cpuid_t cpuNo)
{
    struct Task *bstask = krn_CreateBootstrapTask(cpuNo, KernelBase, SysBase);

    if (bstask)
    {
        /* Exec_InitETask initially pinned the task to the creating CPU. */
        struct IntETask *iet = IntETask(bstask->tc_UnionETask.tc_ETask);
        struct ExceptionContext *bsctx = bstask->tc_UnionETask.tc_ETask->et_RegFrame;

        iet->iet_CpuNumber = cpuNo;
        KrnClearCPUMask(iet->iet_CpuAffinity);
        KrnGetCPUMask(cpuNo, iet->iet_CpuAffinity);
        bsctx->Flags = 0;
    }
    return bstask;
}

void cpu_DisposeBootStrap(struct Task *bstask)
{
    krn_DisposeBootstrapTask(bstask, KernelBase, SysBase);
}

void cpu_BootStrap(struct Task *bstask)
{
    struct APICData *apicData  = KernelBase->kb_PlatformData->kb_APIC;
    cpuid_t cpuNo = KrnGetCPUNumber();

    D(
        bug("[Kernel:%03u] %s()\n", cpuNo, __func__);
        
        if (IntETask(bstask->tc_UnionETask.tc_ETask)->iet_CpuNumber != cpuNo)
            bug("[Kernel:%03u] %s: bstask running on wrong CPU? (task cpu = %03u)\n", cpuNo, __func__, IntETask(bstask->tc_UnionETask.tc_ETask)->iet_CpuNumber);
    )

    cpu_SMPInitAVX(cpuNo);

    bstask->tc_State = TS_RUN;
    SET_THIS_TASK(bstask);

    D(bug("[Kernel:%03u] %s: Leaving supervisor mode\n", cpuNo, __func__));

    krnLeaveSupervisorRing(FLAGS_INTENABLED);

    D(bug("[Kernel:%03u] %s: Initialising APIC...\n", cpuNo, __func__));
    core_APIC_Init(apicData, cpuNo);

    D(
        bug("[Kernel:%03u] %s: Initialising Scheduler...\n", cpuNo, __func__);
        bug("[Kernel:%03u] %s:        Enabling Exec Interrupts...\n", cpuNo, __func__);
    )

    /* Let the system know this CPU is available .. */
    KrnGetCPUMask(cpuNo, PrivExecBase(SysBase)->CPUMask);

    /* We now start up the interrupts */
    Permit();
    Enable();

    D(bug("[Kernel:%03u] %s:        Creating Idle Task ...\n", cpuNo, __func__));

    Exec_X86CreateIdleTask(SysBase);

    D(bug("[Kernel:%03u] %s: Done\n", cpuNo, __func__));
}

/*
 * Has this CPU been started? Only then can an interrupt be sent to it: a
 * core that never came up is still counted by KrnGetCPUCount(). A CPU
 * marks itself in exec's mask when its local APIC is set up and it is
 * about to turn its interrupts on (cpu_BootStrap).
 */
BOOL cpu_IsOnline(cpuid_t cpuNo)
{
    if (cpuNo == 0)
        return TRUE;

    return core_APIC_CPUInMask(cpuNo, PrivExecBase(SysBase)->CPUMask);
}
#endif
