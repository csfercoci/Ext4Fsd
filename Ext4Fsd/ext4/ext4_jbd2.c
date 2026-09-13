#include "ext2fs.h"
#include "linux\ext4.h"
#include <linux/jbd2.h>

#define EXT4_NOJOURNAL_MAX_REF_COUNT ((unsigned long) 4096)

static inline int ext4_handle_valid(handle_t *handle)
{
    if ((ULONG_PTR)handle < EXT4_NOJOURNAL_MAX_REF_COUNT)
        return 0;
    return 1;
}

#define MAX_HANDLE_BUFFERS   256

#define MAX_HANDLE_REVOKES   256

/* Descriptor blocks for one commit (256 tags / worst-case small block). */
#define MAX_DESC_BLOCKS      16

#define EXT2_COMMIT_INTERVAL_SECONDS  10
/* Linux jbd2 default commit interval is 5s.  A short delay here makes every
 * sustained write/delete workload commit (and data=ordered flush) dozens of
 * times per second, which degrades the volume to write-through speed.  Crash
 * durability within this window is still provided by fsync/FlushFileBuffers
 * (Ext2JournalForceCommit) and the flush/dismount funnel. */
#define EXT2_BATCH_DELAY_MS           5000
/* Linux jbd2 max_batch_time default (~15ms): on fsync, wait briefly so
 * concurrent FlushFileBuffers/fsync callers join one commit cycle instead
 * of serializing N full journal commits under Explorer copy. */
#define EXT2_FSYNC_BATCH_MS           15

struct ext4_handle {
    handle_t            h;
    int                 nbuffers;
    struct buffer_head  *buffers[MAX_HANDLE_BUFFERS];
    journal_t           *journal;
    struct super_block  *sb;
    int                 nrevoked;
    __u64               revoked[MAX_HANDLE_REVOKES];
    struct ext4_handle  *NextPending;
};

static handle_t no_journal;

static struct ext4_handle *to_eh(handle_t *handle)
{
    return (struct ext4_handle *)((char *)handle - FIELD_OFFSET(struct ext4_handle, h));
}

static int ext4_handle_has_revoke(struct ext4_handle *eh, __u64 blocknr)
{
    int i;

    for (i = 0; i < eh->nrevoked; i++) {
        if (eh->revoked[i] == blocknr) {
            return 1;
        }
    }

    return 0;
}

static void ext4_handle_cancel_revoke(struct ext4_handle *eh, __u64 blocknr)
{
    int i = 0;

    while (i < eh->nrevoked) {
        if (eh->revoked[i] == blocknr) {
            eh->nrevoked--;
            eh->revoked[i] = eh->revoked[eh->nrevoked];
        } else {
            i++;
        }
    }
}

static int journal_wait_for_writes(struct buffer_head **bufs, int nbufs)
{
    int i;
    int err = 0;

    for (i = 0; i < nbufs; i++) {
        wait_on_buffer(bufs[i]);
        if (buffer_write_io_error(bufs[i])) {
            clear_buffer_write_io_error(bufs[i]);
            err = -EIO;
        }
        /* The BH dirty flag was set by journal_commit_sync before
         * submit_bh but submit_bh_pin never clears it (it only calls
         * CcSetDirtyPinnedData).  Without this, __brelse's
         * while(buffer_dirty) loop would resubmit every block via
         * ll_rw_block — a redundant CcSetDirtyPinnedData +
         * Ext2AddBlockExtent per block. */
        clear_buffer_dirty(bufs[i]);
        brelse(bufs[i]);
    }

    return err;
}

static void
journal_write_block_tag(
    journal_t *journal,
    char *tag_ptr,
    struct buffer_head *data_copy,
    sector_t home_block,
    __u16 flags,
    __u32 sequence)
{
    __u32 csum32 = 0;

    if (jbd2_journal_has_csum_v2or3(journal)) {
        __be32 seq = cpu_to_be32(sequence);

        csum32 = jbd2_chksum(journal, journal->j_csum_seed,
                             (__u8 *)&seq, sizeof(seq));
        csum32 = jbd2_chksum(journal, csum32, data_copy->b_data,
                             journal->j_blocksize);
    }

    if (jbd2_has_feature_csum3(journal)) {
        journal_block_tag3_t *tag3 = (journal_block_tag3_t *)tag_ptr;

        tag3->t_blocknr = cpu_to_be32((__u32)(home_block & 0xFFFFFFFF));
        tag3->t_flags = cpu_to_be32(flags);
        tag3->t_blocknr_high = cpu_to_be32((__u32)(home_block >> 32));
        tag3->t_checksum = cpu_to_be32(csum32);
    } else {
        journal_block_tag_t *tag = (journal_block_tag_t *)tag_ptr;

        tag->t_blocknr = cpu_to_be32((__u32)(home_block & 0xFFFFFFFF));
        tag->t_checksum = cpu_to_be16((__u16)csum32);
        tag->t_flags = cpu_to_be16(flags);
        if (jbd2_has_feature_64bit(journal))
            tag->t_blocknr_high = cpu_to_be32((__u32)(home_block >> 32));
    }
}

static void
journal_descriptor_block_csum_set(journal_t *journal, struct buffer_head *bh)
{
    struct jbd2_journal_block_tail *tail;
    __u32 csum;

    if (!jbd2_journal_has_csum_v2or3(journal))
        return;

    tail = (struct jbd2_journal_block_tail *)(bh->b_data + journal->j_blocksize -
            sizeof(struct jbd2_journal_block_tail));
    tail->t_checksum = 0;
    csum = jbd2_chksum(journal, journal->j_csum_seed, bh->b_data,
                       journal->j_blocksize);
    tail->t_checksum = cpu_to_be32(csum);
}

static void
journal_commit_block_csum_set(journal_t *journal, struct buffer_head *bh)
{
    struct commit_header *h;
    __u32 csum;

    if (!jbd2_journal_has_csum_v2or3(journal))
        return;

    h = (struct commit_header *)bh->b_data;
    h->h_chksum_type = JBD2_CRC32C_CHKSUM;
    h->h_chksum_size = JBD2_CRC32_CHKSUM_SIZE;
    RtlZeroMemory(h->h_chksum, sizeof(h->h_chksum));
    csum = jbd2_chksum(journal, journal->j_csum_seed, bh->b_data,
                       journal->j_blocksize);
    h->h_chksum[0] = cpu_to_be32(csum);
}

/*
 * Minimal NT-native journal commit: write dirty buffers to journal,
 * wait for I/O, then write to home locations.
 *
 * Journal layout per transaction (standard JBD2 format):
 *   [descriptor] [data block 0] [data block 1] ... [commit block]
 *
 * Descriptor block contains block tags mapping data blocks to home locations.
 * Data blocks contain copies of modified metadata buffers.
 * Commit block marks the transaction as complete.
 *
 * After commit block is on disk, the data is crash-safe.
 */
/* Commit scratch arrays total ~6.5KB — far too much for the kernel
 * stack (12-24KB) when reached through deep write/extent call chains.
 * Pool-allocate them instead; the commit path already tolerates
 * allocation failure (-ENOMEM requeues the handle). */
struct journal_commit_ctx {
    unsigned long long         desc_phys[MAX_DESC_BLOCKS];
    unsigned long long         data_phys[MAX_HANDLE_BUFFERS];
    unsigned long long         revoke_phys[8];
    /* descs + data + revokes + commit */
    struct buffer_head         *wbufs[MAX_DESC_BLOCKS + MAX_HANDLE_BUFFERS + 16];
    struct buffer_head         *home_bufs[MAX_HANDLE_BUFFERS];
};

