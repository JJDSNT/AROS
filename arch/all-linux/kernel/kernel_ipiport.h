#ifndef KERNEL_IPIPORT_H_
#define KERNEL_IPIPORT_H_
/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
*/

#ifdef AROS_LINUX_HOSTED_IPI
#define KRN_IPICALL
#define KRN_IPICALL_STATIC
#define KRN_IPICALL_ADMISSION
#define KRN_IPICALL_MAXCPUS 2
#define KRN_IPIF_CALL 1U

ULONG krnIPIPortThisCPU(void);
void krnIPIPortRaise(ULONG cpu, ULONG bits);
ULONG krnIPIPortIntrDisable(void);
void krnIPIPortIntrRestore(ULONG flags);
BOOL krnIPIPortCanServe(void);
void krnIPIPortServe(void);
BOOL krnIPIPortAcquireTarget(ULONG cpu);
void krnIPIPortReleaseTarget(ULONG cpu);

#define krnIPIPortPause() asm volatile("pause")
#endif

#endif
