/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
*/

#include <proto/exec.h>

#include "camd_intern.h"

/*****************************************************************************

    NAME */

	AROS_LH1(BOOL, RemoveMidiDevice,

/*  SYNOPSIS */
	AROS_LHA(struct MidiDeviceData *, mididevicedata, A0),

/*  LOCATION */
	struct CamdBase *, CamdBase, 47, Camd)

/*  FUNCTION
		Removes a driver added with AddMidiDevice(). Open ports are closed,
		its driver nodes leave the clusters, and Expunge() is called. Client
		links remain and may wait for a driver of the same name to return.

    INPUTS
		mididevicedata - the same pointer passed to AddMidiDevice().

    RESULT
		TRUE if the in-memory driver was removed, FALSE if it was not
		registered by AddMidiDevice().

    NOTES
		New in V43. ClosePort() must stop all callbacks into CAMD before it
		returns. The driver structure and code may be released after this
		function returns TRUE.

		A driver loaded from DEVS:Midi cannot be removed with this call.
		Call from a task, not from an interrupt.

    EXAMPLE

    BUGS

    SEE ALSO
		AddMidiDevice()

    INTERNALS

*****************************************************************************/
{
    AROS_LIBFUNC_INIT

	struct Drivers *driver,*previous=NULL;

	if(mididevicedata==NULL) return FALSE;

	ObtainSemaphore(&CB(CamdBase)->DriverScanSemaphore);
	ObtainSemaphore(CB(CamdBase)->CLSemaphore);
	for(driver=CB(CamdBase)->drivers;driver;driver=driver->next){
		if(driver->mididevicedata==mididevicedata) break;
		previous=driver;
	}
	if(driver==NULL || !driver->inMemory){
		ReleaseSemaphore(CB(CamdBase)->CLSemaphore);
		ReleaseSemaphore(&CB(CamdBase)->DriverScanSemaphore);
		return FALSE;
	}

	if(previous!=NULL) previous->next=driver->next;
	else CB(CamdBase)->drivers=driver->next;
	DetachDriverData(driver,CamdBase);
	ReleaseSemaphore(CB(CamdBase)->CLSemaphore);

	FreeDriverData(driver,CamdBase);
	if(mididevicedata->Expunge!=NULL) (*mididevicedata->Expunge)();
	FreeMem(driver,sizeof(struct Drivers));
	ReleaseSemaphore(&CB(CamdBase)->DriverScanSemaphore);
	return TRUE;

    AROS_LIBFUNC_EXIT
}