static int journal_commit_sync(struct ext4_handle *eh)
{
    journal_t                 *journal = eh->journal;
    PEXT2_VCB                  Vcb = eh->sb->s_bdev->bd_priv;
    int                        blocksize = eh->sb->s_blocksize;
    unsigned long              head, first, last;
    unsigned long              transaction_start;
    BOOLEAN                    commit_durable = FALSE;
    BOOLEAN                    reclaimed = FALSE;
    int                        i, err = 0;
    struct journal_commit_ctx *c;
    unsigned long long         commit_phys;
    struct buffer_head         *jbh;
    int                        nwbufs = 0;
    int                        nblocks;
    int                        ndesc = 0;
    int                        nrev_blocks = 0;
    int                        revoke_entry_sz;
    int                        revoke_per_block;
    size_t                     tag_bytes;
    int                        tags_per_desc;
    int                        nhome = 0;
    int                        buf_idx;

    if (eh->nbuffers == 0 && eh->nrevoked == 0)
        return 0;

    if (is_journal_aborted(journal))
        return -EIO;

#define desc_phys    (c->desc_phys)
#define data_phys    (c->data_phys)
#define revoke_phys  (c->revoke_phys)
#define wbufs        (c->wbufs)
#define home_bufs    (c->home_bufs)

    tag_bytes = journal_tag_bytes(journal);
    if (tag_bytes == 0 || blocksize <= (int)sizeof(journal_header_t))
        return -EINVAL;

    {
        int desc_avail = blocksize - (int)sizeof(journal_header_t);

        if (jbd2_journal_has_csum_v2or3(journal))
            desc_avail -= (int)sizeof(struct jbd2_journal_block_tail);
        if (!jbd2_has_feature_csum3(journal))
            desc_avail -= 16; /* first tag carries the 16-byte journal UUID */
        if (desc_avail <= 0)
            return -EINVAL;
        tags_per_desc = desc_avail / (int)tag_bytes;
    }
    if (tags_per_desc < 1)
        return -EINVAL;

    /* At least one descriptor block (empty when only revokes). */
    if (eh->nbuffers > 0)
        ndesc = (eh->nbuffers + tags_per_desc - 1) / tags_per_desc;
    else
        ndesc = 1;

    if (ndesc > MAX_DESC_BLOCKS)
        return -ENOSPC;

    revoke_entry_sz = jbd2_has_feature_64bit(journal) ? 8 : 4;
    {
        int revoke_avail = blocksize - (int)sizeof(jbd2_journal_revoke_header_t);

        if (jbd2_journal_has_csum_v2or3(journal))
            revoke_avail -= (int)sizeof(struct jbd2_journal_block_tail);
        if (revoke_avail <= 0)
            return -EINVAL;
        revoke_per_block = revoke_avail / revoke_entry_sz;
    }
    if (eh->nrevoked > 0) {
        if (revoke_per_block < 1)
            return -EINVAL;
        nrev_blocks = (eh->nrevoked + revoke_per_block - 1) / revoke_per_block;
        if (nrev_blocks > (int)(sizeof(revoke_phys)/sizeof(revoke_phys[0]))) {
            return -ENOSPC;
        }
    }

    /* Allocate the commit scratch after all early validation returns so
     * every exit past this point goes through out_release's kfree. */
    c = kmalloc(sizeof(*c), GFP_NOFS);
    if (!c)
        return -ENOMEM;

    mutex_lock(&journal->j_checkpoint_mutex);

    head = journal->j_head;
    transaction_start = head;
    first = journal->j_first;
    last = journal->j_last;
    nblocks = ndesc + eh->nbuffers + nrev_blocks + 1; /* descs + data + revoke + commit */
    if (nblocks > (int)(journal->j_free)) {
        mutex_unlock(&journal->j_checkpoint_mutex);
        kfree(c);
        return -ENOSPC;
    }

    /* --- Phase 0: Pre-compute logical → physical mappings ---
     * Recovery walks [desc][data tags...][desc][data...]... so allocate
     * journal blocks in that interleaved order (not all descs then all data).
     */

    buf_idx = 0;
    for (i = 0; i < ndesc; i++) {
        unsigned long logical_block = head;
        int n_this;

        head++;
        if (head == last)
            head = first;

        err = jbd2_journal_bmap(journal, logical_block, &desc_phys[i]);
        if (err)
            goto out_release;

        if (eh->nbuffers > 0) {
            n_this = eh->nbuffers - buf_idx;
            if (n_this > tags_per_desc)
                n_this = tags_per_desc;
        } else {
            n_this = 0;
        }

        {
            int k;
            for (k = 0; k < n_this; k++) {
                logical_block = head;
                head++;
                if (head == last)
                    head = first;
                err = jbd2_journal_bmap(journal, logical_block,
                                        &data_phys[buf_idx + k]);
                if (err)
                    goto out_release;
            }
        }
        buf_idx += n_this;
    }

    /* revoke descriptor block bmap(s) */
    for (i = 0; i < nrev_blocks; i++) {
        unsigned long logical_block = head;

        head++;
        if (head == last)
            head = first;

        err = jbd2_journal_bmap(journal, logical_block, &revoke_phys[i]);
        if (err)
            goto out_release;
    }

    /* commit block bmap */
    {
        unsigned long logical_block = head;

        head++;
        if (head == last)
            head = first;

        err = jbd2_journal_bmap(journal, logical_block, &commit_phys);
        if (err)
            goto out_release;
    }

    /* --- Phase 1+2: Write [descriptor][data copies] groups --- */

    buf_idx = 0;
    for (i = 0; i < ndesc; i++) {
        journal_header_t *header;
        char *tag_ptr;
        char *tag_end;
        int n_this;
        int k;

        jbh = sb_getblk_zero(eh->sb, (sector_t)desc_phys[i]);
        if (!jbh) {
            err = -ENOMEM;
            goto out_release;
        }

        header = (journal_header_t *)jbh->b_data;
        header->h_magic = cpu_to_be32(JBD2_MAGIC_NUMBER);
        header->h_blocktype = cpu_to_be32(JBD2_DESCRIPTOR_BLOCK);
        header->h_sequence = cpu_to_be32(journal->j_transaction_sequence);

        tag_ptr = jbh->b_data + sizeof(journal_header_t);
        tag_end = jbh->b_data + blocksize;
        if (jbd2_journal_has_csum_v2or3(journal))
            tag_end -= sizeof(struct jbd2_journal_block_tail);

        if (eh->nbuffers > 0) {
            n_this = eh->nbuffers - buf_idx;
            if (n_this > tags_per_desc)
                n_this = tags_per_desc;
        } else {
            n_this = 0;
        }

        for (k = 0; k < n_this; k++) {
            struct buffer_head *bh = eh->buffers[buf_idx + k];
            struct buffer_head *copy;
            __u16 flags = 0;
            int tag_span = (int)tag_bytes;

            /* Non-csum3 (v1/v2) tags carry the 16-byte journal UUID after
             * the first tag of each descriptor; later tags set SAME_UUID
             * to omit it.  The recovery walk (count_tags / replay) strides
             * tag_bytes+16 past a non-SAME_UUID tag, so the writer must
             * emit the UUID or multi-tag descriptors misparse and committed
             * transactions are lost or mis-replayed on crash recovery. */
            if (!jbd2_has_feature_csum3(journal)) {
                if (k == 0)
                    tag_span += 16;
                else
                    flags |= JBD2_FLAG_SAME_UUID;
            }

            if (tag_ptr + tag_span > tag_end) {
                err = -EIO;
                brelse(jbh);
                goto out_wait_journal;
            }

            copy = sb_getblk_zero(eh->sb, (sector_t)data_phys[buf_idx + k]);
            if (!copy) {
                err = -ENOMEM;
                brelse(jbh);
                goto out_wait_journal;
            }

            memcpy(copy->b_data, bh->b_data, blocksize);
            /* Linux jbd2: if the first 4 bytes look like a journal
             * header, replace them with zeros and set ESCAPE so
             * recovery does not treat this data copy as a descriptor. */
            if (*((__be32 *)copy->b_data) == cpu_to_be32(JBD2_MAGIC_NUMBER)) {
                *((__be32 *)copy->b_data) = 0;
                flags |= JBD2_FLAG_ESCAPE;
            }
            if (buf_idx + k == eh->nbuffers - 1)
                flags |= JBD2_FLAG_LAST_TAG;

            journal_write_block_tag(journal, tag_ptr, copy, bh->b_blocknr,
                                    flags, journal->j_transaction_sequence);
            tag_ptr += tag_bytes;
            if (tag_span > (int)tag_bytes) {
                memcpy(tag_ptr, journal->j_superblock->s_uuid, 16);
                tag_ptr += 16;
            }

            set_buffer_dirty(copy);
            mark_buffer_dirty(copy);
            set_buffer_uptodate(copy);
            get_bh(copy);
            err = submit_bh(WRITE, copy);
            wbufs[nwbufs++] = copy;
            if (err) {
                brelse(jbh);
                goto out_wait_journal;
            }

            home_bufs[nhome++] = bh;
        }

        journal_descriptor_block_csum_set(journal, jbh);

        set_buffer_dirty(jbh);
        mark_buffer_dirty(jbh);
        set_buffer_uptodate(jbh);
        /* submit_bh consumes one reference (submit_bh_pin ends with put_bh),
         * and journal_wait_for_writes brelse's wbufs[] later.  Take an extra
         * reference so the getblk one survives until that brelse; without it
         * b_count underflows to -1 and the bh + its pinned BCB leak forever. */
        get_bh(jbh);
        err = submit_bh(WRITE, jbh);
        wbufs[nwbufs++] = jbh;
        if (err)
            goto out_wait_journal;

        buf_idx += n_this;
    }

    /* --- Phase 2.5: Write revoke descriptor block(s) --- */

    if (nrev_blocks > 0) {
        int rev_idx = 0;
        int b;

        for (b = 0; b < nrev_blocks; b++) {
            jbd2_journal_revoke_header_t *rhdr;
            char *p;
            int n_this;
            int k;

            jbh = sb_getblk_zero(eh->sb, (sector_t)revoke_phys[b]);
            if (!jbh) {
                err = -ENOMEM;
                goto out_wait_journal;
            }

            rhdr = (jbd2_journal_revoke_header_t *)jbh->b_data;
            rhdr->r_header.h_magic = cpu_to_be32(JBD2_MAGIC_NUMBER);
            rhdr->r_header.h_blocktype = cpu_to_be32(JBD2_REVOKE_BLOCK);
            rhdr->r_header.h_sequence = cpu_to_be32(journal->j_transaction_sequence);

            p = jbh->b_data + sizeof(jbd2_journal_revoke_header_t);
            n_this = eh->nrevoked - rev_idx;
            if (n_this > revoke_per_block)
                n_this = revoke_per_block;

            for (k = 0; k < n_this; k++) {
                if (revoke_entry_sz == 8) {
                    *((__be64 *)p) = cpu_to_be64(eh->revoked[rev_idx + k]);
                    p += 8;
                } else {
                    *((__be32 *)p) = cpu_to_be32((__u32)eh->revoked[rev_idx + k]);
                    p += 4;
                }
            }
            rev_idx += n_this;

            rhdr->r_count = cpu_to_be32(sizeof(jbd2_journal_revoke_header_t) +
                                        n_this * revoke_entry_sz);

            journal_descriptor_block_csum_set(journal, jbh);

            set_buffer_dirty(jbh);
            mark_buffer_dirty(jbh);
            set_buffer_uptodate(jbh);
            /* See Phase 1: keep a reference for journal_wait_for_writes. */
            get_bh(jbh);
            err = submit_bh(WRITE, jbh);
            wbufs[nwbufs++] = jbh;
            if (err)
                goto out_wait_journal;
        }
    }

    err = journal_wait_for_writes(wbufs, nwbufs);
    nwbufs = 0;
    if (err)
        goto out_release;

    /* Barrier: descriptor/data/revoke blocks must be durable before the
     * commit block can reach the platter, or a power loss could leave a
     * valid commit record covering garbage data blocks and recovery
     * would replay garbage over home locations (Linux jbd2 PREFLUSH on
     * the commit write). */
    if (!NT_SUCCESS(Ext2DiskFlushBuffers(Vcb))) {
        err = -EIO;
        goto out_release;
    }

    /* --- Phase 3: Write commit block --- */

    {
        struct commit_header *commit;
        LARGE_INTEGER li;

        jbh = sb_getblk_zero(eh->sb, (sector_t)commit_phys);
        if (!jbh) {
            err = -ENOMEM;
            goto out_release;
        }

        commit = (struct commit_header *)jbh->b_data;
        commit->h_magic = cpu_to_be32(JBD2_MAGIC_NUMBER);
        commit->h_blocktype = cpu_to_be32(JBD2_COMMIT_BLOCK);
        commit->h_sequence = cpu_to_be32(journal->j_transaction_sequence);
        commit->h_chksum_type = 0;
        commit->h_chksum_size = 0;
        RtlZeroMemory(commit->h_padding, sizeof(commit->h_padding));
        RtlZeroMemory(commit->h_chksum, sizeof(commit->h_chksum));

        KeQuerySystemTimePrecise(&li);
        /* JBD2 commit timestamps are Unix epoch (1970); KeQuerySystemTime
         * returns 1601-epoch — subtract the 11644473600s offset. */
        commit->h_commit_sec = cpu_to_be64(
            (__u64)(li.QuadPart / 10000000) - 11644473600ULL);
        commit->h_commit_nsec = cpu_to_be32((__u32)((li.QuadPart % 10000000) * 100));

        journal_commit_block_csum_set(journal, jbh);

        set_buffer_dirty(jbh);
        mark_buffer_dirty(jbh);
        set_buffer_uptodate(jbh);
        /* submit_bh consumes one reference (submit_bh_pin ends with put_bh),
         * and journal_wait_for_writes brelse's wbufs[] later.  Take an extra
         * reference so the getblk one survives until that brelse; without it
         * b_count underflows to -1 and the bh + its pinned BCB leak forever. */
        get_bh(jbh);
        err = submit_bh(WRITE, jbh);
        wbufs[nwbufs++] = jbh;
        if (err)
            goto out_wait_journal;
    }

    /* --- Phase 4: Wait for commit I/O --- */

    err = journal_wait_for_writes(wbufs, nwbufs);
    nwbufs = 0;
    if (err)
        goto out_release;

    /* Barrier: the commit record must be durable before home writes
     * begin and before any fsync waiter is told the transaction
     * committed (Linux jbd2 FUA on the commit block). */
    if (!NT_SUCCESS(Ext2DiskFlushBuffers(Vcb))) {
        err = -EIO;
        goto out_release;
    }

    /* Commit record is durable: never roll back j_head/j_free/tid after
     * this point.  Recovery may still need the journaled copy until homes
     * are checkpointed; reclaiming that range early would overwrite it. */
    commit_durable = TRUE;
    journal->j_head = head;
    journal->j_free -= nblocks;
    journal->j_transaction_sequence++;

    /* Update SB log tail AFTER the commit block is durable (not before,
     * as previously done — a crash between SB update and commit write
     * would leave recovery scanning past the valid range). */
    err = jbd2_journal_update_sb_log_tail(journal,
                                          journal->j_transaction_sequence - 1,
                                          transaction_start,
                                          0);
    if (err)
        goto out_release;

    /* --- Phase 6: Write originals to home locations --- */

    for (i = 0; i < nhome; i++) {
        err = sync_dirty_buffer(home_bufs[i]);
        if (err)
            goto out_release;
    }

    /* Barrier: home blocks must be durable before the on-disk tail
     * advance below discards the only journaled copy of them. */
    if (!NT_SUCCESS(Ext2DiskFlushBuffers(Vcb))) {
        err = -EIO;
        goto out_release;
    }

    err = jbd2_journal_update_sb_log_tail(journal,
                                          journal->j_transaction_sequence,
                                          journal->j_head,
                                          0);
    if (!err) {
        /* All home writes flushed → entire committed range is checkpointed.
         * Reclaim journal log space: advance tail to head, restore j_free. */
        unsigned long freed = journal->j_head - journal->j_tail;
        if (journal->j_head < journal->j_tail)
            freed += journal->j_last - journal->j_first;
        journal->j_free += freed;
        journal->j_tail = journal->j_head;
        journal->j_tail_sequence = journal->j_transaction_sequence;
        journal->j_flags |= JBD2_FLUSHED;
        reclaimed = TRUE;
    }

    goto out_release;

out_wait_journal:
    if (nwbufs)
        journal_wait_for_writes(wbufs, nwbufs);

out_release:
    /*
     * After a durable commit record, never roll head/free/tid back: the
     * on-disk log is the only recovery copy until homes are written.
     * Keep space reserved (j_free already reduced).  Abort after dropping
     * the mutex so jbd2_journal_abort can update the superblock safely.
     */
    {
        int abort_err = 0;

        if (err && commit_durable && !reclaimed)
            abort_err = err;
        mutex_unlock(&journal->j_checkpoint_mutex);
        kfree(c);
        if (abort_err)
            jbd2_journal_abort(journal, abort_err);
        return err;
    }

#undef desc_phys
#undef data_phys
#undef revoke_phys
#undef wbufs
#undef home_bufs
}

