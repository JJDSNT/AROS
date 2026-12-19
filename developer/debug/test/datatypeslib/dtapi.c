/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: calls of datatypes.library that failed in a wrong way.

    dtapi REFUSE  the reason a class gives for refusing reaches IoErr()
    dtapi TYPE    so does the reason why no type was found
    dtapi PRINT   PrintDTObjectA() prints, and can print a second time
    dtapi LIST    counts the types in the list, which may be empty

    Without a word the first three are done; LIST needs a system prepared for
    it: without files in DEVS:DataTypes there must be no crash and 0 types.
    Returns 0 if all is well.
*/

#include <exec/memory.h>
#include <exec/errors.h>
#include <dos/dos.h>
#include <intuition/classes.h>
#include <intuition/gadgetclass.h>
#include <datatypes/datatypes.h>
#include <datatypes/datatypesclass.h>
#include <devices/printer.h>
#include <aros/libcall.h>

#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/intuition.h>
#include <proto/datatypes.h>

#include <stdio.h>
#include <string.h>

#define REASON   ERROR_DISK_WRITE_PROTECTED /* nothing here gives it by chance */
#define TEXTFILE "T:dtapi.txt"
#define TEXT     "printed by dtapi\n"

/* ---- a class that refuses every object ---- */

static Class *refusing;

static AROS_UFH3(IPTR, Refuse,
    AROS_UFHA(Class *, cl, A0),
    AROS_UFHA(Object *, o, A2),
    AROS_UFHA(Msg, msg, A1))
{
    AROS_USERFUNC_INIT

    if (msg->MethodID == OM_NEW)
    {
        SetIoErr(REASON);
        return 0;
    }
    return DoSuperMethodA(cl, o, msg);

    AROS_USERFUNC_EXIT;
}

static AROS_LH1(struct Library *, RefuseOpen,
    AROS_LHA(ULONG, version, D0),
    struct Library *, base, 1, Refuse)
{
    AROS_LIBFUNC_INIT

    (void)version;
    base->lib_OpenCnt++;
    return base;

    AROS_LIBFUNC_EXIT;
}

static AROS_LH0(BPTR, RefuseClose, struct Library *, base, 2, Refuse)
{
    AROS_LIBFUNC_INIT

    base->lib_OpenCnt--;
    return BNULL;

    AROS_LIBFUNC_EXIT;
}

static AROS_LH0(Class *, RefuseEngine, struct Library *, base, 5, Refuse)
{
    AROS_LIBFUNC_INIT

    (void)base;
    return refusing;

    AROS_LIBFUNC_EXIT;
}

static int TestRefuse(void)
{
    APTR vectors[] =
    {
        AROS_SLIB_ENTRY(RefuseOpen, Refuse, 1),
        AROS_SLIB_ENTRY(RefuseClose, Refuse, 2),
        NULL, NULL,
        AROS_SLIB_ENTRY(RefuseEngine, Refuse, 5),
        (APTR)-1
    };
    static struct DataTypeHeader header;
    static struct DataType       type;
    struct Library *library = MakeLibrary(vectors, NULL, NULL, sizeof(struct Library), BNULL);
    int bad = 1;

    refusing = MakeClass(NULL, ROOTCLASS, NULL, 0, 0);
    if (library && refusing)
    {
        const Object *object;
        LONG          error;

        refusing->cl_Dispatcher.h_Entry = (APTR)AROS_ASMSYMNAME(Refuse);
        library->lib_Node.ln_Type = NT_LIBRARY;
        library->lib_Node.ln_Name = "dtapirefuse.datatype";
        library->lib_Version      = 1;
        AddLibrary(library);
        header.dth_BaseName = (STRPTR)"dtapirefuse";
        type.dtn_Header     = &header;

        SetIoErr(0);
        object = NewDTObject((APTR)"none", DTA_SourceType, DTST_RAM, DTA_DataType, &type, TAG_DONE);
        error  = IoErr();
        bad    = object != NULL || error != REASON;
        printf("%s REFUSE: object %s, IoErr() %ld, expected %ld\n", bad ? "FAIL" : "PASS",
            object ? "made" : "refused", (long)error, (long)REASON);
        Remove(&library->lib_Node);
    }
    if (refusing)
        FreeClass(refusing);
    if (library)
        FreeMem((char *)library - library->lib_NegSize, library->lib_NegSize + library->lib_PosSize);
    return bad;
}

static int TestType(void)
{
    const Object *object;
    LONG          error;
    int           bad;

    SetIoErr(0); /* a source no version of the library can identify */
    object = NewDTObject((APTR)"none", DTA_SourceType, 99, DTA_Handle, 1, TAG_DONE);
    error  = IoErr();
    bad    = object != NULL || error != ERROR_NOT_IMPLEMENTED;
    printf("%s TYPE: object %s, IoErr() %ld, expected %ld\n", bad ? "FAIL" : "PASS",
        object ? "made" : "refused", (long)error, (long)ERROR_NOT_IMPLEMENTED);
    return bad;
}

/* ---- a printer that keeps what is written ---- */

static char           printed[1024];
static volatile ULONG length;

static AROS_LH1(void, KeepBeginIO,
    AROS_LHA(struct IOStdReq *, io, A1),
    struct Library *, base, 5, Keep)
{
    AROS_LIBFUNC_INIT

