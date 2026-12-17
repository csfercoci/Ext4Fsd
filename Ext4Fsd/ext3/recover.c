/*
 * COPYRIGHT:        See COPYRIGHT.TXT
 * PROJECT:          Ext2 File System Driver for WinNT/2K/XP
 * FILE:             recover.c
 * PROGRAMMER:       Matt Wu <mattwu@163.com>
 * HOMEPAGE:         http://www.ext2fsd.com
 * UPDATE HISTORY:
 */

/* INCLUDES *****************************************************************/

#include <ext2fs.h>
#include <linux/jbd2.h>
#include "linux/ext4_jbd2.h"

/* GLOBALS ***************************************************************/

extern PEXT2_GLOBAL Ext2Global;

/* DEFINITIONS *************************************************************/

#ifdef ALLOC_PRAGMA
#pragma alloc_text(PAGE, Ext2LoadInternalJournal)
#pragma alloc_text(PAGE, Ext2CheckJournal)
#pragma alloc_text(PAGE, Ext2RecoverJournal)
#endif

PEXT2_MCB
Ext2LoadInternalJournal(
    PEXT2_VCB         Vcb,
    ULONG             jNo
)
{
    PEXT2_MCB   Jcb = NULL;

    Jcb = Ext2AllocateMcb(Vcb, NULL, NULL, 0);
    if (!Jcb) {
        goto errorout;
    }

    Jcb->Inode.i_ino = jNo;
    Jcb->Inode.i_sb = &Vcb->sb;
    if (!Ext2LoadInode(Vcb, &Jcb->Inode)) {
        Ext2FreeMcb(Vcb, Jcb);
        Jcb = NULL;
        goto errorout;
    }

errorout:

    return Jcb;
}

INT
Ext2CheckJournal(
    PEXT2_VCB          Vcb,
    PULONG             jNo
)
{
    struct ext3_super_block* esb = NULL;

    /* check ext3 super block */
    esb = (struct ext3_super_block *)Vcb->SuperBlock;
    if (IsFlagOn(esb->s_feature_incompat,
                 EXT3_FEATURE_INCOMPAT_RECOVER)) {
        SetLongFlag(Vcb->Flags, VCB_JOURNAL_RECOVER);
    }

    /* must stop here if volume is read-only */
    if (IsVcbReadOnly(Vcb)) {
        goto errorout;
    }

    /* journal is external ? */
    if (esb->s_journal_inum == 0) {
        goto errorout;
    }

    /* oops: volume is corrupted */
    if (esb->s_journal_dev) {
        goto errorout;
    }

    /* return the journal inode number */
    *jNo = esb->s_journal_inum;

    return TRUE;

errorout:

    return FALSE;
}