/*
 * Drop the buffer_head references this handle pinned in
 * __ext4_handle_dirty_metadata (one get_bh per tracked buffer).
 *
 * Call AFTER the handle's buffers have been committed (or when discarding
 * an uncommitted handle), and NEVER while holding j_checkpoint_mutex:
 * put_bh -> __brelse acquires bd_bh_lock and may issue I/O.
 */
static void ext4_handle_release_buffers(struct ext4_handle *eh)
{
    int i;
    for (i = 0; i < eh->nbuffers; i++) {
        if (eh->buffers[i])
            put_bh(eh->buffers[i]);
    }
    eh->nbuffers = 0;
}

static VOID Ext2JournalAbortVolume(PEXT2_VCB Vcb, int err);

static void ext4_abort_overflow_volume(struct ext4_handle *eh, int err)
{
    PEXT2_VCB Vcb;

    if (!eh || !eh->sb || !eh->sb->s_bdev)
        return;

    Vcb = (PEXT2_VCB)eh->sb->s_bdev->bd_priv;
    if (Vcb && Vcb->Identifier.Type == EXT2VCB &&
        Vcb->Identifier.Size == sizeof(EXT2_VCB))
        Ext2JournalAbortVolume(Vcb, err);
}

/* ==================== Public API ==================== */

