#ifndef KERNEL_SPINLOCK_H_
#define KERNEL_SPINLOCK_H_

/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
*/

#include <aros/types/spinlock_s.h>

#ifdef AROS_LINUX_HOSTED_IPI
#include <asm/cpu.h>
#include <kernel_cpumask.h>

#define KRN_SPINLOCK_ATOMICS
#define krnSpinEnabled() (core_HostedAffinityCapacity() != 0)
#define krnSpinIsSuper() core_HostedSpinIsSuper()
#define krnSpinThisTask() core_HostedSpinThisTask()

BOOL core_HostedSpinIsSuper(void);
struct Task *core_HostedSpinThisTask(void);

#include <kernel_x86_spinlock.inc>
#endif

#endif