INT
Ext2RecoverJournal(
    PEXT2_IRP_CONTEXT  IrpContext,
    PEXT2_VCB          Vcb
)
{
    INT rc = 0;
    ULONG                   jNo = 0;
    PEXT2_MCB               jcb = NULL;
    struct block_device *   bd = &Vcb->bd;
    struct super_block *    sb = &Vcb->sb;
    struct inode *          ji = NULL;
    journal_t *             journal = NULL;

    ExAcquireResourceExclusiveLite(&Vcb->MainResource, TRUE);

    /* Loading/resetting the journal writes even when no replay is needed. */
    if (IsVcbReadOnly(Vcb)) {
        rc = -EROFS;
        goto errorout;
    }

    /* check journal inode number */
    if (!Ext2CheckJournal(Vcb, &jNo)) {
        rc = -EINVAL;
        goto errorout;
    }

    /* allocate journal Mcb */
    jcb =  Ext2LoadInternalJournal(Vcb, jNo);
    if (!jcb) {
        rc = -EIO;
        goto errorout;
    }

    /* allocate journal inode */
    ji = &jcb->Inode;

    /* initialize journal file from inode */
    journal = jbd2_journal_init_inode(ji);

    /* initialzation succeeds ? */
    if (!journal) {
        DEBUG(DL_ERR, ( "jbd2_journal_init_inode failed\n"));
        rc = -ENOMEM;
        goto errorout;
    }

    if (ext4_has_feature_journal_needs_recovery(sb)) {
        /* loading the journal will do a recover */
        rc = jbd2_journal_load(journal);

        if (0 != rc) {
            DEBUG(DL_ERR, ( "Ext2Fsd: recover_journal: failed "
                 "to recover journal data. rc=%d\n", rc));
            goto errorout;
        }

        /* reload super_block and group_description */
        if (!Ext2RefreshSuper(IrpContext, Vcb) ||
            !Ext2RefreshGroup(IrpContext, Vcb)) {
            rc = -EIO;
            goto errorout;
        }

        rc = sync_blockdev(bd);
        if (rc)
            goto errorout;

        /* clear recover flag in sb */
        ClearLongFlag(Vcb->SuperBlock->s_feature_incompat,
                      EXT3_FEATURE_INCOMPAT_RECOVER);
        if (!Ext2SaveSuper(IrpContext, Vcb)) {
            rc = -EIO;
        } else {
            rc = sync_blockdev(bd);
        }
        if (rc) {
            /* A failed clear must not leave a clean cached superblock. */
            SetLongFlag(Vcb->SuperBlock->s_feature_incompat,
                        EXT3_FEATURE_INCOMPAT_RECOVER);
            if (Ext2SaveSuper(IrpContext, Vcb))
                sync_blockdev(bd);
            goto errorout;
        }
        ClearLongFlag(Vcb->Flags, VCB_JOURNAL_RECOVER);
    }
    else {
        /* Wipe only suppresses old replay; load/reset initializes the ring
         * and clears JBD2_ABORT before metadata transactions can start. */
        rc = jbd2_journal_wipe(journal, 1);
        if (!rc)
            rc = jbd2_journal_load(journal);
    }

errorout:

    if (rc == 0 && journal) {
        EXT4_SB(sb)->s_journal = journal;
        EXT4_SB(sb)->s_journal_mcb = jcb;
    } else {
        if (journal) {
            /* The inode is embedded in jcb, not a separately allocated
             * Linux inode.  The MCB remains its sole owner on this path. */
            journal->j_inode = NULL;
            jbd2_journal_destroy(journal);
        }
        if (jcb) {
            Ext2FreeMcb(Vcb, jcb);
        }
    }

    ExReleaseResourceLite(&Vcb->MainResource);
    return rc;
}

/*
 * Open a JBD2 transaction on the IRP context.
 *
 * If the volume has no journal (ext2 / mount failed to load journal),
 * this is a no-op that returns STATUS_SUCCESS — callers can still call
 * Ext2DirtyMetadata, which falls back to direct mark_buffer_dirty.
 *
 * Asserts no transaction is already active. For nested call sites use
 * Ext2JournalNestedStart instead.
 */