static NTSTATUS Ext2FlushDirtyData(PEXT2_VCB Vcb);

handle_t *__ext4_journal_start_sb(void *icb, struct super_block *sb, unsigned int line,
                  int type, int blocks, int rsv_blocks)
{
    journal_t *journal;
    struct ext4_handle *eh;

    if (!sb) return &no_journal;

    journal = EXT4_SB(sb)->s_journal;
    if (!journal) return &no_journal;

    /* Refuse new transactions on a dead journal: every later commit fails
     * fast with -EIO (journal_commit_sync), so admitting handles would grow
     * the pending FIFO (and its pinned bh references) without bound until
     * unmount.  Mirrors jbd2 start semantics; the volume is also switched
     * read-only by Ext2JournalAbortVolume when the abort is published. */
    if (is_journal_aborted(journal))
        return (handle_t *)ERR_PTR(-EIO);

    eh = (struct ext4_handle *)kmalloc(sizeof(*eh), GFP_KERNEL);
    if (!eh) {
        return (handle_t *)ERR_PTR(-ENOMEM);
    }

    RtlZeroMemory(eh, sizeof(*eh));
    eh->h.h_buffer_credits = blocks;
    eh->h.h_ref = 1;
    eh->journal = journal;
    eh->sb = sb;
    eh->nbuffers = 0;

    /* Mark handle as valid: set h_transaction to non-NULL non-small value */
    eh->h.h_transaction = (transaction_t *)((ULONG_PTR)1);

    return &eh->h;
}

int __ext4_journal_stop(const char *where, unsigned int line, void *icb, handle_t *handle)
{
    struct ext4_handle *eh;
    struct ext4_handle *tail;
    PEXT2_IRP_CONTEXT IrpContext;
    PEXT2_VCB Vcb;
    int i, j;

    if (!ext4_handle_valid(handle))
        return 0;

    eh = to_eh(handle);
    eh->h.h_ref--;

    if (eh->h.h_ref > 0)
        return 0;

    /* If no dirty buffers and no revokes, just free and return. */
    if (eh->nbuffers == 0 && eh->nrevoked == 0) {
        kfree(eh);
        return 0;
    }

    /*
     * Try to defer: merge into VCB-level pending handle instead of
     * committing synchronously.  The pending handle is committed in
     * bulk at flush / unmount time.
     */
    IrpContext = (PEXT2_IRP_CONTEXT)icb;
    Vcb = NULL;
    if (IrpContext && IrpContext->DeviceObject) {
        PDEVICE_OBJECT dev = IrpContext->DeviceObject;
        PEXT2_VCB maybe = (PEXT2_VCB)dev->DeviceExtension;
        if (maybe && maybe->Identifier.Type == EXT2VCB &&
            maybe->Identifier.Size == sizeof(EXT2_VCB))
            Vcb = maybe;
    }

    if (Vcb) {
        LARGE_INTEGER batchDue;
        BOOLEAN wakeNow = FALSE;

        mutex_lock(&eh->journal->j_checkpoint_mutex);
        tail = (struct ext4_handle *)Vcb->PendingJournalTail;

        /* Defensive ownership check: this handle is ALREADY the pending
         * handle.  That means __ext4_journal_stop reached the same eh twice
         * (double-stop / aliased IrpContext->Handle).  Merging or freeing it
         * here would leave the pending FIFO pointing at freed heap,
         * and kjournald would free it a second time -> Ext2FreePool guard
         * corruption -> int 3 (BSOD 0x7E).  The handle is already owned by
         * the pending queue; drop this redundant stop and let kjournald
         * commit/free it exactly once. */
        {
            struct ext4_handle *queued;

            for (queued = (struct ext4_handle *)Vcb->PendingJournalHandle;
                 queued != NULL;
                 queued = queued->NextPending) {
                if (queued == eh) {
                    mutex_unlock(&eh->journal->j_checkpoint_mutex);
                    return 0;
                }
            }
        }

        if (tail &&
            (tail->nbuffers + eh->nbuffers) <= MAX_HANDLE_BUFFERS &&
            (tail->nrevoked + eh->nrevoked) <= MAX_HANDLE_REVOKES) {

            /* A buffer dirtied by this later handle cancels a revoke for
             * the same block already present in the tail transaction.  The
             * old code only filtered incoming revokes; it left an existing
             * tail revoke to shadow this same-TID descriptor during recovery.
             * Do this before duplicate buffers may be put and freed. */
            for (i = 0; i < eh->nbuffers; i++) {
                ext4_handle_cancel_revoke(tail,
                                          (__u64)eh->buffers[i]->b_blocknr);
            }

            /* Merge buffers (deduplicated).  Each eh buffer carries one
             * get_bh reference: transfer it to tail for non-duplicates.
             * Duplicates remain owned by eh and are released after dropping
             * j_checkpoint_mutex; put_bh/__brelse can flush a dirty bh even
             * when this decrement does not take b_count to zero. */
            {
                int nrelease = 0;
                int nbuffers = eh->nbuffers;

                for (i = 0; i < nbuffers; i++) {
                    int dup = 0;
                    for (j = 0; j < tail->nbuffers; j++) {
                        if (tail->buffers[j] == eh->buffers[i]) {
                            dup = 1;
                            break;
                        }
                    }

                    if (!dup)
                        tail->buffers[tail->nbuffers++] = eh->buffers[i];
                    else
                        eh->buffers[nrelease++] = eh->buffers[i];
                }

                /* Only duplicate refs are still owned by eh. */
                eh->nbuffers = nrelease;
            }

            /*
             * Merge revokes: skip blocks that were just re-dirtied in
             * this same merge (cancel-revoke for the cross-handle case:
             * free in an earlier handle, then re-allocate and dirty in
             * a later handle, all merged into the same transaction).
             * Without this, the revoke record shadows the new content
             * at recovery and the new write is silently dropped.
             */
            for (i = 0; i < eh->nrevoked; i++) {
                int skip = 0;
                for (j = 0; j < tail->nbuffers; j++) {
                    if (tail->buffers[j]->b_blocknr == eh->revoked[i]) {
                        skip = 1;
                        break;
                    }
                }
                if (!skip && !ext4_handle_has_revoke(tail, eh->revoked[i])) {
                    tail->revoked[tail->nrevoked++] = eh->revoked[i];
                }
            }

            mutex_unlock(&eh->journal->j_checkpoint_mutex);
            ext4_handle_release_buffers(eh);
            kfree(eh);
            return 0;
        }

        /* The tail is full.  Queue this transaction and wake kjournald rather
           than making the mutating caller flush data or commit metadata. */
        eh->NextPending = NULL;
        if (tail) {
            tail->NextPending = eh;
            wakeNow = TRUE;
        } else {
            Vcb->PendingJournalHandle = eh;
        }
        Vcb->PendingJournalTail = eh;
        mutex_unlock(&eh->journal->j_checkpoint_mutex);

        if (Vcb->KjournaldThread) {
            if (wakeNow) {
                KeSetEvent(&Vcb->KjournaldWake, 0, FALSE);
            } else if (InterlockedCompareExchange(&Vcb->BatchTimerArmed, 1, 0) == 0) {
                batchDue.QuadPart = (LONGLONG)-10 * 1000 * EXT2_BATCH_DELAY_MS;
                KeSetTimer(&Vcb->BatchTimer, batchDue, &Vcb->BatchDpc);
            }
        }
        return 0;
    }

    /* No VCB context — this exceptional fallback has no FIFO to overtake.
     * Normal callers always provide the VCB and use kjournald. */
    {
        int err = journal_commit_sync(eh);
        ext4_handle_release_buffers(eh);
        kfree(eh);
        return err;
    }
}

