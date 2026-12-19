#ifndef HOSTED_EXEC_STATE_H
#define HOSTED_EXEC_STATE_H
/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
*/

/* Private Linux x86_64 bootstrap/kernel state for a secondary Exec CPU. */
struct Task;

struct HostedExecState
{
    struct Task *ThisTask;
    unsigned short Quantum;
    unsigned short Elapsed;
    unsigned short SysFlags;
    signed char IDNestCnt;
    signed char TDNestCnt;
};

#endif