NTSTATUS
Ext2JournalStart(
    IN PEXT2_IRP_CONTEXT    IrpContext,
    IN PEXT2_VCB            Vcb,
    IN ULONG                Blocks
)
{
    handle_t *handle;

    if (!IrpContext)
        return STATUS_SUCCESS;

    ASSERT(IrpContext->Handle == NULL);

    if (!Vcb || !EXT4_SB(&Vcb->sb)->s_journal) {
        /* no journal — leave Handle NULL, callers fall back to legacy path */
        return STATUS_SUCCESS;
    }

    handle = ext4_journal_start_sb(IrpContext, &Vcb->sb, 0, (int)Blocks);
    if (IS_ERR(handle)) {
        int err = (int)PTR_ERR(handle);
        DEBUG(DL_ERR, ("Ext2JournalStart: failed rc=%d\n", err));
        if (err == -EAGAIN)
            return STATUS_CANT_WAIT;
        if (err == -EIO)
            return STATUS_UNEXPECTED_IO_ERROR;
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    IrpContext->Handle = handle;
    return STATUS_SUCCESS;
}

/*
 * Close the active JBD2 transaction on this IRP context. Normal stops
 * defer the commit; mount replay explicitly requests sync-on-close.
 * Safe no-op if no handle is active.
 */
NTSTATUS
Ext2JournalStop(
    IN PEXT2_IRP_CONTEXT    IrpContext,
    IN PEXT2_VCB            Vcb
)
{
    int err;

    UNREFERENCED_PARAMETER(Vcb);

    if (!IrpContext || !IrpContext->Handle)
        return STATUS_SUCCESS;

    err = ext4_journal_stop(IrpContext, (handle_t *)IrpContext->Handle);
    IrpContext->Handle = NULL;

    if (err == -EIO)
        return STATUS_UNEXPECTED_IO_ERROR;
    if (err == -ENOSPC)
        return STATUS_DISK_FULL;
    if (err == -EINVAL)
        return STATUS_INVALID_PARAMETER;
    if (err == -ENOMEM)
        return STATUS_INSUFFICIENT_RESOURCES;
    if (err)
        return STATUS_UNSUCCESSFUL;
    return STATUS_SUCCESS;
}

/*
 * Conditional start: opens a transaction only if none is already active.
 * Reports admission failure separately from ownership.  Only an owned
 * transaction may be stopped by the caller.
 *
 * Use this in callees that may be invoked both from journaled top-level
 * paths and from standalone (no outer transaction) paths.
 */
NTSTATUS
Ext2JournalNestedStart(
    IN PEXT2_IRP_CONTEXT    IrpContext,
    IN PEXT2_VCB            Vcb,
    IN ULONG                Blocks,
    OUT PBOOLEAN            OwnsTxn
)
{
    NTSTATUS Status;

    *OwnsTxn = FALSE;
    if (!IrpContext)
        return (Vcb && EXT4_SB(&Vcb->sb)->s_journal) ?
               STATUS_INVALID_PARAMETER : STATUS_SUCCESS;

    if (IrpContext->Handle)
        return STATUS_SUCCESS;

    Status = Ext2JournalStart(IrpContext, Vcb, Blocks);
    if (!NT_SUCCESS(Status))
        return Status;

    *OwnsTxn = IrpContext->Handle != NULL;
    return STATUS_SUCCESS;
}

/*
 * Record a revoke for the given block in the active transaction.
 * Safe no-op if no transaction is active or no journal present.
 * The revoke prevents log replay from overwriting the block with
 * stale metadata after it is freed and reused.
 */
NTSTATUS
Ext2JournalRevokeBlock(
    IN PEXT2_IRP_CONTEXT    IrpContext,
    IN ULONGLONG            BlockNr
)
{
    int err;

    if (!IrpContext || !IrpContext->Handle)
        return STATUS_SUCCESS;

    err = ext4_journal_revoke_block((handle_t *)IrpContext->Handle,
                                    (ext4_fsblk_t)BlockNr);
    return err ? Ext2WinntError(err) : STATUS_SUCCESS;
}

/* ============================================================
 *  Orphan inode list — runtime maintenance + mount-time replay
 * ============================================================
 *
 * On-disk: SB->s_last_orphan = head inode#; chain linked via
 * inode->i_dtime (NEXT_ORPHAN). Terminator: i_dtime == 0.
 *
 * Inserted at unlink-start (before truncate / inode free) so a
 * crash mid-delete leaves a discoverable list. Mount-time
 * replay walks chain, finishes each pending unlink, splices
 * out, persists SB.
 *
 * McbLock protects live-copy lifetimes; s_gd_lock serializes chain edits
 * and inode saves. Both locks are released before transaction stop.
 *
 * No-op if no journal (best effort; without journal we can't
 * make the SB+inode update atomic anyway).
 */

BOOLEAN Ext2GetOrphanState(PEXT2_VCB Vcb, ULONG Ino, ULONG *Member, ULONG *Next);
BOOLEAN Ext2SaveOrphanInode(PEXT2_IRP_CONTEXT IrpContext, PEXT2_VCB Vcb,
                           struct inode *Inode);

static VOID
Ext2PublishOrphanState(PEXT2_VCB Vcb, ULONG Ino, ULONG Member, ULONG Next)
{
    PLIST_ENTRY link;
    PEXT2_MCB Mcb;

    /* Caller holds McbLock exclusive and s_gd_lock. Never retain pointers
     * after unlocking, or acquire any FCB resource while walking. */
    for (link = Vcb->McbList.Flink; link != &Vcb->McbList; link = link->Flink) {
        Mcb = CONTAINING_RECORD(link, EXT2_MCB, Link);
        if (Mcb->Inode.i_ino == Ino) {
            Mcb->Inode.i_orphan = Member;
            Mcb->Inode.i_dtime = Next;
        }
    }
    Ext2InvalidateInodeCache(Vcb, Ino);
}

static BOOLEAN
Ext2OrphanLoadInode(
    IN PEXT2_VCB            Vcb,
    IN ULONG                Ino,
    OUT struct inode *      Inode
)
{
    RtlZeroMemory(Inode, sizeof(*Inode));
    Inode->i_ino = Ino;
    Inode->i_sb  = &Vcb->sb;
    return Ext2LoadInode(Vcb, Inode);
}

static NTSTATUS
Ext2OrphanAddLocked(
    IN PEXT2_IRP_CONTEXT    IrpContext,
    IN PEXT2_VCB            Vcb,
    IN struct inode *       Inode
)
{
    ULONG OldHead;
    ULONG OldDtime;
    ULONG Member, Next;

    if (!Vcb || !Inode || Inode->i_ino == 0)
        return STATUS_SUCCESS;

    if (!EXT4_SB(&Vcb->sb)->s_journal)
        return STATUS_SUCCESS;

    /* Membership is authoritative even for independently loaded copies. */
    if (!Ext2GetOrphanState(Vcb, Inode->i_ino, &Member, &Next))
        return STATUS_FILE_CORRUPT_ERROR;
    Inode->i_orphan = Member;
    if (Member) {
        Inode->i_dtime = Next;
        return STATUS_SUCCESS;
    }

    OldHead = le32_to_cpu(Vcb->SuperBlock->s_last_orphan);
    if (OldHead == Inode->i_ino)
        return STATUS_SUCCESS;

    /*
     * Repurpose i_dtime as NEXT_ORPHAN. Caller must NOT have set
     * deletion time yet — that happens after OrphanDel.
     */
    OldDtime = Inode->i_dtime;
    Inode->i_dtime = OldHead;
    Inode->i_orphan = 1;
    Vcb->SuperBlock->s_last_orphan = cpu_to_le32(Inode->i_ino);

    if (!Ext2SaveOrphanInode(IrpContext, Vcb, Inode) ||
        !Ext2SaveSuper(IrpContext, Vcb)) {
        if (IrpContext && IrpContext->Handle) {
            handle_t *handle = IrpContext->Handle;
            if (!handle->h_err)
                handle->h_err = -EIO;
        }
        DEBUG(DL_ERR, ("Ext2OrphanAdd: failed to save orphan ino=%xh\n",
                       Inode->i_ino));
        Vcb->SuperBlock->s_last_orphan = cpu_to_le32(OldHead);
        Inode->i_dtime = OldDtime;
        Inode->i_orphan = 0;
        return STATUS_IO_DEVICE_ERROR;
    }

    Ext2PublishOrphanState(Vcb, Inode->i_ino, 1, OldHead);
    DEBUG(DL_INF, ("Ext2OrphanAdd: ino=%xh next=%xh\n",
                   Inode->i_ino, OldHead));
    return STATUS_SUCCESS;
}

static NTSTATUS
Ext2OrphanDelLocked(
    IN PEXT2_IRP_CONTEXT    IrpContext,
    IN PEXT2_VCB            Vcb,
    IN struct inode *       Inode
)
{
    ULONG ino;
    ULONG cur;
    ULONG guard = 0;
    ULONG oldHead, oldDtime, oldOrphan;
    struct inode prev;
    ULONG Member, Next;

    if (!Vcb || !Inode || Inode->i_ino == 0)
        return STATUS_SUCCESS;

    if (!EXT4_SB(&Vcb->sb)->s_journal)
        return STATUS_SUCCESS;

    ino = Inode->i_ino;
    if (!Ext2GetOrphanState(Vcb, ino, &Member, &Next))
        return STATUS_FILE_CORRUPT_ERROR;
    if (!Member) {
        if (Inode->i_orphan)
            Inode->i_dtime = 0;
        Inode->i_orphan = 0;
        return STATUS_SUCCESS;
    }
    Inode->i_orphan = Member;
    Inode->i_dtime = Next;
    cur = le32_to_cpu(Vcb->SuperBlock->s_last_orphan);
    oldHead = cur;
    oldDtime = Inode->i_dtime;
    oldOrphan = Inode->i_orphan;
    if (cur == 0)
        return Inode->i_orphan ? STATUS_FILE_CORRUPT_ERROR : STATUS_SUCCESS;

    if (cur == ino) {
        Vcb->SuperBlock->s_last_orphan = cpu_to_le32(Inode->i_dtime);
        if (!Ext2SaveSuper(IrpContext, Vcb))
            goto save_failure;
        Inode->i_dtime = 0;
        Inode->i_orphan = 0;
        if (!Ext2SaveOrphanInode(IrpContext, Vcb, Inode))
            goto save_failure;
        Ext2PublishOrphanState(Vcb, ino, 0, 0);
        DEBUG(DL_INF, ("Ext2OrphanDel: ino=%xh (head)\n", ino));
        return STATUS_SUCCESS;
    }

    /* walk chain in search of predecessor */
    while (cur != 0 && cur != ino && guard++ < 0x10000) {
        if (!Ext2OrphanLoadInode(Vcb, cur, &prev)) {
            DEBUG(DL_ERR, ("Ext2OrphanDel: load %xh failed\n", cur));
            return STATUS_IO_DEVICE_ERROR;
        }
        if (prev.i_dtime == ino) {
            prev.i_dtime = Inode->i_dtime;
            if (!Ext2SaveOrphanInode(IrpContext, Vcb, &prev))
                goto save_failure;
            Inode->i_dtime = 0;
            Inode->i_orphan = 0;
            if (!Ext2SaveOrphanInode(IrpContext, Vcb, Inode))
                goto save_failure;
            Ext2PublishOrphanState(Vcb, prev.i_ino, 1, prev.i_dtime);
            Ext2PublishOrphanState(Vcb, ino, 0, 0);
            DEBUG(DL_INF, ("Ext2OrphanDel: ino=%xh (after %xh)\n",
                           ino, prev.i_ino));
            return STATUS_SUCCESS;
        }
        cur = prev.i_dtime;
    }

    if (Inode->i_orphan) {
        DEBUG(DL_ERR, ("Ext2OrphanDel: ino=%xh missing from chain\n", ino));
        return STATUS_FILE_CORRUPT_ERROR;
    }
    /* Not on the list and not marked as a member. */
    Inode->i_dtime = 0;
    Inode->i_orphan = 0;
    DEBUG(DL_WRN, ("Ext2OrphanDel: ino=%xh not on chain\n", ino));
    return STATUS_SUCCESS;

save_failure:
    if (IrpContext && IrpContext->Handle) {
        handle_t *handle = IrpContext->Handle;
        if (!handle->h_err)
            handle->h_err = -EIO;
    }
    Vcb->SuperBlock->s_last_orphan = cpu_to_le32(oldHead);
    Inode->i_dtime = oldDtime;
    Inode->i_orphan = oldOrphan;
    return STATUS_IO_DEVICE_ERROR;
}

NTSTATUS
Ext2OrphanAdd(PEXT2_IRP_CONTEXT IrpContext, PEXT2_VCB Vcb, struct inode *Inode)
{
    NTSTATUS Status;
    if (!Vcb || !Inode || !EXT4_SB(&Vcb->sb)->s_journal)
        return STATUS_SUCCESS;
    /* Separate temporary handles for inode and SB would split the splice. */
    if (!IrpContext || !IrpContext->Handle)
        return STATUS_INVALID_PARAMETER;
    if (((handle_t *)IrpContext->Handle)->h_err)
        return STATUS_IO_DEVICE_ERROR;
    ExAcquireResourceExclusiveLite(&Vcb->McbLock, TRUE);
    ExAcquireResourceExclusiveLite(&Vcb->sbi.s_gd_lock, TRUE);
    Status = Ext2OrphanAddLocked(IrpContext, Vcb, Inode);
    if (!NT_SUCCESS(Status) && !((handle_t *)IrpContext->Handle)->h_err)
        ((handle_t *)IrpContext->Handle)->h_err = -EIO;
    ExReleaseResourceLite(&Vcb->sbi.s_gd_lock);
    ExReleaseResourceLite(&Vcb->McbLock);
    return Status;
}

NTSTATUS
Ext2OrphanDel(PEXT2_IRP_CONTEXT IrpContext, PEXT2_VCB Vcb, struct inode *Inode)
{
    NTSTATUS Status;
    if (!Vcb || !Inode || !EXT4_SB(&Vcb->sb)->s_journal)
        return STATUS_SUCCESS;
    if (!IrpContext || !IrpContext->Handle)
        return STATUS_INVALID_PARAMETER;
    if (((handle_t *)IrpContext->Handle)->h_err)
        return STATUS_IO_DEVICE_ERROR;
    ExAcquireResourceExclusiveLite(&Vcb->McbLock, TRUE);
    ExAcquireResourceExclusiveLite(&Vcb->sbi.s_gd_lock, TRUE);
    Status = Ext2OrphanDelLocked(IrpContext, Vcb, Inode);
    if (!NT_SUCCESS(Status) && !((handle_t *)IrpContext->Handle)->h_err)
        ((handle_t *)IrpContext->Handle)->h_err = -EIO;
    ExReleaseResourceLite(&Vcb->sbi.s_gd_lock);
    ExReleaseResourceLite(&Vcb->McbLock);
    return Status;
}

/*
 * Mount-time replay. Called after Ext2RecoverJournal has
 * replayed the log. Walks s_last_orphan chain:
 *   - i_nlink == 0: finish unfinished delete (truncate to 0 + free inode)
 *   - i_nlink > 0:  finish truncate-orphan (free blocks past i_size, keep inode)
 *
 * For each entry we open a top-level transaction, build a transient MCB to
 * reuse Ext2TruncateFile (frees blocks + extents/indirects). SB pointer
 * advanced and persisted per entry so partial replay across crash is safe.
 *
 * No-op for read-only mounts and for volumes without a journal.
 */
NTSTATUS
Ext2ProcessOrphanList(
    IN PEXT2_IRP_CONTEXT    IrpContext,
    IN PEXT2_VCB            Vcb
)
{
    ULONG       ino;
    ULONG       processed = 0;
    NTSTATUS    Status = STATUS_SUCCESS;

    if (!Vcb || IsVcbReadOnly(Vcb))
        return STATUS_SUCCESS;

    if (!EXT4_SB(&Vcb->sb)->s_journal)
        return STATUS_SUCCESS;

    /* Replay owns each transaction and runs before the commit thread. */
    if (!IrpContext || IrpContext->Handle || Vcb->KjournaldThread)
        return STATUS_INVALID_PARAMETER;

    /* Validate the whole chain before changing its head. A cycle can otherwise
     * lead back to an inode already freed by an earlier replay transaction.
     * Brent's cycle detection needs no allocation and the same work limit as
     * replay. The raw inode loader verifies the checksum without performing
     * an additional membership scan for every node. */
    {
        ULONG current = le32_to_cpu(Vcb->SuperBlock->s_last_orphan);
        ULONG anchor = current, power = 1, distance = 0, count = 0;
        struct inode entry;

        while (current) {
            if (count++ >= 0x10000)
                return STATUS_NOT_SUPPORTED;
            if (current < EXT4_GOOD_OLD_FIRST_INO || current > INODES_COUNT)
                return STATUS_FILE_CORRUPT_ERROR;
            RtlZeroMemory(&entry, sizeof(entry));
            entry.i_ino = current;
            entry.i_sb = &Vcb->sb;
            if (!Ext2LoadInodeForOrphanScan(Vcb, &entry))
                return STATUS_NO_SUCH_FILE;
            current = entry.i_dtime;
            if (!current)
                break;
            if (current < EXT4_GOOD_OLD_FIRST_INO || current > INODES_COUNT)
                return STATUS_FILE_CORRUPT_ERROR;
            distance++;
            if (current == anchor)
                return STATUS_FILE_CORRUPT_ERROR;
            if (distance == power) {
                anchor = current;
                power *= 2;
                distance = 0;
            }
        }
    }

    while ((ino = le32_to_cpu(Vcb->SuperBlock->s_last_orphan)) != 0) {

        if (processed >= 0x10000) {
            DEBUG(DL_WRN, ("Ext2ProcessOrphanList: orphan chain longer than 0x10000, "
                           "leaving s_last_orphan=%xh for next mount\n", ino));
            Status = STATUS_UNSUCCESSFUL;
            break;
        }

        PEXT2_MCB   Mcb = NULL;
        ULONG       next;
        ULONG       i;
        LARGE_INTEGER Target;
        NTSTATUS    StopStatus;

        if (ino < EXT4_GOOD_OLD_FIRST_INO || ino > INODES_COUNT) {
            Status = STATUS_FILE_CORRUPT_ERROR;
            break;
        }

        Mcb = Ext2AllocateMcb(Vcb, NULL, NULL, 0);
        if (!Mcb) {
            Status = STATUS_INSUFFICIENT_RESOURCES;
            break;
        }
        Mcb->Inode.i_ino = ino;
        Mcb->Inode.i_sb  = &Vcb->sb;
        if (!Ext2LoadInode(Vcb, &Mcb->Inode)) {
            DEBUG(DL_ERR, ("Ext2ProcessOrphanList: load %xh failed\n", ino));
            Ext2FreeMcb(Vcb, Mcb);
            /*
             * Leave the orphan chain intact (s_last_orphan unchanged)
             * so the next mount can retry.  Setting s_last_orphan=0
             * here would permanently lose every orphan after this one.
             * The inode is still on-disk as part of the chain; its
             * i_dtime points to the next orphan.
             */
            Status = STATUS_NO_SUCH_FILE;
            break;
        }

        next = Mcb->Inode.i_dtime;
        if (next == ino || (next &&
            (next < EXT4_GOOD_OLD_FIRST_INO || next > INODES_COUNT))) {
            Ext2FreeMcb(Vcb, Mcb);
            Status = STATUS_FILE_CORRUPT_ERROR;
            break;
        }

        /* Mark on-chain for this transient inode: Ext2TruncateFile may
         * call Ext2OrphanAdd internally (shrink case), and the membership
         * bit makes that re-add a no-op instead of a chain cycle. */
        Mcb->Inode.i_orphan = 1;

        /* The fast indirect truncate builds its cache only up to i_size.
         * Until replay has a validated, restartable tree walker, do not
         * splice an inode whose allocations it could silently miss. */
        if (!INODE_HAS_EXTENT(&Mcb->Inode)) {
            for (i = 0; i < sizeof(Mcb->Inode.i_block) / sizeof(Mcb->Inode.i_block[0]); i++) {
                if (Mcb->Inode.i_block[i] != 0)
                    break;
            }
            if (i != sizeof(Mcb->Inode.i_block) / sizeof(Mcb->Inode.i_block[0]) ||
                Mcb->Inode.i_blocks != 0) {
                Ext2FreeMcb(Vcb, Mcb);
                Status = STATUS_NOT_SUPPORTED;
                break;
            }
        }

        Status = Ext2JournalStart(IrpContext, Vcb, 64);
        if (!NT_SUCCESS(Status) || !IrpContext->Handle) {
            Ext2FreeMcb(Vcb, Mcb);
            if (NT_SUCCESS(Status))
                Status = STATUS_UNEXPECTED_IO_ERROR;
            break;
        }
        /* Stop normally defers. Mount replay must durably commit this
         * splice before following its next pointer or starting kjournald. */
        ((handle_t *)IrpContext->Handle)->h_sync = 1;

        DEBUG(DL_INF, ("Ext2ProcessOrphanList: ino=%xh nlink=%u next=%xh\n",
                       ino, Mcb->Inode.i_nlink, next));

        Target.QuadPart = Mcb->Inode.i_nlink == 0 ? 0 :
                          (LONGLONG)Mcb->Inode.i_size;
        Status = Ext2TruncateFile(IrpContext, Vcb, Mcb, &Target);
        if (!NT_SUCCESS(Status))
            goto stop_orphan;

        /* NEXT_ORPHAN clear, inode free and head splice are one atomic
         * transaction. A failed partial transaction must be discarded. */
        Status = Ext2OrphanDel(IrpContext, Vcb, &Mcb->Inode);
        if (!NT_SUCCESS(Status)) {
            Status = STATUS_IO_DEVICE_ERROR;
            goto stop_orphan;
        }
        if (Mcb->Inode.i_nlink == 0) {
            Status = Ext2FreeInode(IrpContext, Vcb, ino,
                                   S_ISDIR(Mcb->Inode.i_mode) ? EXT2_FT_DIR :
                                                              EXT2_FT_REG_FILE);
            if (!NT_SUCCESS(Status))
                goto stop_orphan;
        }

        /* splice head -> next, persist */
        Vcb->SuperBlock->s_last_orphan = cpu_to_le32(next);
        if (!Ext2SaveSuper(IrpContext, Vcb))
            Status = STATUS_IO_DEVICE_ERROR;

stop_orphan:
        /* Preserve the original handle error, if an earlier metadata
         * operation has already poisoned this transaction. */
        if (!NT_SUCCESS(Status) && !((handle_t *)IrpContext->Handle)->h_err)
            ((handle_t *)IrpContext->Handle)->h_err = Ext2LinuxError(Status);
        StopStatus = Ext2JournalStop(IrpContext, Vcb);
        if (NT_SUCCESS(Status))
            Status = StopStatus;
        if (!NT_SUCCESS(Status)) {
            Vcb->SuperBlock->s_last_orphan = cpu_to_le32(ino);
            Mcb->Inode.i_dtime = next;
            Ext2FreeMcb(Vcb, Mcb);
            break;
        }

        Mcb->Inode.i_orphan = 0;
        Ext2FreeMcb(Vcb, Mcb);
        processed++;
    }

    if (processed)
        DEBUG(DL_INF, ("Ext2ProcessOrphanList: replayed %u entries\n", processed));

    return Status;
}
