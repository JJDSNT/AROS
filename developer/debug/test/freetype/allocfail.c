/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: freetype2.library must survive a lack of memory.

    allocfail FONT [ALIGN|HUGE|EACH]

    ALIGN: blocks of the library are aligned for a pointer.
    HUGE:  a request that cannot be met gives NULL.
    EACH:  a font is opened and drawn again and again; each time another
           AllocPooled() of this task is refused. FreeType has to return an
           error or finish, and must delete every pool it makes.
    Without a word all three are done. Returns 0 if all is well.
*/

#include <exec/memory.h>
#include <dos/dos.h>
#include <aros/libcall.h>

#include <proto/exec.h>
#include <proto/dos.h>

#include <ft2build.h>
#include FT_FREETYPE_H

#include <stdio.h>
#include <string.h>

#define LVO_CREATEPOOL  116
#define LVO_DELETEPOOL  117
#define LVO_ALLOCPOOLED 118
#define GLYPHS          "Ag%"

static struct Task *self;
static ULONG        calls, refuse; /* refuse == 0: count only */
static LONG         pools;         /* made and not deleted yet */
static APTR         original, original_create, original_delete;

static AROS_LH2(APTR, RefusingAllocPooled,
    AROS_LHA(APTR, pool, A0),
    AROS_LHA(IPTR, size, D0),
    struct ExecBase *, SysBase, LVO_ALLOCPOOLED, Exec)
{
    AROS_LIBFUNC_INIT

    if (FindTask(NULL) == self && ++calls == refuse)
        return NULL;
    return AROS_CALL2(APTR, original,
        AROS_LCA(APTR, pool, A0),
        AROS_LCA(IPTR, size, D0),
        struct ExecBase *, SysBase);

    AROS_LIBFUNC_EXIT;
}

static AROS_LH3(APTR, CountingCreatePool,
    AROS_LHA(ULONG, requirements, D0),
    AROS_LHA(IPTR, puddle, D1),
    AROS_LHA(IPTR, threshold, D2),
    struct ExecBase *, SysBase, LVO_CREATEPOOL, Exec)
{
    AROS_LIBFUNC_INIT

    APTR pool = AROS_CALL3(APTR, original_create,
        AROS_LCA(ULONG, requirements, D0),
        AROS_LCA(IPTR, puddle, D1),
        AROS_LCA(IPTR, threshold, D2),
        struct ExecBase *, SysBase);

    if (pool && FindTask(NULL) == self)
        pools++;
    return pool;

    AROS_LIBFUNC_EXIT;
}

static AROS_LH1(void, CountingDeletePool,
    AROS_LHA(APTR, pool, A0),
    struct ExecBase *, SysBase, LVO_DELETEPOOL, Exec)
{
    AROS_LIBFUNC_INIT

    if (pool && FindTask(NULL) == self)
        pools--;
    AROS_CALL1NR(void, original_delete,
        AROS_LCA(APTR, pool, A0),
        struct ExecBase *, SysBase);

    AROS_LIBFUNC_EXIT;
}

static APTR Patch(LONG vector, APTR function)
{
    return SetFunction((struct Library *)SysBase, -vector * LIB_VECTSIZE, function);
}

static FT_Error UseFont(const FT_Byte *font, FT_Long length)
{
    FT_Library  library;
    FT_Face     face;
    FT_Error    error;

    if ((error = FT_Init_FreeType(&library)))
        return error;
    if (!(error = FT_New_Memory_Face(library, font, length, 0, &face)))
    {
        const char *c;

        error = FT_Set_Pixel_Sizes(face, 0, 24);
        for (c = GLYPHS; *c && !error; c++)
            error = FT_Load_Char(face, *c, FT_LOAD_RENDER);
        FT_Done_Face(face);
    }
    FT_Done_FreeType(library);
    return error;
}

static int TestAlign(FT_Memory memory)
{
    FT_ULong size;
    int      bad = 0;

    for (size = 1; size <= 256; size++)
    {
        void *block = memory->alloc(memory, size);

        if (!block || ((IPTR)block & (sizeof(void *) - 1)))
            bad++;
        if (block)
            memory->free(memory, block);
    }
    printf("%s ALIGN: %d of 256 blocks missing or not aligned to %d\n",
        bad ? "FAIL" : "PASS", bad, (int)sizeof(void *));
    return bad != 0;
}

