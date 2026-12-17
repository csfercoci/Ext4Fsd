/*
 * COPYRIGHT:        See COPYRIGHT.TXT
 * PROJECT:          Ext2 File System Driver for WinNT/2K/XP
 * FILE:             shutdown.c
 * PROGRAMMER:       Matt Wu <mattwu@163.com>
 * HOMEPAGE:         http://www.ext2fsd.com
 * UPDATE HISTORY:
 */

/* INCLUDES *****************************************************************/

#include "ext2fs.h"

/* GLOBALS ***************************************************************/

extern PEXT2_GLOBAL Ext2Global;

/* DEFINITIONS *************************************************************/

#ifdef ALLOC_PRAGMA
#pragma alloc_text(PAGE, Ext2ShutDown)
#endif

NTSTATUS
Ext2ShutDown (IN PEXT2_IRP_CONTEXT IrpContext)
{
    NTSTATUS                Status;
    NTSTATUS                VolumeStatus;
    PEXT2_VCB               Vcb;
    PLIST_ENTRY             ListEntry;

    BOOLEAN                 GlobalResourceAcquired = FALSE;

    __try {

        Status = STATUS_SUCCESS;

        ASSERT(IrpContext);
        ASSERT((IrpContext->Identifier.Type == EXT2ICX) &&
               (IrpContext->Identifier.Size == sizeof(EXT2_IRP_CONTEXT)));

        if (!ExAcquireResourceExclusiveLite(
                    &Ext2Global->Resource,
                    IsFlagOn(IrpContext->Flags, IRP_CONTEXT_FLAG_WAIT) )) {
            Status = STATUS_PENDING;
            __leave;
        }

        GlobalResourceAcquired = TRUE;

        for (ListEntry = Ext2Global->VcbList.Flink;
                ListEntry != &(Ext2Global->VcbList);
                ListEntry = ListEntry->Flink ) {

            Vcb = CONTAINING_RECORD(ListEntry, EXT2_VCB, Next);

            if (ExAcquireResourceExclusiveLite(&Vcb->MainResource, TRUE)) {
                if (IsMounted(Vcb)) {
                    /* Preserve the first error, but still notify the lower
                     * device: failing this IRP cannot stop system shutdown. */
                    VolumeStatus = Ext2FlushFiles(IrpContext, Vcb, TRUE);
                    if (NT_SUCCESS(Status) && !NT_SUCCESS(VolumeStatus))
                        Status = VolumeStatus;
                    if (NT_SUCCESS(VolumeStatus)) {
                        VolumeStatus = Ext2FlushVolume(IrpContext, Vcb, TRUE);
                        if (NT_SUCCESS(Status) && !NT_SUCCESS(VolumeStatus))
                            Status = VolumeStatus;
                    }
                    /* Even if the filesystem flush failed, persist writes
                     * already submitted before notifying the lower device.
                     * This does not make the failed filesystem flush durable. */
                    VolumeStatus = Ext2DiskFlushBuffers(Vcb);
                    if (NT_SUCCESS(Status) && !NT_SUCCESS(VolumeStatus))
                        Status = VolumeStatus;
                    VolumeStatus = Ext2DiskShutDown(Vcb);
                    if (NT_SUCCESS(Status) && !NT_SUCCESS(VolumeStatus))
                        Status = VolumeStatus;
                }
                ExReleaseResourceLite(&Vcb->MainResource);
            }
        }

    } __finally {

        if (GlobalResourceAcquired) {
            ExReleaseResourceLite(&Ext2Global->Resource);
        }

        if (!IrpContext->ExceptionInProgress) {
            if (Status == STATUS_PENDING) {
                if (!NT_SUCCESS(Ext2QueueRequest(IrpContext))) {
                    Ext2CompleteIrpContext(IrpContext, STATUS_INSUFFICIENT_RESOURCES);
                }
            } else {
                Ext2CompleteIrpContext(IrpContext, Status);
            }
        }
    }

    return Status;
}