    (void)base;
    io->io_Error = io->io_Command == CMD_WRITE ? 0 : IOERR_NOCMD;
    if (!io->io_Error && io->io_Length <= sizeof(printed) - length)
    {
        CopyMem(io->io_Data, printed + length, io->io_Length);
        length += io->io_Length;
    }
    io->io_Message.mn_Node.ln_Type = NT_MESSAGE;
    if (!(io->io_Flags & IOF_QUICK))
        ReplyMsg(&io->io_Message);

    AROS_LIBFUNC_EXIT;
}

static AROS_LH1(LONG, KeepAbortIO,
    AROS_LHA(struct IOStdReq *, io, A1),
    struct Library *, base, 6, Keep)
{
    AROS_LIBFUNC_INIT

    (void)io;
    (void)base;
    return IOERR_NOCMD;

    AROS_LIBFUNC_EXIT;
}

static int PrintOnce(Object *object, struct Window *window, union printerIO *io, int round)
{
    const struct DTSpecialInfo *info = (const struct DTSpecialInfo *)((struct Gadget *)object)->SpecialInfo;
    struct dtPrint msg;
    ULONG started;
    int   i, found;

    msg.MethodID     = DTM_PRINT;
    msg.dtp_GInfo    = NULL;
    msg.dtp_PIO      = io;
    msg.dtp_AttrList = NULL;
    length  = 0;
    started = PrintDTObjectA(object, window, NULL, &msg);
    for (i = 0; started && i < 500 && (info->si_Flags & DTSIF_PRINTING); i++)
        Delay(2);
    found = length >= 7 && !memcmp(printed, TEXT, 7);
    printf("%s PRINT %d: %s, %ld bytes written, %s\n",
        started && found && !(info->si_Flags & DTSIF_PRINTING) ? "PASS" : "FAIL", round,
        started ? "started" : "not started", (long)length,
        info->si_Flags & DTSIF_PRINTING ? "never ended" : "ended");
    fflush(stdout);
    return !started || !found || (info->si_Flags & DTSIF_PRINTING);
}

static int TestPrint(void)
{
    APTR vectors[] =
    {
        NULL, NULL, NULL, NULL,
        AROS_SLIB_ENTRY(KeepBeginIO, Keep, 5),
        AROS_SLIB_ENTRY(KeepAbortIO, Keep, 6),
        (APTR)-1
    };
    struct Library  *device = MakeLibrary(vectors, NULL, NULL, sizeof(struct Device), BNULL);
    struct MsgPort  *port = CreateMsgPort();
    union printerIO *io = port ? (union printerIO *)CreateIORequest(port, sizeof(*io)) : NULL;
    struct Window   *window = OpenWindowTags(NULL, WA_Width, 340, WA_Height, 150,
        WA_Title, (IPTR)"dtapi", WA_IDCMP, 0, TAG_DONE);
    Object *object = NULL;
    BPTR    file;
    int     bad = 1;

    if ((file = Open(TEXTFILE, MODE_NEWFILE)))
    {
        Write(file, TEXT, sizeof(TEXT) - 1);
        Close(file);
        object = NewDTObject((APTR)TEXTFILE, DTA_GroupID, GID_TEXT,
            GA_Left, 10, GA_Top, 30, GA_Width, 300, GA_Height, 100, TAG_DONE);
    }
    if (device && io && object && window)
    {
        const struct DTSpecialInfo *info = (const struct DTSpecialInfo *)((struct Gadget *)object)->SpecialInfo;
        int i;

        io->ios.io_Device = (struct Device *)device;
        AddDTObject(window, NULL, object, -1);
        RefreshDTObjects(object, window, NULL, TAG_DONE);
        Delay(10); /* the layout starts on a process of its own */
        for (i = 0; i < 500 && (info->si_Flags & DTSIF_LAYOUT); i++)
            Delay(2);
        bad  = PrintOnce(object, window, io, 1);
        bad |= PrintOnce(object, window, io, 2);
        RemoveDTObject(window, object);
    }
    else
        printf("FAIL PRINT: no object to print\n");
    if (window)
        CloseWindow(window);
    if (object)
        DisposeDTObject(object);
    DeleteFile(TEXTFILE);
    DeleteIORequest((struct IORequest *)io);
    DeleteMsgPort(port);
    if (device)
        FreeMem((char *)device - device->lib_NegSize, device->lib_NegSize + device->lib_PosSize);
    return bad;
}

static int TestList(void)
{
    struct DataType *type = NULL, *next;
    ULONG count = 0;

    while ((next = ObtainDataType(DTST_RAM, NULL, DTA_DataType, type, TAG_DONE)))
    {
        if (type)
            ReleaseDataType(type);
        type = next;
        count++;
    }
    if (type)
        ReleaseDataType(type);
    printf("LIST: %lu types\n", (unsigned long)count);
    return 0;
}

int main(int argc, char **argv)
{
    const char *what = argc > 1 ? argv[1] : NULL;
    int bad = 0;

    if (!what || !strcmp(what, "REFUSE"))
        bad |= TestRefuse();
    if (!what || !strcmp(what, "TYPE"))
        bad |= TestType();
    fflush(stdout);
    if (!what || !strcmp(what, "PRINT"))
        bad |= TestPrint();
    if (what && !strcmp(what, "LIST"))
        bad |= TestList();
    return bad ? RETURN_ERROR : RETURN_OK;
}