static int TestHuge(FT_Memory memory)
{
    static const char mark[] = "kept";
    long  huge = (long)(~0UL >> 2);
    char *block, *more;
    int   bad;

    printf("HUGE: asking for %ld bytes\n", huge);
    fflush(stdout);
    if ((block = memory->alloc(memory, huge)))
        memory->free(memory, block);
    bad = block != NULL;

    if ((block = memory->alloc(memory, sizeof(mark))))
    {
        memcpy(block, mark, sizeof(mark));
        more = memory->realloc(memory, sizeof(mark), huge, block);
        if (more)
            bad = 1, block = more;
        else if (memcmp(block, mark, sizeof(mark)))
            bad = 1; /* a refused realloc leaves the old block alone */
        memory->free(memory, block);
    }
    else
        bad = 1;
    printf("%s HUGE\n", bad ? "FAIL" : "PASS");
    return bad;
}

static int TestEach(const FT_Byte *font, FT_Long length)
{
    ULONG    n, total, errors = 0;
    FT_Error error;
    int      bad;

    self   = FindTask(NULL);
    refuse = calls = pools = 0;
    original_create = Patch(LVO_CREATEPOOL, AROS_SLIB_ENTRY(CountingCreatePool, Exec, LVO_CREATEPOOL));
    original_delete = Patch(LVO_DELETEPOOL, AROS_SLIB_ENTRY(CountingDeletePool, Exec, LVO_DELETEPOOL));
    original = Patch(LVO_ALLOCPOOLED, AROS_SLIB_ENTRY(RefusingAllocPooled, Exec, LVO_ALLOCPOOLED));
    error = UseFont(font, length);
    total = calls;
    for (n = 1; n <= total && !error; n++)
    {
        calls  = 0;
        refuse = n;
        if (UseFont(font, length))
            errors++;
    }
    refuse = 0;
    Patch(LVO_ALLOCPOOLED, original);
    Patch(LVO_DELETEPOOL, original_delete);
    Patch(LVO_CREATEPOOL, original_create);

    bad = error || !total || !errors || pools;
    printf("%s EACH: %lu allocations, each refused once: %lu errors returned, %ld pools left\n",
        bad ? "FAIL" : "PASS", (unsigned long)total, (unsigned long)errors, (long)pools);
    return bad;
}

int main(int argc, char **argv)
{
    const char *what = argc > 2 ? argv[2] : NULL;
    BPTR        file;
    FT_Byte    *font = NULL;
    FT_Library  library;
    FT_Face     face;
    long        length = 0;
    int         bad = 0;

    if (argc < 2 || !(file = Open((CONST_STRPTR)argv[1], MODE_OLDFILE)))
    {
        printf("usage: allocfail FONT [ALIGN|HUGE|EACH]\n");
        return RETURN_FAIL;
    }
    if (Seek(file, 0, OFFSET_END) >= 0 && (length = Seek(file, 0, OFFSET_BEGINNING)) > 0 &&
        (font = AllocVec(length, MEMF_ANY)) && Read(file, font, length) != length)
    {
        FreeVec(font);
        font = NULL;
    }
    Close(file);
    if (!font)
        return RETURN_FAIL;

    if (!FT_Init_FreeType(&library))
    {
        if (!FT_New_Memory_Face(library, font, length, 0, &face))
        {
            if (!what || !strcmp(what, "ALIGN"))
                bad |= TestAlign(face->memory);
            if (!what || !strcmp(what, "HUGE"))
                bad |= TestHuge(face->memory);
            FT_Done_Face(face);
        }
        else
            bad = 1;
        FT_Done_FreeType(library);
    }
    else
        bad = 1;
    if (!what || !strcmp(what, "EACH"))
        bad |= TestEach(font, length);

    FreeVec(font);
    return bad ? RETURN_ERROR : RETURN_OK;
}
