/*
    Copyright (C) 2017-2026, The AROS Development Team. All rights reserved.

    x86 atomic steps for the shared kernel spinlock implementation.
*/

#define SPINLOCK_BUSY_FOR_READ  (SPINLOCKF_WRITE | SPINLOCKF_UPDATING)

static inline BOOL krnSpinTryWrite(spinlock_t *lock)
{
    return compare_and_exchange_long((ULONG *)&lock->lock, SPINLOCK_UNLOCKED, SPINLOCKF_WRITE, NULL) ? TRUE : FALSE;
}

/*
 * One compare and exchange on the whole word. The word is never left in an
 * intermediate state, so a reader that is switched out here cannot keep the
 * other users of the lock waiting until it runs again.
 */
static inline BOOL krnSpinTryRead(spinlock_t *lock)
{
    ULONG old = lock->lock;

    for (;;)
    {
        ULONG found;

        if (old & SPINLOCK_BUSY_FOR_READ)
            return FALSE;
        if (compare_and_exchange_long((ULONG *)&lock->lock, old, old + 1, &found))
            return TRUE;
        /* Another reader came or went; try again with what is there now */
        old = found;
    }
}

static inline void krnSpinReleaseWrite(spinlock_t *lock)
{
    compare_and_exchange_long((ULONG *)&lock->lock, SPINLOCKF_WRITE, SPINLOCK_UNLOCKED, NULL);
}

static inline void krnSpinReleaseRead(spinlock_t *lock)
{
    ULONG old = lock->lock;

    for (;;)
    {
        ULONG found;

        /* Not held for reading: leave it alone */
        if ((old & SPINLOCK_BUSY_FOR_READ) || !(old & 0x00ffffff))
            return;
        if (compare_and_exchange_long((ULONG *)&lock->lock, old, old - 1, &found))
            return;
        old = found;
    }
}

static inline void krnSpinPause(void)
{
    asm volatile("pause");
}
