/*
    Copyright (C) 1995-2026, The AROS Development Team. All rights reserved.

    Desc: CacheClearE() - Clear the caches with extended control.
*/

#include <exec/types.h>
#include <exec/execbase.h>
#include <aros/libcall.h>

#include <defines/exec_LVO.h>

extern void AROS_SLIB_ENTRY(CacheClearE_00,Exec,LVOCacheClearE)(void);
extern void AROS_SLIB_ENTRY(CacheClearE_20,Exec,LVOCacheClearE)(void);
extern void AROS_SLIB_ENTRY(CacheClearE_4060,Exec,LVOCacheClearE)(void);

#include <proto/exec.h>

/* See rom/exec/cachecleare.c for documentation */

#ifdef __EMU68__

/*
 * Cache maintenance a page at a time, because under a JIT the unit of cost is
 * the *instruction*, not the cache line.
 *
 * Emu68 ends the translation block after every cache instruction -- "Cache is
 * context synchronizing. Break up here!" in src/M68k_LINEF.c -- so each CPUSH
 * the guest executes forces a re-entry into the dispatcher. A line-at-a-time
 * loop is therefore pathological here in a way it would not be on real
 * hardware: it costs one translation break per 16 bytes.
 *
 * CPUSHP is one instruction, one break, and Emu68 loops dc civac across the
 * whole 4KB internally using the host's real line size -- which also sidesteps
 * the guest not being able to read CTR_EL0 to find out what that size is. A
 * typical USB transfer is one instruction instead of thirty-two.
 *
 * Flushing whole pages touches lines the caller did not ask about. That is
 * harmless: a clean-and-invalidate of an uninvolved line costs a writeback and
 * a refetch, never correctness.
 *
 * Measured: a 16-byte CPUSHL loop cost about eleven seconds of boot time
 * against this.
 */
#define EMU68_DCACHE_PAGE       4096

/*
 * Above this, one set/way walk beats a page loop.
 */
#define EMU68_DCACHE_ALL_BYTES  65536

#endif

AROS_LH3(void, CacheClearE,
    AROS_LHA(APTR, address, A0),
    AROS_LHA(ULONG, length, D0),
    AROS_LHA(ULONG, caches, D1),
    struct ExecBase *, SysBase, 107, Exec)
{
    AROS_LIBFUNC_INIT

    void (*func)();

#ifdef __EMU68__
    /*
     * Emu68 has no m68k caches, but it has the ARM's.
     *
     * Guest loads and stores are translated to ordinary AArch64 loads and
     * stores, so they sit in the host's data cache like anyone else's, and a
     * bus master that is not the CPU -- the USB OTG core, the VideoCore, any
     * DMA engine -- does not see that cache. The two halves below are therefore
     * not symmetric, and only the first is about the JIT:
     *
     *   CACRF_ClearI is a *translation* question. Emu68 recognises CINVA IC and
     *   discards translated m68k code, which is what self-modifying code and
     *   SetFunction() need. The range is deliberately ignored: what has to be
     *   thrown away is indexed by m68k PC, not by the address written.
     *
     *   CACRF_ClearD and CACRF_InvalidateD are a *coherency* question, and
     *   there the range is the whole point. Emu68 translates the 68040 CPUSH
     *   instructions into real maintenance -- dsb sy, a dc civac loop across
     *   the page for CPUSHP, and the full CLIDR/CSSELR set/way walk for CPUSHA
     *   (src/M68k_LINEF.c, the CPUSH branch, where opcode bit 0x40 selects the
     *   data cache).
     *
     * Until 2026-08-14 this function did the first and returned, reasoning that
     * "there is no physical m68k data cache to manage". There is not. There is
     * an ARM one, and every DMA buffer on this machine went through it
     * unflushed. See AI_context/issues/ISSUE-0019.md.
     *
     * This is the only place that needs fixing, because on 68040 every caller
     * arrives here: CachePreDMA_40 and CachePostDMA_40 in cachepredma_.S and
     * cachepostdma_.S both end in `jsr -0x282(%a6)`, which is this vector.
     *
     * That is also why both flags clean *and* invalidate rather than one doing
     * each. Those two callers pass CACRF_ClearD for the post-DMA direction as
     * well as the pre-DMA one, so a CACRF_ClearD that only wrote back would
     * leave the CPU reading its own stale copy of what the device just wrote --
     * silently, and only on real hardware. CINV alone would be marginally
     * cheaper for CACRF_InvalidateD and would discard a dirty line, losing a
     * write the guest believes it made. Clean-and-invalidate is correct for
     * every case any caller actually asks for.
     *
     * CPUSH is privileged on a real 68040. Emu68 does not check -- EMIT_lineF()
     * dispatches on the opcode with no supervisor gate -- which is why this runs
     * wherever the caller happens to be. Do not copy the idiom to a target with
     * a real 68040.
     */
    if (caches & CACRF_ClearI)
        __asm__ volatile(".word 0xf498" ::: "memory");   /* CINVA IC */

    if (caches & (CACRF_ClearD | CACRF_InvalidateD))
    {
        /* $FFFFFFFF is the documented "all addresses". */
        if (length == 0xFFFFFFFFUL || length > EMU68_DCACHE_ALL_BYTES)
        {
            __asm__ volatile("cpusha %%dc" ::: "memory");
        }
        else if (length != 0)
        {
            IPTR       p   = (IPTR)address & ~(IPTR)(EMU68_DCACHE_PAGE - 1);
            const IPTR end = (IPTR)address + length;

            do
            {
                __asm__ volatile("cpushp %%dc,(%0)" :: "a"(p) : "memory");
                p += EMU68_DCACHE_PAGE;
            } while (p < end);
        }
    }

    return;
#endif

    if (SysBase->LibNode.lib_OpenCnt == 0)
        return;

    Disable();
    if (SysBase->AttnFlags & AFF_68060) {
        /* 68060 support */
        func = AROS_SLIB_ENTRY(CacheClearE_4060, Exec, LVOCacheClearE);
    } else if (SysBase->AttnFlags & AFF_68040) {
        /* 68040 support */
        func = AROS_SLIB_ENTRY(CacheClearE_4060, Exec, LVOCacheClearE);
    } else if (SysBase->AttnFlags & AFF_68020) {
        /* 68020 support */
        func = AROS_SLIB_ENTRY(CacheClearE_20, Exec, LVOCacheClearE);
    } else {
        /* Everybody else (68000, 68010) */
        func = AROS_SLIB_ENTRY(CacheClearE_00, Exec, LVOCacheClearE);
    }
    SetFunction((struct Library *)SysBase, -LVOCacheClearE * LIB_VECTSIZE, func);
    Enable();

    /* Invoke through the patched library vector so the library base is passed
     * in A6. A direct call (bare func() or AROS_UFC) lets the compiler
     * (GCC 16) allocate the function pointer into A6, clobbering SysBase; the
     * assembler routine then runs 'jmp Supervisor(A6)' through a garbage
     * vector and the machine traps. */
    CacheClearE(address, length, caches);

    AROS_LIBFUNC_EXIT
} /* CacheClearE */

