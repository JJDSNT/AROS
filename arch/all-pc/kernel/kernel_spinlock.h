#ifndef KERNEL_SPINLOCK_H_
#define KERNEL_SPINLOCK_H_
/*
    Copyright (C) 2017-2026, The AROS Development Team. All rights reserved.

    Desc: Atomic steps of the kernel spinlock, x86 version.
          See rom/kernel/kernel_spinlock.h for what each one must do.
*/

#include <asm/cpu.h>
#include <aros/types/spinlock_s.h>

#define KRN_SPINLOCK_ATOMICS

/* The task running on this CPU */
#if defined(__AROSEXEC_SMP__)
#include "kernel_intern.h"
#include "tls.h"
#define krnSpinThisTask()       TLS_GET(Sched.RunningTask)
#else
#define krnSpinThisTask()       (SysBase->ThisTask)
#endif

#include <kernel_x86_spinlock.inc>

#endif /* KERNEL_SPINLOCK_H_ */