void ext4_journal_abort_handle(const char *caller, unsigned int line,
                   const char *err_fn, struct buffer_head *bh,
                   handle_t *handle, int err)
{
}

int __ext4_journal_get_write_access(const char *where, unsigned int line,
                    void *icb, handle_t *handle, struct buffer_head *bh)
{
    if (!ext4_handle_valid(handle))
        return 0;
    return 0;
}

int __ext4_forget(const char *where, unsigned int line, void *icb, handle_t *handle,
          int is_metadata, struct inode *inode,
          struct buffer_head *bh, ext4_fsblk_t blocknr)
{
    return 0;
}

int __ext4_journal_get_create_access(const char *where, unsigned int line,
                void *icb, handle_t *handle, struct buffer_head *bh)
{
    if (!ext4_handle_valid(handle))
        return 0;
    return 0;
}

int __ext4_handle_dirty_metadata(const char *where, unsigned int line,
                 void *icb, handle_t *handle, struct inode *inode,
                 struct buffer_head *bh)
{
    struct ext4_handle *eh;
    int i;

    if (!ext4_handle_valid(handle)) {
        extents_mark_buffer_dirty(bh);
        return 0;
    }

    eh = to_eh(handle);

    /* Re-dirtying a block also cancels an earlier revoke even when this
     * buffer was already tracked; do this before the dedup early return. */
    ext4_handle_cancel_revoke(eh, (__u64)bh->b_blocknr);

    /* Deduplicate: check if already tracked */
    for (i = 0; i < eh->nbuffers; i++) {
        if (eh->buffers[i] == bh) {
            extents_mark_buffer_dirty(bh);
            return 0;
        }
    }

    /* The cancel-revoke was performed before deduplication above. */

    if (eh->nbuffers >= MAX_HANDLE_BUFFERS) {
        /* Refuse an over-large transaction rather than committing part of
         * it inline.  Inline commit bypasses data=ordered and can invert
         * transaction order relative to older FIFO entries. */
        printk(KERN_ERR "Ext4Fsd: handle buffer limit exceeded\n");
        jbd2_journal_abort(eh->journal, -ENOSPC);
        ext4_abort_overflow_volume(eh, -ENOSPC);
        return -ENOSPC;
    }

    /* Pin the buffer: deferred/pending handles outlive the caller's own
     * reference, which is dropped by brelse() right after this call.  Without
     * this get_bh the buffer's b_count can fall to 0, letting the bh reaper
     * free it before kjournald/overflow/flush commits the handle -- a
     * use-after-free in journal_commit_sync (reads bh->b_data / b_blocknr).
     * Released by ext4_handle_release_buffers() after commit. */
    get_bh(bh);
    eh->buffers[eh->nbuffers++] = bh;
    extents_mark_buffer_dirty(bh);
    return 0;
}

int __ext4_handle_dirty_super(const char *where, unsigned int line,
                  handle_t *handle, struct super_block *sb)
{
    return 0;
}

int __ext4_journal_revoke_block(handle_t *handle, ext4_fsblk_t blocknr)
{
    struct ext4_handle *eh;

    if (!ext4_handle_valid(handle))
        return 0;

    eh = to_eh(handle);

    if (ext4_handle_has_revoke(eh, (__u64)blocknr)) {
        return 0;
    }

    if (eh->nrevoked >= MAX_HANDLE_REVOKES) {
        /* Refuse an over-large transaction rather than committing part of
         * it inline; a partial revoke transaction would be unsafe. */
        printk(KERN_ERR "Ext4Fsd: handle revoke limit exceeded\n");
        jbd2_journal_abort(eh->journal, -ENOSPC);
        ext4_abort_overflow_volume(eh, -ENOSPC);
        return -ENOSPC;
    }

    eh->revoked[eh->nrevoked++] = (__u64)blocknr;
    return 0;
}

/*
 * Data=ordered: flush all dirty file data to disk.
 * Called BEFORE metadata journal commit — ensures data blocks
 * referenced by metadata are physically on disk, like Linux
 * ext4 data=ordered mode.  Without this, a crash after metadata
 * commit could leave metadata pointing at stale/unwritten data.
 *
 * Safe to call from any context (kjournald, overflow path, flush).
 *
 * The FcbList is walked in batches snapshotted under FcbLock SHARED with
 * one reference taken per FCB, and the CcFlushCache calls run with the
 * lock released: holding FcbLock across a synchronous flush per modified
 * file blocked every FcbLock-exclusive waiter (create/close, the FCB
 * reaper) for the duration of each commit cycle.  The reference keeps the
 * reaper away (it skips ReferenceCount > 0 under FcbLock exclusive), so
 * the FCB stays alive without the lock.
 *
 * The batch is a stack array, so the commit path has no allocation
 * failure mode (the old pool-alloc fallback flushed inline UNDER FcbLock
 * - the exact stall this design avoids).  The last FCB of a full batch
 * keeps its reference across iterations as the resume cursor: the reaper
 * never unlinks a referenced FCB, so the node (and its list linkage)
 * stays valid for the next Anchor->Next read under FcbLock.
 *
 * The walk is bounded by a tail marker snapshotted on the first lock
 * acquisition: new FCBs are inserted at the list TAIL, so a cursor walk
 * under sustained create/write churn would otherwise chase the tail
 * forever and the commit that triggered this ordered flush would never
 * run (livelock).  FCBs created after the snapshot keep
 * FCB_FILE_MODIFIED and are flushed by the next commit cycle.
 *
 * References are dropped with a bare Ext2DerefXcb, NOT Ext2ReleaseFcb:
 * the overflow path (__ext4_journal_stop) runs in a caller thread that
 * may hold an Fcb MainResource, and Ext2ReleaseFcb at refcount 0
 * acquires FcbLock exclusive then MainResource — the ABBA order this
 * function must avoid (same precedent as Ext2Close).  An FCB deref'ed
 * to 0 here stays on FcbList with its old TsDrop until the reaper
 * frees it.
 */
#define EXT2_ORDERED_FLUSH_BATCH 64

static NTSTATUS
Ext2FlushDirtyData(PEXT2_VCB Vcb)
{
    NTSTATUS Status = STATUS_SUCCESS;
    PEXT2_FCB Anchor = NULL;
    PEXT2_FCB TailMark = NULL;
    BOOLEAN Done = FALSE;

    if (IsVcbReadOnly(Vcb))
        return STATUS_SUCCESS;

    while (!Done) {
        PEXT2_FCB Batch[EXT2_ORDERED_FLUSH_BATCH];
        PEXT2_FCB Fcb;
        PLIST_ENTRY Link;
        ULONG n = 0;
        ULONG i;

        ExAcquireResourceSharedLite(&Vcb->FcbLock, TRUE);

        if (!TailMark) {
            /* Snapshot the tail once: the reference keeps the marker
             * linked (reaper skips ReferenceCount > 0) so the walk can
             * always recognize it - even when the marker itself fails
             * the modified-file filters below. */
            if (!IsListEmpty(&Vcb->FcbList)) {
                TailMark = CONTAINING_RECORD(Vcb->FcbList.Blink, EXT2_FCB, Next);
                Ext2ReferXcb(&TailMark->ReferenceCount);
            }
        }

        Link = Anchor ? Anchor->Next.Flink : Vcb->FcbList.Flink;
        for (; Link != &Vcb->FcbList; Link = Link->Flink) {

            Fcb = CONTAINING_RECORD(Link, EXT2_FCB, Next);

            if (!IsDirectory(Fcb) &&
                !IsFlagOn(Fcb->Flags, FCB_DELETE_PENDING) &&
                Fcb->SectionObject.DataSectionObject != NULL &&
                /* Ordered mode only needs ranges whose data was actually
                 * written since the last ordered flush.  Flushing the
                 * whole file on every commit rewrites the same growing
                 * copy target over and over. */
                IsFlagOn(Fcb->Flags, FCB_FILE_MODIFIED)) {

                Ext2ReferXcb(&Fcb->ReferenceCount);
                Batch[n++] = Fcb;
            }

            if (Fcb == TailMark) {
                /* Reached the snapshot boundary: stop after this batch. */
                Done = TRUE;
                break;
            }

            if (n == EXT2_ORDERED_FLUSH_BATCH)
                break;
        }

        if (Link == &Vcb->FcbList) {
            /* List exhausted (empty when we started, or nothing left to
             * visit) - nothing further either way. */
            Done = TRUE;
        }

        ExReleaseResourceLite(&Vcb->FcbLock);

        if (n == 0)
            break;

        for (i = 0; i < n; i++) {
            NTSTATUS FlushStatus = Ext2FlushFcbOrderedData(Batch[i]);
            if (NT_SUCCESS(Status) && !NT_SUCCESS(FlushStatus)) {
                Status = FlushStatus;
            }
        }

        if (Done) {
            for (i = 0; i < n; i++) {
                Ext2DerefXcb(&Batch[i]->ReferenceCount);
            }
            break;
        }

        /* Full batch mid-walk: transfer the last reference to the cursor
         * and drop the rest.  The cursor reference keeps the node linked
         * so the next iteration can safely resume from Anchor->Next. */
        if (Anchor) {
            Ext2DerefXcb(&Anchor->ReferenceCount);
        }
        Anchor = Batch[n - 1];
        for (i = 0; i < n - 1; i++) {
            Ext2DerefXcb(&Batch[i]->ReferenceCount);
        }
    }

    if (Anchor) {
        Ext2DerefXcb(&Anchor->ReferenceCount);
    }
    if (TailMark) {
        Ext2DerefXcb(&TailMark->ReferenceCount);
    }

    return Status;
}

static struct ext4_handle *
Ext2TakePendingJournalHandle(PEXT2_VCB Vcb, journal_t *journal)
{
    struct ext4_handle *pending;

    mutex_lock(&journal->j_checkpoint_mutex);
    pending = (struct ext4_handle *)Vcb->PendingJournalHandle;
    if (pending) {
        Vcb->PendingJournalHandle = pending->NextPending;
        if (Vcb->PendingJournalHandle == NULL) {
            Vcb->PendingJournalTail = NULL;
        }
        pending->NextPending = NULL;
        Vcb->JournalCommitActive++;
    }
    mutex_unlock(&journal->j_checkpoint_mutex);

    return pending;
}

static VOID
Ext2FinishPendingJournalHandle(PEXT2_VCB Vcb, journal_t *journal)
{
    mutex_lock(&journal->j_checkpoint_mutex);
    ASSERT(Vcb->JournalCommitActive > 0);
    Vcb->JournalCommitActive--;
    mutex_unlock(&journal->j_checkpoint_mutex);
}

static VOID
Ext2RequeueJournalHandleFront(
    PEXT2_VCB Vcb,
    journal_t *journal,
    struct ext4_handle *pending
)
{
    mutex_lock(&journal->j_checkpoint_mutex);
    pending->NextPending = (struct ext4_handle *)Vcb->PendingJournalHandle;
    Vcb->PendingJournalHandle = pending;
    if (Vcb->PendingJournalTail == NULL) {
        Vcb->PendingJournalTail = pending;
    }
    mutex_unlock(&journal->j_checkpoint_mutex);
}

/*
 * Publish a fatal journal failure as volume state:
 *  - record the errno for Ext2JournalForceCommit waiters
 *  - switch the volume read-only so no new mutations reach disk without
 *    their atomic commit record (write dispatch, create and fast IO all
 *    gate on IsVcbReadOnly)
 *  - wake kjournald so its drain loop drops every queued handle
 * Idempotent; safe from any context (takes no journal locks).
 */
static VOID
Ext2JournalAbortVolume(PEXT2_VCB Vcb, int err)
{
    if (err)
        InterlockedExchange(&Vcb->JournalCommitError, err);

    /* Interlocked RMW: plain SetLongFlag read-modify-write races the
     * devctl read-only transitions and can lose this (or their) flag.
     * Returns the pre-or value, i.e. logs only on the transition. */
    {
        LONG OldFlags = InterlockedOr((LONG *)&Vcb->Flags, VCB_READ_ONLY);
        if (!(OldFlags & VCB_READ_ONLY)) {
            DEBUG(DL_ERR, ("Ext4Fsd: journal aborted (err=%d), volume switched read-only\n", err));
        }
    }

    KeSetEvent(&Vcb->KjournaldWake, 0, FALSE);
}

/*
 * Durability truth for flush/fsync paths: STATUS_SUCCESS when the journal
 * is absent or healthy; the recorded abort errno converted to NTSTATUS
 * otherwise.  Callers that early-out on IsVcbReadOnly (volume flush, bulk
 * file flush, write dispatch) must consult this instead of blindly
 * reporting success - an aborted journal means pending metadata was
 * dropped without its atomic commit, and fsync must not claim durable.
 */
NTSTATUS
Ext2JournalAbortStatus(PEXT2_VCB Vcb)
{
    journal_t *journal;
    int err;

    if (!Ext2JournalAborted(Vcb))
        return STATUS_SUCCESS;

    journal = EXT4_SB(&Vcb->sb)->s_journal;
    err = journal->j_errno ? journal->j_errno
          : (Vcb->JournalCommitError ? Vcb->JournalCommitError : -EIO);
    return Ext2WinntError(err);
}

/*
 * TRUE only when a journal exists AND it is aborted.  Used by the
 * flush-before-purge sites (cleanup, Ext2PurgeFile, no-buffering open):
 * a volume that went read-only via journal abort still holds dirty file
 * data, and that data must be flushed before the purge discards it -
 * data blocks do not need the journal (Linux keeps dirty data writeback
 * alive after errors=remount-ro).  A mount-time read-only volume cannot
 * have dirty cache (all write paths gate on IsVcbReadOnly), so those
 * sites keep skipping the flush there.
 */
BOOLEAN
Ext2JournalAborted(PEXT2_VCB Vcb)
{
    journal_t *journal;

    if (!Vcb)
        return FALSE;

    journal = EXT4_SB(&Vcb->sb)->s_journal;
    return journal ? (BOOLEAN)is_journal_aborted(journal) : FALSE;
}

/*
 * Try to commit one pending handle.
 *
 * Returns TRUE when the handle was committed and freed.  On FALSE the
 * handle is either requeued (transient failure - a later kjournald /
 * force-commit cycle retries it) or freed after a fatal failure that
 * aborted the journal (see Ext2JournalAbortVolume); callers must not
 * touch `pending` after a FALSE return.
 */
static BOOLEAN
Ext2CommitPendingJournalHandle(
    PEXT2_VCB Vcb,
    journal_t *journal,
    struct ext4_handle *pending,
    OUT int *err
)
{
    NTSTATUS Status;

    /* Fail fast once the journal is dead: drop the handle instead of
     * retrying forever - every commit would return -EIO, and the pinned
     * bh references must not outlive the FIFO. */
    if (is_journal_aborted(journal)) {
        *err = journal->j_errno ? journal->j_errno : -EIO;
        ext4_handle_release_buffers(pending);
        kfree(pending);
        Ext2FinishPendingJournalHandle(Vcb, journal);
        Ext2JournalAbortVolume(Vcb, *err);
        return FALSE;
    }

    Status = Ext2FlushDirtyData(Vcb);

    if (!NT_SUCCESS(Status)) {
        /* data=ordered: never emit the metadata commit record first.
         * Transient (CcFlushCache failure): requeue for retry. */
        Ext2RequeueJournalHandleFront(Vcb, journal, pending);
        Ext2FinishPendingJournalHandle(Vcb, journal);
        *err = Ext2LinuxError(Status);
        return FALSE;
    }

    *err = journal_commit_sync(pending);
    if (*err) {
        if (*err == -ENOMEM) {
            /* Transient (getblk / allocation): keep the handle queued
             * so a later cycle can retry.  -EINVAL (tag geometry),
             * -ENOSPC (txn does not fit), -EIO, and abort never recover
             * by retrying — requeue would pin buffers until unmount. */
            Ext2RequeueJournalHandleFront(Vcb, journal, pending);
            Ext2FinishPendingJournalHandle(Vcb, journal);
        } else {
            /* Fatal: drop the handle and fail the volume closed.
             * The buffers stay dirty in cache so the data still reaches
             * disk, just not atomically (fsck territory, same as Linux
             * after an abort). */
            ext4_handle_release_buffers(pending);
            kfree(pending);
            /* Publish the abort state BEFORE dropping the active-commit
             * count: Ext2JournalForceCommit's empty-FIFO exits treat
             * "active==0 && queue empty" as settled, so the aborted flag
             * and JournalCommitError must already be visible by then.
             * jbd2_journal_abort writes the journal superblock and must
             * run outside j_checkpoint_mutex, which we do not hold here. */
            jbd2_journal_abort(journal, *err);
            Ext2JournalAbortVolume(Vcb, *err);
            Ext2FinishPendingJournalHandle(Vcb, journal);
        }
        return FALSE;
    }

    ext4_handle_release_buffers(pending);
    kfree(pending);
    Ext2FinishPendingJournalHandle(Vcb, journal);
    return TRUE;
}

/* Teardown-only: drain the pending FIFO without committing, releasing the
 * pinned bh references and freeing the handles so nothing journal-related
 * outlives the VCB. */
static VOID
Ext2DiscardPendingJournalHandles(PEXT2_VCB Vcb, journal_t *journal)
{
    struct ext4_handle *pending;

    while ((pending = Ext2TakePendingJournalHandle(Vcb, journal)) != NULL) {
        ext4_handle_release_buffers(pending);
        kfree(pending);
        Ext2FinishPendingJournalHandle(Vcb, journal);
    }
}

/*
 * Flush and free any pending deferred journal handles on this VCB.
 * Teardown-only: called by the VCB teardown owner after kjournald has
 * stopped.  After a failed commit the remaining FIFO is discarded — a
 * requeued handle must not be retried after its VCB is being released.
 */
int
Ext2JournalFlushPending(PEXT2_VCB Vcb)
{
    struct ext4_handle *pending;
    journal_t *journal;

    if (!Vcb)
        return 0;

    journal = EXT4_SB(&Vcb->sb)->s_journal;
    if (!journal)
        return 0;

    while ((pending = Ext2TakePendingJournalHandle(Vcb, journal)) != NULL) {
        int err;
        BOOLEAN committed;

        committed = Ext2CommitPendingJournalHandle(Vcb, journal, pending, &err);

        if (err)
            printk(KERN_ERR "Ext4Fsd: journal commit failed: %d\n", err);
        InterlockedExchange(&Vcb->JournalCommitError, err);

        /* Bump sequence for any racing Ext2JournalForceCommit waiter
         * (on failure too -- the waiter reads JournalCommitError). */
        InterlockedIncrement((LONG *)&Vcb->JournalCommittedSeq);
        KeSetEvent(&Vcb->KjournaldDone, 0, FALSE);

        if (!committed) {
            /* The final teardown drain cannot retain a requeued handle:
             * its pinned bh references would outlive the VCB.  Discard the
             * remaining FIFO and make the caller preserve recovery state. */
            Ext2DiscardPendingJournalHandles(Vcb, journal);
            return err ? err : -EIO;
        }
    }

    return 0;
}

/*
 * Batch DPC: fires after BatchDelayMs from the first ext4_journal_stop.
 * Signals kjournald to commit whatever accumulated in the pending handle.
 */
static VOID
Ext2BatchDpc(PKDPC Dpc, PVOID DeferredContext, PVOID SystemArgument1, PVOID SystemArgument2)
{
    PEXT2_VCB Vcb = (PEXT2_VCB)DeferredContext;
    UNREFERENCED_PARAMETER(Dpc);
    UNREFERENCED_PARAMETER(SystemArgument1);
    UNREFERENCED_PARAMETER(SystemArgument2);

    InterlockedExchange(&Vcb->BatchTimerArmed, 0);
    KeSetEvent(&Vcb->KjournaldWake, 0, FALSE);
}

/*
 * kjournald -- dedicated journal commit thread per mounted volume.
 *
 * Wakes on:
 * - Batch timer (5s after first stop) — batches burst writes
 * - Force-commit signal (fsync/flush) — immediate commit
 * - Safety-net timeout (10s) — catches stragglers
 *
 * Commits the pending deferred journal handle in bulk.
 * No MainResource or global lock is held during commit.
 */

static VOID
Ext2KjournaldThread(PVOID Context)
{
    PEXT2_VCB Vcb = (PEXT2_VCB)Context;
    journal_t *journal;
    LARGE_INTEGER Timeout;
    struct ext4_handle *pending;

    journal = EXT4_SB(&Vcb->sb)->s_journal;
    if (!journal)
        PsTerminateSystemThread(STATUS_UNSUCCESSFUL);

    Timeout.QuadPart = (LONGLONG)-10 * 1000 * 1000 * EXT2_COMMIT_INTERVAL_SECONDS;

    /* Handshake with Ext2StartKjournald: signal that the loop is entered.
     * Without this, the first Done is only set after the first wake/timeout
     * and every mount stalled the full 2s handshake wait. */
    KeSetEvent(&Vcb->KjournaldDone, 0, FALSE);

    while (!Vcb->KjournaldStop) {

        KeWaitForSingleObject(
            &Vcb->KjournaldWake,
            Executive,
            KernelMode,
            FALSE,
            &Timeout
        );

        KeClearEvent(&Vcb->KjournaldWake);

        if (Vcb->KjournaldStop)
            break;

        while ((pending = Ext2TakePendingJournalHandle(Vcb, journal)) != NULL) {
            int err;
            BOOLEAN committed;

            committed = Ext2CommitPendingJournalHandle(Vcb, journal, pending, &err);

            if (err)
                printk(KERN_ERR "Ext4Fsd: journal commit failed: %d\n", err);
            InterlockedExchange(&Vcb->JournalCommitError, err);

            /* Bump sequence and wake any Ext2JournalForceCommit waiters
             * (on failure too -- waiters read JournalCommitError). */
            InterlockedIncrement((LONG *)&Vcb->JournalCommittedSeq);
            KeSetEvent(&Vcb->KjournaldDone, 0, FALSE);

            if (!committed) {
                LARGE_INTEGER batchDue;

                if (Vcb->KjournaldStop)
                    break;

                if (is_journal_aborted(journal)) {
                    /* Journal is dead: every remaining handle drops fast
                     * in Ext2CommitPendingJournalHandle - drain them now
                     * instead of re-arming the batch timer forever and
                     * leaving them for the 10s safety net. */
                    continue;
                }

                if (InterlockedCompareExchange(&Vcb->BatchTimerArmed, 1, 0) == 0) {
                    batchDue.QuadPart = (LONGLONG)-10 * 1000 * EXT2_BATCH_DELAY_MS;
                    KeSetTimer(&Vcb->BatchTimer, batchDue, &Vcb->BatchDpc);
                }
                break;
            }
        }
    }

    /* Ext2TearDownJournal drains the FIFO after joining this thread so
     * any final-drain failure is observed before NEEDS_RECOVERY can be
     * cleared. */
    KeSetEvent(&Vcb->KjournaldDone, 0, FALSE);
    PsTerminateSystemThread(STATUS_SUCCESS);
}

NTSTATUS
Ext2StartKjournald(PEXT2_VCB Vcb)
{
    NTSTATUS status;
    OBJECT_ATTRIBUTES oa;
    HANDLE handle = NULL;
    LARGE_INTEGER timeout;
    LARGE_INTEGER batchDelay;

    KeInitializeEvent(&Vcb->KjournaldWake, SynchronizationEvent, FALSE);
    KeInitializeEvent(&Vcb->KjournaldDone, SynchronizationEvent, FALSE);
    Vcb->KjournaldStop = FALSE;
    Vcb->KjournaldThread = NULL;
    Vcb->BatchTimerArmed = FALSE;

    KeInitializeTimer(&Vcb->BatchTimer);
    KeInitializeDpc(&Vcb->BatchDpc, Ext2BatchDpc, (PVOID)Vcb);

    InitializeObjectAttributes(&oa, NULL, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);

    status = PsCreateSystemThread(
                 &handle,
                 0,
                 &oa,
                 NULL,
                 NULL,
                 Ext2KjournaldThread,
                 (PVOID)Vcb);

    if (!NT_SUCCESS(status)) {
        DEBUG(DL_ERR, ("Ext4Fsd: failed to start kjournald: %xh\n", status));
        return status;
    }

    status = ObReferenceObjectByHandle(handle, THREAD_ALL_ACCESS, NULL, KernelMode,
                                       (PVOID *)&Vcb->KjournaldThread, NULL);
    if (!NT_SUCCESS(status)) {
        /* The worker is live but would otherwise be untracked.  Signal it
         * and wait on the still-open handle before returning to the caller,
         * so mount-failure cleanup cannot free its VCB underneath it. */
        Vcb->KjournaldStop = TRUE;
        KeSetEvent(&Vcb->KjournaldWake, 0, FALSE);
        ZwWaitForSingleObject(handle, FALSE, NULL);
        ZwClose(handle);
        return status;
    }
    ZwClose(handle);

    /* Wait for thread to enter its loop (up to 2s) */
    timeout.QuadPart = (LONGLONG)-10 * 1000 * 1000 * 2;
    KeWaitForSingleObject(&Vcb->KjournaldDone, Executive, KernelMode, FALSE, &timeout);

    DEBUG(DL_INF, ("Ext4Fsd: kjournald started (commit interval=%us, batch delay=%ums)\n",
                   EXT2_COMMIT_INTERVAL_SECONDS, EXT2_BATCH_DELAY_MS));
    return STATUS_SUCCESS;
}

VOID
Ext2StopKjournald(PEXT2_VCB Vcb)
{
    if (!Vcb->KjournaldThread)
        return;

    /* Stop first.  A worker that is already committing may rearm the batch
     * timer on a transient failure, so cancellation before the join is not
     * sufficient. */
    Vcb->KjournaldStop = TRUE;
    KeSetEvent(&Vcb->KjournaldWake, 0, FALSE);

    /*
     * Wait for the commit thread to terminate.  Wait indefinitely (Linux
     * kthread_stop semantics): the thread always exits once KjournaldStop
     * is set and KjournaldWake is signalled, unless it is blocked in a
     * synchronous commit on a hung disk.  A bounded wait here would return
     * on timeout and then free the VCB/journal while the thread still
     * dereferences Vcb as its context -- a use-after-free / BSOD.
     */
    KeWaitForSingleObject(Vcb->KjournaldThread, Executive, KernelMode, FALSE, NULL);

    /* The worker can no longer rearm the timer after the join.  Cancel and
     * drain both queued and running DPCs before the VCB is released. */
    KeCancelTimer(&Vcb->BatchTimer);
    KeFlushQueuedDpcs();
    InterlockedExchange(&Vcb->BatchTimerArmed, 0);

    ObDereferenceObject(Vcb->KjournaldThread);
    Vcb->KjournaldThread = NULL;

    DEBUG(DL_INF, ("Ext4Fsd: kjournald stopped\n"));
}

/*
 * Force an immediate journal commit for this volume.
 * Called from fsync / FlushFileBuffers / flush IRP paths.
 *
 * Signals kjournald and waits for completion via JournalCommittedSeq
 * rather than committing inline: callers (Ext2FlushFile) hold an Fcb
 * MainResource exclusive, and the commit's data=ordered step
 * (Ext2FlushDirtyData) needs Vcb->FcbLock shared — that inverts
 * the lock order against Ext2ReleaseFcb/Ext2PurgeVolume
 * (FcbLock exclusive → MainResource exclusive), risking ABBA deadlock.
 * kjournald runs without any MainResource so it can safely flush.
 *
 * JournalCommittedSeq is bumped after each commit cycle, successful
 * or not (by whichever thread did it — kjournald, overflow eviction,
 * or flush-pending); the cycle's result is published in
 * JournalCommitError.  The caller snapshots the sequence before
 * waking kjournald and loops until it advances, providing a
 * stale-signal-proof wait that also coalesces concurrent fsyncs into
 * one commit cycle, then converts JournalCommitError to NTSTATUS.
 */
NTSTATUS
Ext2JournalForceCommit(PEXT2_VCB Vcb)
{
    journal_t *journal;
    ULONG seq;
    int iterations = 0;
    LARGE_INTEGER batchWait;
    LONG waiters;

    if (!Vcb)
        return STATUS_SUCCESS;

    journal = EXT4_SB(&Vcb->sb)->s_journal;
    if (!journal)
        return STATUS_SUCCESS;

    /* Aborted journal: fail fast with the recorded error.  The fast path
     * below would otherwise return STATUS_SUCCESS once kjournald has
     * drained the FIFO - but a drain after abort dropped the pending
     * transactions instead of committing them, and this caller's fsync
     * must not report durability it does not have. */
    {
        NTSTATUS AbortStatus = Ext2JournalAbortStatus(Vcb);
        if (!NT_SUCCESS(AbortStatus))
            return AbortStatus;
    }

    /* Fast path: nothing to commit.  Return the abort status rather than
     * a blind SUCCESS: a fatal commit between the abort check above and
     * this point drains the FIFO by DROPPING handles, and this caller's
     * fsync must not report durability for a dropped transaction. */
    mutex_lock(&journal->j_checkpoint_mutex);
    if (!Vcb->PendingJournalHandle && Vcb->JournalCommitActive == 0) {
        mutex_unlock(&journal->j_checkpoint_mutex);
        return Ext2JournalAbortStatus(Vcb);
    }
    mutex_unlock(&journal->j_checkpoint_mutex);

    /*
     * fsync batching (Linux jbd2 max_batch_time): only delay when another
     * force-commit is already waiting so solo fsync is not taxed 15ms.
     * Concurrent FlushFileBuffers then join one commit (Explorer copy).
     */
    waiters = InterlockedIncrement(&Vcb->JournalForceWaiters);
    if (waiters > 1) {
        batchWait.QuadPart = (LONGLONG)-10 * 1000 * EXT2_FSYNC_BATCH_MS;
        KeDelayExecutionThread(KernelMode, FALSE, &batchWait);
    }

    /* Re-check after the batch window — another forcer may have drained.
     * Same abort caveat as the fast path: the drain may have been a fatal
     * one (handles dropped, journal aborted) inside the batch delay, so
     * report the abort status instead of claiming success. */
    mutex_lock(&journal->j_checkpoint_mutex);
    if (!Vcb->PendingJournalHandle && Vcb->JournalCommitActive == 0) {
        mutex_unlock(&journal->j_checkpoint_mutex);
        InterlockedDecrement(&Vcb->JournalForceWaiters);
        return Ext2JournalAbortStatus(Vcb);
    }
    mutex_unlock(&journal->j_checkpoint_mutex);

    /* Snapshot the current committed sequence — we'll wait until it
     * advances past this value, which means at least one commit happened
     * after our snapshot (and therefore after any metadata our caller
     * contributed to the pending handle). */
    seq = Vcb->JournalCommittedSeq;

    /* Cancel long batch timer — we want an immediate commit now. */
    KeCancelTimer(&Vcb->BatchTimer);
    Vcb->BatchTimerArmed = FALSE;

    /* Wake kjournald. */
    KeSetEvent(&Vcb->KjournaldWake, 0, FALSE);

    /* Drain the FIFO: a successful cycle for an earlier transaction does not
       make this caller's later transaction durable. */
    while (iterations < 6) {
        LARGE_INTEGER timeout;

        while (Vcb->JournalCommittedSeq == seq && iterations < 6) {
            timeout.QuadPart = (LONGLONG)-10 * 1000 * 1000 * 5;
            KeWaitForSingleObject(&Vcb->KjournaldDone, Executive,
                                  KernelMode, FALSE, &timeout);
            if (Vcb->KjournaldStop)
                break;
            iterations++;
        }

        if (Vcb->JournalCommittedSeq == seq) {
            InterlockedDecrement(&Vcb->JournalForceWaiters);
            return STATUS_IO_TIMEOUT;
        }

        if (Vcb->JournalCommitError) {
            NTSTATUS st = Ext2WinntError(Vcb->JournalCommitError);
            InterlockedDecrement(&Vcb->JournalForceWaiters);
            return st;
        }

        mutex_lock(&journal->j_checkpoint_mutex);
        if (!Vcb->PendingJournalHandle && Vcb->JournalCommitActive == 0) {
            mutex_unlock(&journal->j_checkpoint_mutex);
            InterlockedDecrement(&Vcb->JournalForceWaiters);
            /* Same TOCTOU as the pre-wait exits: a later handle in the
             * FIFO can fail fatally after we observed JournalCommitError==0
             * from an earlier successful cycle, emptying the queue by
             * dropping (not committing) this caller's transaction. */
            return Ext2JournalAbortStatus(Vcb);
        }
        mutex_unlock(&journal->j_checkpoint_mutex);

        seq = Vcb->JournalCommittedSeq;
        KeSetEvent(&Vcb->KjournaldWake, 0, FALSE);
    }

    InterlockedDecrement(&Vcb->JournalForceWaiters);
    return STATUS_IO_TIMEOUT;
}
