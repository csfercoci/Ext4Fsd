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
struct ext4_handle {
    handle_t            h;
    int                 nbuffers;
    struct buffer_head  *buffers[MAX_HANDLE_BUFFERS];
    journal_t           *journal;
    struct super_block  *sb;
    int                 nrevoked;
    __u64               revoked[MAX_HANDLE_REVOKES];
    LONG64              revoke_generation[MAX_HANDLE_REVOKES];
    struct buffer_head *revoke_home[MAX_HANDLE_REVOKES];
    struct ext4_handle  *NextPending;
    LONG64              cohort;
    BOOLEAN             active;
    struct ext4_handle *NextActive;
    PETHREAD            owner;
};

static struct ext4_handle *to_eh(handle_t *handle);

struct ext2_pending_free {
    struct ext2_pending_free *next;
    struct buffer_head *bitmap;
    sector_t first;
    unsigned long count;
    LONG64 cohort;
};

int ext2_journal_pending_free(void *icb, struct buffer_head *bitmap,
                             sector_t first, unsigned long count)
{
    PEXT2_IRP_CONTEXT IrpContext = icb;
    struct ext4_handle *eh;
    struct ext2_pending_free *entry;
    journal_t *journal;
    KIRQL irql;

    if (!IrpContext || !IrpContext->Handle) {
        PEXT2_VCB Vcb = bitmap->b_bdev->bd_priv;
        if (!ExAcquireRundownProtection(&Vcb->JournalRundown))
            return -EIO;
        journal = EXT4_SB(&Vcb->sb)->s_journal;
        ExReleaseRundownProtection(&Vcb->JournalRundown);
        if (!journal)
            return 0;
        return -EINVAL;
    }
    eh = to_eh(IrpContext->Handle);
    journal = eh->journal; /* The handle owns a rundown reference. */
    if (journal->j_fs_dev->bd_priv != bitmap->b_bdev->bd_priv ||
        eh->h.h_err || is_journal_aborted(journal))
        return -EIO;
    entry = kmalloc(sizeof(*entry), GFP_NOFS);
    if (!entry) {
        eh->h.h_err = -ENOMEM;
        return -ENOMEM;
    }
    entry->bitmap = bitmap;
    entry->first = first;
    entry->count = count;
    entry->cohort = eh->cohort;
    get_bh(bitmap);
    KeAcquireSpinLock(&journal->j_pending_free_lock, &irql);
    entry->next = journal->j_pending_frees;
    journal->j_pending_frees = entry;
    KeReleaseSpinLock(&journal->j_pending_free_lock, irql);
    return 0;
}

void ext2_journal_mask_pending_frees(struct super_block *sb, sector_t first,
                                    unsigned long count, unsigned long *bits)
{
    PEXT2_VCB Vcb = sb->s_bdev->bd_priv;
    journal_t *journal;
    struct ext2_pending_free *entry;
    KIRQL irql;
    if (!ExAcquireRundownProtection(&Vcb->JournalRundown)) {
        unsigned long bit;
        /* Closing must never make pending frees look allocatable. */
        for (bit = 0; bit < count; bit++)
            set_bit((int)bit, bits);
        return;
    }
    journal = EXT4_SB(sb)->s_journal;
    if (!journal) {
        ExReleaseRundownProtection(&Vcb->JournalRundown);
        return;
    }
    KeAcquireSpinLock(&journal->j_pending_free_lock, &irql);
    for (entry = journal->j_pending_frees; entry; entry = entry->next) {
        sector_t start = max(first, entry->first);
        sector_t end = min(first + count, entry->first + entry->count);
        while (start < end) {
            set_bit((int)(start - first), bits);
            start++;
        }
    }
    KeReleaseSpinLock(&journal->j_pending_free_lock, irql);
    ExReleaseRundownProtection(&Vcb->JournalRundown);
}

void ext2_journal_release_pending_frees(journal_t *journal, LONG64 cohort, int teardown)
{
    struct ext2_pending_free **link, *entry, *release = NULL;
    KIRQL irql;
    KeAcquireSpinLock(&journal->j_pending_free_lock, &irql);
    link = (struct ext2_pending_free **)&journal->j_pending_frees;
    while ((entry = *link) != NULL) {
        if (teardown || entry->cohort <= cohort) {
            *link = entry->next;
            entry->next = release;
            release = entry;
        } else {
            link = &entry->next;
        }
    }
    KeReleaseSpinLock(&journal->j_pending_free_lock, irql);
    while ((entry = release) != NULL) {
        release = entry->next;
        put_bh(entry->bitmap);
        kfree(entry);
    }
}

static struct ext4_handle *to_eh(handle_t *handle)
{
    return (struct ext4_handle *)((char *)handle - FIELD_OFFSET(struct ext4_handle, h));
}

static int journal_wait_for_writes(struct buffer_head **bufs, int nbufs)
{
    int i;
    int err = 0;

    for (i = 0; i < nbufs; i++) {
        wait_on_buffer(bufs[i]);
        if (buffer_write_io_error(bufs[i])) {
            err = -EIO;
        }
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
    /* As in Linux JBD2, v2/v3 use h_chksum[0] and leave these fields zero. */
    h->h_chksum_type = 0;
    h->h_chksum_size = 0;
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
    /* A revoke block may contain as little as one entry. */
    unsigned long long         revoke_phys[MAX_HANDLE_REVOKES];
    /* descs + data + revokes + commit */
    struct buffer_head         *wbufs[MAX_DESC_BLOCKS + MAX_HANDLE_BUFFERS + MAX_HANDLE_REVOKES + 1];
    struct buffer_head         *home_bufs[MAX_HANDLE_BUFFERS];
};

static int journal_snapshot_superseded(struct ext4_handle *eh, struct buffer_head *bh)
{
    int i;
    if (bh->b_generation <= InterlockedCompareExchange64(
            &bh->b_journal_home->b_committed_generation, 0, 0))
        return 1;
    /* A later FIFO transaction's uncommitted free cannot remove an image
     * required by this transaction's allocation and parent-pointer updates. */
    for (i = 0; i < eh->nrevoked; i++) {
        if (eh->revoked[i] == bh->b_blocknr &&
            eh->revoke_generation[i] > bh->b_generation)
            return 1;
    }
    return 0;
}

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

restart:
    for (i = 0; i < eh->nrevoked; ) {
        struct buffer_head *home = eh->revoke_home[i];
        if (eh->revoke_generation[i] < InterlockedCompareExchange64(
                &home->b_mutation_generation, 0, 0) ||
            eh->revoke_generation[i] <= InterlockedCompareExchange64(
                &home->b_committed_generation, 0, 0)) {
            int last_revoke = --eh->nrevoked;
            eh->revoked[i] = eh->revoked[last_revoke];
            eh->revoke_home[i] = eh->revoke_home[last_revoke];
            eh->revoke_generation[i] = eh->revoke_generation[last_revoke];
            put_bh(home);
        } else {
            i++;
        }
    }
    /* STOP order is not mutation order. Drop images already superseded by
     * a durable newer image BEFORE producing tags (replay must not roll back). */
    for (i = 0; i < eh->nbuffers; ) {
        struct buffer_head *bh = eh->buffers[i];
        if (journal_snapshot_superseded(eh, bh)) {
            eh->buffers[i] = eh->buffers[--eh->nbuffers];
            put_bh(bh);
        } else {
            i++;
        }
    }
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
        desc_avail -= 16; /* first tag carries the 16-byte journal UUID */
        if (desc_avail <= 0)
            return -EINVAL;
        tags_per_desc = desc_avail / (int)tag_bytes;
    }
    if (tags_per_desc < 1)
        return -EINVAL;

    /* A revoke-only transaction has no descriptor or data tags. */
    if (eh->nbuffers > 0)
        ndesc = (eh->nbuffers + tags_per_desc - 1) / tags_per_desc;
    else
        ndesc = 0;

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

    if (journal->j_active_handles) {
        mutex_unlock(&journal->j_checkpoint_mutex);
        kfree(c);
        return -EAGAIN;
    }
    /* Another commit may have finished during scratch allocation. Restart
     * outside the mutex to prune and recalculate descriptor geometry. */
    for (i = 0; i < eh->nbuffers; i++) {
        struct buffer_head *bh = eh->buffers[i];
        if (journal_snapshot_superseded(eh, bh)) {
            mutex_unlock(&journal->j_checkpoint_mutex);
            kfree(c);
            goto restart;
        }
    }
    if (is_journal_aborted(journal)) {
        mutex_unlock(&journal->j_checkpoint_mutex);
        kfree(c);
        return -EIO;
    }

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

    /* Publish the start before any commit can become durable.  In
     * particular, a clean journal has s_start == 0 and recovery would
     * otherwise skip a committed transaction after a power loss between
     * the commit write and the later superblock update.  The helper waits
     * for the superblock write and flushes the device. */
    err = jbd2_journal_update_sb_log_tail(journal,
                                          journal->j_transaction_sequence,
                                          transaction_start,
                                          0);
    if (err)
        goto out_release;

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
            goto out_wait_journal;
        }
        if (!try_lock_buffer(jbh)) {
            brelse(jbh);
            err = -EIO;
            goto out_wait_journal;
        }

        /* Cached journal blocks can contain data from a previous cycle. */
        RtlZeroMemory(jbh->b_data, blocksize);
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

            /* Linux stores the UUID after the first tag for every format. */
            if (k == 0)
                tag_span += 16;
            else
                flags |= JBD2_FLAG_SAME_UUID;

            if (tag_ptr + tag_span > tag_end) {
                err = -EIO;
                unlock_buffer(jbh);
                brelse(jbh);
                goto out_wait_journal;
            }

            copy = sb_getblk_zero(eh->sb, (sector_t)data_phys[buf_idx + k]);
            if (!copy) {
                err = -ENOMEM;
                unlock_buffer(jbh);
                brelse(jbh);
                goto out_wait_journal;
            }
            if (!try_lock_buffer(copy)) {
                brelse(copy);
                unlock_buffer(jbh);
                brelse(jbh);
                err = -EIO;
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
            if (k == n_this - 1)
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
            clear_buffer_dirty(copy);
            get_bh(copy);
            err = submit_bh(WRITE, copy);
            wbufs[nwbufs++] = copy;
            if (err) {
                unlock_buffer(jbh);
                brelse(jbh);
                goto out_wait_journal;
            }

            home_bufs[nhome++] = bh;
        }

        journal_descriptor_block_csum_set(journal, jbh);

        set_buffer_dirty(jbh);
        mark_buffer_dirty(jbh);
        set_buffer_uptodate(jbh);
        clear_buffer_dirty(jbh);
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
            if (!try_lock_buffer(jbh)) {
                brelse(jbh);
                err = -EIO;
                goto out_wait_journal;
            }

            RtlZeroMemory(jbh->b_data, blocksize);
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
            clear_buffer_dirty(jbh);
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
        if (!try_lock_buffer(jbh)) {
            brelse(jbh);
            err = -EIO;
            goto out_wait_journal;
        }

        RtlZeroMemory(jbh->b_data, blocksize);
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
        clear_buffer_dirty(jbh);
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
    for (i = 0; i < eh->nrevoked; i++) {
        InterlockedExchange64(&eh->revoke_home[i]->b_committed_generation,
                              eh->revoke_generation[i]);
    }
    for (i = 0; i < eh->nbuffers; i++) {
        struct buffer_head *bh = eh->buffers[i];
        InterlockedExchange64(&bh->b_journal_home->b_committed_generation,
                              bh->b_generation);
    }
    journal->j_head = head;
    journal->j_free -= nblocks;
    journal->j_transaction_sequence++;

    /* --- Phase 6: Write originals to home locations --- */

    for (i = 0; i < nhome; i++) {
        set_buffer_dirty(home_bufs[i]);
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
        write_lock(&journal->j_state_lock);
        journal->j_flags |= JBD2_FLUSHED;
        write_unlock(&journal->j_state_lock);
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
 * Drop detached metadata snapshots and their live-image references.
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
    for (i = 0; i < eh->nrevoked; i++)
        put_bh(eh->revoke_home[i]);
    eh->nrevoked = 0;
}

static VOID Ext2JournalAbortVolume(PEXT2_VCB Vcb, int err);

struct ext4_force_waiter {
    struct ext4_force_waiter *next;
    KEVENT event;
};

/* Checkpoint mutex protects both predicates and the stack-owned waiter list. */
static void ext4_notify_cohort_locked(journal_t *journal)
{
    struct ext4_force_waiter *waiter;
    KeSetEvent(&journal->j_cohort_changed, 0, FALSE);
    for (waiter = journal->j_force_waiters; waiter; waiter = waiter->next)
        KeSetEvent(&waiter->event, 0, FALSE);
}

void ext2_journal_close_admission(journal_t *journal)
{
    mutex_lock(&journal->j_checkpoint_mutex);
    journal->j_closing = TRUE;
    journal->j_admission_closed = TRUE;
    ext4_notify_cohort_locked(journal);
    mutex_unlock(&journal->j_checkpoint_mutex);
}

/* Caller holds no resources required by admitted handles or their cleanup. */
void ext2_journal_wait_quiescent(journal_t *journal)
{
    for (;;) {
        mutex_lock(&journal->j_checkpoint_mutex);
        if (!journal->j_handle_users && !journal->j_force_waiters) {
            mutex_unlock(&journal->j_checkpoint_mutex);
            return;
        }
        KeClearEvent(&journal->j_cohort_changed);
        mutex_unlock(&journal->j_checkpoint_mutex);
        KeWaitForSingleObject(&journal->j_cohort_changed, Executive, KernelMode, FALSE, NULL);
    }
}

/* Staged teardown primitive: the owner must also stop/join kjournald and
 * serialize stream destruction, and must not run on a journal worker or
 * while holding any resource needed by admitted users. */
VOID Ext2JournalRundown(PEXT2_VCB Vcb)
{
    journal_t *journal = Vcb->sbi.s_journal;

    if (journal)
        ext2_journal_close_admission(journal);
    ExWaitForRundownProtectionRelease(&Vcb->JournalRundown);
}

/* Poll granularity of the bounded teardown rundown wait. */
#define EXT2_JOURNAL_RUNDOWN_POLL_MS 50

/*
 * Bounded teardown rundown used by Ext2TearDownJournal.
 *
 * Order:
 *  1. Close journal admission permanently FIRST (ext2_journal_close_
 *     admission also wakes force-commit waiters, whose fast-fail exit
 *     releases their JournalRundown references).  New starts check
 *     j_admission_closed under the checkpoint mutex after their rundown
 *     acquire and release immediately, so no waiter can wedge the drain.
 *  2. Self-wait guard: a teardown thread that itself owns an admitted
 *     handle can never see the count drain.  From the caller trace this
 *     is not reachable on the normal paths (Ext2CheckDismount,
 *     Ext2DismountVolume, the PnP removes and the FCB reaper run with no
 *     IrpContext handle; the FCB reaper never owns one; kjournald is
 *     joined before the wait), EXCEPT mount-failure unwind racing an
 *     exception that abandons a replay handle on the mounting thread.
 *     The guard converts that case into the leak path instead of a
 *     guaranteed 30-second self-wait; it is kept unconditionally as
 *     defense in depth.
 *  3. Wait for Vcb->JournalRundown references to drain, bounded.
 *     ExWaitForRundownProtectionRelease has no timeout overload, so poll
 *     the raw count and only finish with the blocking call once zero is
 *     observed (momentary racers can only transiently re-raise it); the
 *     blocking call also completes the rundown so later acquisitions
 *     fail permanently, closing the start-racer window before the
 *     journal is destroyed.
 *
 * Returns FALSE on timeout or self-wait: the journal must then be leaked
 * (never destroyed) and the failure surfaced so NEEDS_RECOVERY handling
 * continues.  Callers must hold no filesystem resource needed by an
 * admitted user while draining (same contract as Ext2JournalRundown).
 */
BOOLEAN Ext2JournalRundownBounded(PEXT2_VCB Vcb, ULONG TimeoutSeconds)
{
    journal_t *journal = Vcb->sbi.s_journal;
    struct ext4_handle *active;
    BOOLEAN self_wait = FALSE;
    LARGE_INTEGER delay;
    ULONG waited_ms = 0;

    if (journal) {
        ext2_journal_close_admission(journal);

        mutex_lock(&journal->j_checkpoint_mutex);
        for (active = (struct ext4_handle *)journal->j_active_handle_list;
             active; active = active->NextActive) {
            if (active->owner == PsGetCurrentThread()) {
                self_wait = TRUE;
                break;
            }
        }
        mutex_unlock(&journal->j_checkpoint_mutex);
        if (self_wait) {
            printk(KERN_ERR "Ext4Fsd: journal rundown on a thread owning an "
                            "active handle - journal will be leaked\n");
            return FALSE;
        }
    }

    delay.QuadPart = (LONGLONG)-10 * 1000 * EXT2_JOURNAL_RUNDOWN_POLL_MS;
    while (Vcb->JournalRundown.Count != 0) {
        if (waited_ms >= TimeoutSeconds * 1000)
            return FALSE;
        KeDelayExecutionThread(KernelMode, FALSE, &delay);
        waited_ms += EXT2_JOURNAL_RUNDOWN_POLL_MS;
    }

    ExWaitForRundownProtectionRelease(&Vcb->JournalRundown);
    return TRUE;
}

static void ext4_handle_user_release(journal_t *journal)
{
    PEXT2_VCB Vcb = journal->j_fs_dev->bd_priv;
    mutex_lock(&journal->j_checkpoint_mutex);
    ASSERT(journal->j_handle_users > 0);
    journal->j_handle_users--;
    ext4_notify_cohort_locked(journal);
    mutex_unlock(&journal->j_checkpoint_mutex);
    ExReleaseRundownProtection(&Vcb->JournalRundown);
}

/* Caller owns checkpoint mutex. Retirement follows queue publication. */
static void ext4_retire_handle_locked(struct ext4_handle *eh)
{
    if (eh->active) {
        struct ext4_handle **link = (struct ext4_handle **)&eh->journal->j_active_handle_list;
        while (*link && *link != eh)
            link = &(*link)->NextActive;
        if (*link)
            *link = eh->NextActive;
        ASSERT(eh->journal->j_active_handles > 0);
        eh->journal->j_active_handles--;
        eh->active = FALSE;
        if (!eh->journal->j_active_handles && eh->sb && eh->sb->s_bdev) {
            PEXT2_VCB Vcb = eh->sb->s_bdev->bd_priv;
            if (Vcb && !Vcb->PendingJournalHandle && !Vcb->JournalCommitActive &&
                !is_journal_aborted(eh->journal)) {
                eh->journal->j_durable_cohort = eh->journal->j_handle_cohort;
                if (!eh->journal->j_closing)
                    eh->journal->j_admission_closed = FALSE;
                InterlockedIncrement((LONG *)&Vcb->JournalCommittedSeq);
                KeSetEvent(&Vcb->KjournaldDone, 0, FALSE);
            }
            if (Vcb && Vcb->KjournaldThread &&
                (Vcb->JournalForceWaiters || eh->journal->j_admission_closed))
                KeSetEvent(&Vcb->KjournaldWake, 0, FALSE);
        }
        ext4_notify_cohort_locked(eh->journal);
    }
}

static void ext4_retire_handle(struct ext4_handle *eh)
{
    mutex_lock(&eh->journal->j_checkpoint_mutex);
    ext4_retire_handle_locked(eh);
    mutex_unlock(&eh->journal->j_checkpoint_mutex);
}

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

static LONG64 ext4_close_admission_locked(journal_t *journal)
{
    journal->j_admission_closed = TRUE;
    journal->j_closed_cohort = journal->j_handle_cohort;
    return journal->j_closed_cohort;
}

static BOOLEAN ext4_target_durable_locked(journal_t *journal, LONG64 target)
{
    return journal->j_durable_cohort >= target;
}

handle_t *__ext4_journal_start_sb(void *icb, struct super_block *sb, unsigned int line,
                  int type, int blocks, int rsv_blocks)
{
    journal_t *journal;
    struct ext4_handle *eh;
    PEXT2_VCB Vcb;

    if (!sb || !sb->s_bdev || !sb->s_bdev->bd_priv)
        return (handle_t *)ERR_PTR(-EINVAL);

    Vcb = sb->s_bdev->bd_priv;
    if (!ExAcquireRundownProtection(&Vcb->JournalRundown))
        return (handle_t *)ERR_PTR(-EIO);
    journal = EXT4_SB(sb)->s_journal;
    if (!journal) {
        ExReleaseRundownProtection(&Vcb->JournalRundown);
        /* Callers requiring no-journal operation handle that case before
         * starting. A vanished journal must not look like a real handle. */
        return (handle_t *)ERR_PTR(-EIO);
    }

    /* Refuse new transactions on a dead journal: every later commit fails
     * fast with -EIO (journal_commit_sync), so admitting handles would grow
     * the pending FIFO (and its pinned bh references) without bound until
     * unmount.  Mirrors jbd2 start semantics; the volume is also switched
     * read-only by Ext2JournalAbortVolume when the abort is published. */
    if (is_journal_aborted(journal)) {
        ExReleaseRundownProtection(&Vcb->JournalRundown);
        return (handle_t *)ERR_PTR(-EIO);
    }

    eh = (struct ext4_handle *)kmalloc(sizeof(*eh), GFP_KERNEL);
    if (!eh) {
        ExReleaseRundownProtection(&Vcb->JournalRundown);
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

    /* A mutator may already hold filesystem locks. Never wait behind commit
     * I/O here: the dispatch caller can retry outside those locks. */
    if (!mutex_trylock_passive(&journal->j_checkpoint_mutex)) {
        kfree(eh);
        ExReleaseRundownProtection(&Vcb->JournalRundown);
        return (handle_t *)ERR_PTR(-EAGAIN);
    }
    if (is_journal_aborted(journal)) {
        mutex_unlock(&journal->j_checkpoint_mutex);
        kfree(eh);
        ExReleaseRundownProtection(&Vcb->JournalRundown);
        return (handle_t *)ERR_PTR(-EIO);
    }
    if (journal->j_closing) {
        mutex_unlock(&journal->j_checkpoint_mutex);
        kfree(eh);
        ExReleaseRundownProtection(&Vcb->JournalRundown);
        return (handle_t *)ERR_PTR(-EIO);
    }
    if (journal->j_admission_closed) {
        mutex_unlock(&journal->j_checkpoint_mutex);
        kfree(eh);
        ExReleaseRundownProtection(&Vcb->JournalRundown);
        return (handle_t *)ERR_PTR(-EAGAIN);
    }
    if (!journal->j_active_handles)
        journal->j_handle_cohort++;
    eh->cohort = journal->j_handle_cohort;
    journal->j_active_handles++;
    journal->j_handle_users++;
    eh->active = TRUE;
    eh->owner = PsGetCurrentThread();
    eh->NextActive = journal->j_active_handle_list;
    journal->j_active_handle_list = eh;
    mutex_unlock(&journal->j_checkpoint_mutex);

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

    if (eh->h.h_err || is_journal_aborted(eh->journal)) {
        int err = eh->h.h_err ? eh->h.h_err : -EIO;
        journal_t *journal = eh->journal;
        jbd2_journal_abort(eh->journal, err);
        ext4_abort_overflow_volume(eh, err);
        ext4_retire_handle(eh);
        ext4_handle_release_buffers(eh);
        kfree(eh);
        ext4_handle_user_release(journal);
        return err;
    }

    /* If no dirty buffers and no revokes, just free and return. */
    if (eh->nbuffers == 0 && eh->nrevoked == 0) {
        journal_t *journal = eh->journal;
        ext4_retire_handle(eh);
        kfree(eh);
        ext4_handle_user_release(journal);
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
    /* Mount replay's IrpContext still names the filesystem device. The
     * handle's block device is the authoritative volume owner. */
    if (eh->sb && eh->sb->s_bdev) {
        PEXT2_VCB owner = eh->sb->s_bdev->bd_priv;
        if (owner && owner->Identifier.Type == EXT2VCB &&
            owner->Identifier.Size == sizeof(EXT2_VCB))
            Vcb = owner;
    }

    if (Vcb) {
        LARGE_INTEGER batchDue;
        BOOLEAN wakeNow = FALSE;
        journal_t *journal = eh->journal;

        /* Mount orphan replay precedes kjournald. Drain older FIFO entries
         * first; never use this inline path under normal filesystem locks. */
        if (eh->h.h_sync && !Vcb->KjournaldThread) {
            int err;
            journal_t *journal = eh->journal;
            mutex_lock(&journal->j_checkpoint_mutex);
            Vcb->JournalCommitActive++;
            mutex_unlock(&journal->j_checkpoint_mutex);
            ext4_retire_handle(eh);
            err = Ext2JournalFlushPending(Vcb);
            if (!err)
                err = Ext2LinuxError(Ext2FlushDirtyData(Vcb));
            if (!err)
                err = journal_commit_sync(eh);
            if (!err)
                ext2_journal_release_pending_frees(eh->journal, eh->cohort, 0);
            if (err) {
                jbd2_journal_abort(eh->journal, err);
                Ext2JournalAbortVolume(Vcb, err);
            }
            ext4_handle_release_buffers(eh);
            kfree(eh);
            mutex_lock(&journal->j_checkpoint_mutex);
            Vcb->JournalCommitActive--;
            if (!err && !Vcb->PendingJournalHandle && !journal->j_active_handles)
                journal->j_durable_cohort = journal->j_handle_cohort;
            ext4_notify_cohort_locked(journal);
            mutex_unlock(&journal->j_checkpoint_mutex);
            ext4_handle_user_release(journal);
            return err;
        }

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
            tail->cohort = eh->cohort;

            /* A buffer dirtied by this later handle cancels a revoke for
             * the same block already present in the tail transaction.  The
             * old code only filtered incoming revokes; it left an existing
             * tail revoke to shadow this same-TID descriptor during recovery.
             * Do this before duplicate buffers may be put and freed. */
            /* Merge by home block, keeping the later snapshot. Superseded
             * snapshots stay owned by eh until the checkpoint lock drops. */
            {
                int nrelease = 0;
                int nbuffers = eh->nbuffers;

                for (i = 0; i < nbuffers; i++) {
                    int dup = 0;
                    for (j = 0; j < tail->nbuffers; j++) {
                        if (tail->buffers[j]->b_blocknr == eh->buffers[i]->b_blocknr) {
                            if (eh->buffers[i]->b_generation > tail->buffers[j]->b_generation) {
                                struct buffer_head *old = tail->buffers[j];
                                tail->buffers[j] = eh->buffers[i];
                                eh->buffers[i] = old;
                            }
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
                for (j = 0; j < tail->nrevoked; j++) {
                    if (tail->revoked[j] == eh->revoked[i])
                        break;
                }
                if (j == tail->nrevoked) {
                    tail->revoked[j] = eh->revoked[i];
                    tail->revoke_home[j] = eh->revoke_home[i];
                    tail->revoke_generation[j] = eh->revoke_generation[i];
                    tail->nrevoked++;
                    eh->revoke_home[i] = NULL;
                } else if (eh->revoke_generation[i] > tail->revoke_generation[j]) {
                    tail->revoke_generation[j] = eh->revoke_generation[i];
                }
            }

            journal_t *journal = eh->journal;
            ext4_retire_handle_locked(eh);
            mutex_unlock(&eh->journal->j_checkpoint_mutex);
            ext4_handle_release_buffers(eh);
            kfree(eh);
            ext4_handle_user_release(journal);
            return 0;
        }

        /* The tail is full.  Queue this transaction and wake kjournald rather
           than making the mutating caller flush data or commit metadata. */
        if (tail && tail->cohort == eh->cohort) {
            journal_t *journal = eh->journal;
            /* Splitting overlapping handles can commit one shared bitmap
             * without the other handle's inode/extent counterparts. */
            write_lock(&eh->journal->j_state_lock);
            eh->journal->j_flags |= JBD2_ABORT;
            if (!eh->journal->j_errno)
                eh->journal->j_errno = -ENOSPC;
            write_unlock(&eh->journal->j_state_lock);
            ext4_retire_handle_locked(eh);
            mutex_unlock(&eh->journal->j_checkpoint_mutex);
            jbd2_journal_update_sb_errno(eh->journal);
            Ext2JournalAbortVolume(Vcb, -ENOSPC);
            ext4_handle_release_buffers(eh);
            kfree(eh);
            ext4_handle_user_release(journal);
            return -ENOSPC;
        }
        eh->NextPending = NULL;
        if (tail) {
            tail->NextPending = eh;
            wakeNow = TRUE;
        } else {
            Vcb->PendingJournalHandle = eh;
        }
        Vcb->PendingJournalTail = eh;
        ext4_retire_handle_locked(eh);
        mutex_unlock(&eh->journal->j_checkpoint_mutex);

        if (Vcb->KjournaldThread) {
            if (wakeNow) {
                KeSetEvent(&Vcb->KjournaldWake, 0, FALSE);
            } else if (InterlockedCompareExchange(&Vcb->BatchTimerArmed, 1, 0) == 0) {
                batchDue.QuadPart = (LONGLONG)-10 * 1000 * EXT2_BATCH_DELAY_MS;
                KeSetTimer(&Vcb->BatchTimer, batchDue, &Vcb->BatchDpc);
            }
        }
        ext4_handle_user_release(journal);
        return 0;
    }

    /* No VCB context — this exceptional fallback has no FIFO to overtake.
     * Normal callers always provide the VCB and use kjournald. */
    {
        int err;
        journal_t *journal = eh->journal;
        ext4_retire_handle(eh);
        err = journal_commit_sync(eh);
        ext4_handle_release_buffers(eh);
        kfree(eh);
        ext4_handle_user_release(journal);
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
    struct buffer_head *copy;
    LONG64 generation;
    int i;

    if (!ext4_handle_valid(handle)) {
        return ext2_journal_dirty_metadata(icb, bh);
    }

    eh = to_eh(handle);

    /* Mutations have already occurred in the live pool image. Even if
     * snapshot allocation/validation fails, release must not write it home. */
    bh->b_journal_managed = TRUE;
    clear_buffer_dirty(bh);
    if (eh->h.h_err || is_journal_aborted(eh->journal))
        return eh->h.h_err ? eh->h.h_err : -EIO;
    generation = InterlockedIncrement64(&bh->b_mutation_generation);

    /* Re-dirtying a block also cancels an earlier revoke even when this
     * buffer was already tracked; do this before the dedup early return. */
    /* A later capture generation cancels older revokes at commit pruning. */

    /* Deduplicate: check if already tracked */
    for (i = 0; i < eh->nbuffers; i++) {
        if (eh->buffers[i]->b_blocknr == bh->b_blocknr) {
            RtlCopyMemory(eh->buffers[i]->b_data, bh->b_data, bh->b_size);
            eh->buffers[i]->b_generation = generation;
            clear_buffer_dirty(bh);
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

    /* Freeze this handle's image, pinning the live pool BH for coherent reads.
     * Later handles may mutate the live image, never this queued snapshot. */
    copy = clone_metadata_bh(bh);
    if (!copy) {
        eh->h.h_err = -ENOMEM;
        return -ENOMEM;
    }
    eh->buffers[eh->nbuffers++] = copy;
    copy->b_generation = generation;
    clear_buffer_dirty(bh);
    return 0;
}

int ext2_journal_dirty_metadata(void *icb, struct buffer_head *bh)
{
    PEXT2_VCB Vcb = bh->b_bdev->bd_priv;
    journal_t *journal;
    handle_t *handle;
    int err, stoperr;
    PEXT2_IRP_CONTEXT IrpContext = icb;

    if (IrpContext && IrpContext->Handle) {
        handle = IrpContext->Handle;
        err = __ext4_handle_dirty_metadata("", 0, icb, handle, NULL, bh);
        if (err && !handle->h_err)
            handle->h_err = err;
        return err;
    }

    if (!ExAcquireRundownProtection(&Vcb->JournalRundown)) {
        bh->b_journal_managed = TRUE;
        clear_buffer_dirty(bh);
        return -EIO;
    }
    journal = EXT4_SB(&Vcb->sb)->s_journal;
    if (IsVcbReadOnly(Vcb) || (!journal && Vcb->JournalCommitError)) {
        bh->b_journal_managed = TRUE;
        clear_buffer_dirty(bh);
        err = Vcb->JournalCommitError ? Vcb->JournalCommitError : -EROFS;
        goto out;
    }
    if (!journal) {
        if (atomic_read(&bh->b_journal_refs)) {
            err = -EIO;
            goto out;
        }
        bh->b_journal_managed = FALSE;
        mark_buffer_dirty(bh);
        err = 0;
        goto out;
    }
    handle = __ext4_journal_start_sb(icb, &Vcb->sb, 0, 0, 1, 0);
    if (IS_ERR(handle)) {
        bh->b_journal_managed = TRUE;
        clear_buffer_dirty(bh);
        err = PTR_ERR(handle);
        goto out;
    }
    err = __ext4_handle_dirty_metadata("", 0, icb, handle, NULL, bh);
    if (err)
        handle->h_err = err;
    /* Recovery's SaveSuper + sync_blockdev precedes kjournald. There must
     * be no deferred snapshot left for a BH-only flush to silently skip. */
    if (!Vcb->KjournaldThread)
        handle->h_sync = 1;
    stoperr = __ext4_journal_stop("", 0, icb, handle);
    if (!err)
        err = stoperr;
out:
    ExReleaseRundownProtection(&Vcb->JournalRundown);
    return err;
}

int __ext4_handle_dirty_super(const char *where, unsigned int line,
                  handle_t *handle, struct super_block *sb)
{
    return 0;
}

int __ext4_journal_revoke_block(handle_t *handle, ext4_fsblk_t blocknr)
{
    struct ext4_handle *eh;
    struct buffer_head *home;
    int slot;

    if (!ext4_handle_valid(handle))
        return 0;

    eh = to_eh(handle);

    for (slot = 0; slot < eh->nrevoked; slot++)
        if (eh->revoked[slot] == (__u64)blocknr)
            break;
    if (slot < eh->nrevoked) {
        home = eh->revoke_home[slot];
        eh->revoke_generation[slot] = InterlockedIncrement64(&home->b_mutation_generation);
        InterlockedExchange64(&home->b_revoke_generation, eh->revoke_generation[slot]);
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

    home = sb_getblk_zero(eh->sb, blocknr);
    if (!home) {
        eh->h.h_err = -ENOMEM;
        return -ENOMEM;
    }
    home->b_journal_managed = TRUE;
    clear_buffer_dirty(home);
    eh->revoked[eh->nrevoked] = (__u64)blocknr;
    eh->revoke_home[eh->nrevoked] = home;
    eh->revoke_generation[eh->nrevoked] =
        InterlockedIncrement64(&home->b_mutation_generation);
    InterlockedExchange64(&home->b_revoke_generation,
                          eh->revoke_generation[eh->nrevoked]);
    eh->nrevoked++;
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
    if (!journal->j_admission_closed &&
        (journal->j_active_handles || Vcb->PendingJournalHandle)) {
        ext4_close_admission_locked(journal);
    }
    /* Do not detach a cohort while one of its mutators can still merge.
     * An aborted journal may discard snapshots even with handles active. */
    pending = journal->j_active_handles && !is_journal_aborted(journal)
              ? NULL : (struct ext4_handle *)Vcb->PendingJournalHandle;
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
    if (!Vcb->JournalCommitActive && !Vcb->PendingJournalHandle &&
        !journal->j_active_handles && !is_journal_aborted(journal)) {
        /* Any empty cohorts after the last dirty cohort are now durable too. */
        journal->j_durable_cohort = journal->j_handle_cohort;
        if (!journal->j_closing)
            journal->j_admission_closed = FALSE;
    }
    ext4_notify_cohort_locked(journal);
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
 * Idempotent; called at PASSIVE_LEVEL without the checkpoint mutex.
 */
static VOID
Ext2JournalAbortVolume(PEXT2_VCB Vcb, int err)
{
    journal_t *journal;
    /* Unlike JournalCommitError, this latch must not be cleared by a later
     * successful or retryable commit. */
    InterlockedCompareExchange(&Vcb->JournalFatalError, err ? err : -EIO, 0);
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
    /* Abort also changes every force waiter's completion predicate. */
    if (ExAcquireRundownProtection(&Vcb->JournalRundown)) {
        journal = EXT4_SB(&Vcb->sb)->s_journal;
        if (journal) {
            mutex_lock(&journal->j_checkpoint_mutex);
            ext4_notify_cohort_locked(journal);
            mutex_unlock(&journal->j_checkpoint_mutex);
        }
        ExReleaseRundownProtection(&Vcb->JournalRundown);
    }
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

    if (!Vcb)
        return STATUS_SUCCESS;

    err = (int)InterlockedCompareExchange(&Vcb->JournalFatalError, 0, 0);
    if (err)
        return Ext2WinntError(err);

    if (!ExAcquireRundownProtection(&Vcb->JournalRundown))
        return STATUS_DELETE_PENDING;
    journal = EXT4_SB(&Vcb->sb)->s_journal;
    if (!journal) {
        /* Detached journal (teardown): the recorded commit/teardown error
         * must still surface — a leaked journal implies uncommitted state. */
        err = Vcb->JournalCommitError;
        ExReleaseRundownProtection(&Vcb->JournalRundown);
        return err ? Ext2WinntError(err) : STATUS_SUCCESS;
    }
    if (!is_journal_aborted(journal)) {
        ExReleaseRundownProtection(&Vcb->JournalRundown);
        return STATUS_SUCCESS;
    }
    read_lock(&journal->j_state_lock);
    err = journal->j_errno ? journal->j_errno
          : (Vcb->JournalCommitError ? Vcb->JournalCommitError : -EIO);
    read_unlock(&journal->j_state_lock);
    InterlockedCompareExchange(&Vcb->JournalFatalError, err, 0);
    ExReleaseRundownProtection(&Vcb->JournalRundown);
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
    BOOLEAN aborted;

    if (!Vcb)
        return FALSE;

    if (InterlockedCompareExchange(&Vcb->JournalFatalError, 0, 0) != 0)
        return TRUE;

    if (!ExAcquireRundownProtection(&Vcb->JournalRundown))
        return TRUE;
    journal = EXT4_SB(&Vcb->sb)->s_journal;
    aborted = journal ? (BOOLEAN)is_journal_aborted(journal)
                      : (Vcb->JournalCommitError != 0);
    ExReleaseRundownProtection(&Vcb->JournalRundown);
    return aborted;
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
        read_lock(&journal->j_state_lock);
        *err = journal->j_errno ? journal->j_errno : -EIO;
        read_unlock(&journal->j_state_lock);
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
        if (*err == -ENOMEM || *err == -EAGAIN) {
            /* Transient (getblk / allocation): keep the handle queued
             * so a later cycle can retry.  -EINVAL (tag geometry),
             * -ENOSPC (txn does not fit), -EIO, and abort never recover
             * by retrying — requeue would pin buffers until unmount. */
            Ext2RequeueJournalHandleFront(Vcb, journal, pending);
            Ext2FinishPendingJournalHandle(Vcb, journal);
        } else {
            /* Fatal: discard private metadata and fail the volume closed.
             * Only a durable committed log may supply recovery home writes. */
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

    ext2_journal_release_pending_frees(journal, pending->cohort, 0);
    mutex_lock(&journal->j_checkpoint_mutex);
    if (journal->j_durable_cohort < pending->cohort)
        journal->j_durable_cohort = pending->cohort;
    mutex_unlock(&journal->j_checkpoint_mutex);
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

    mutex_lock(&journal->j_checkpoint_mutex);
    if (journal->j_active_handles) {
        mutex_unlock(&journal->j_checkpoint_mutex);
        return -EAGAIN;
    }
    mutex_unlock(&journal->j_checkpoint_mutex);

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
            mutex_lock(&journal->j_checkpoint_mutex);
            ext4_notify_cohort_locked(journal);
            mutex_unlock(&journal->j_checkpoint_mutex);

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

    /* The events are initialized before mount-time orphan replay. */
    KeClearEvent(&Vcb->KjournaldWake);
    KeClearEvent(&Vcb->KjournaldDone);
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
 * Force the closed cohort without holding MainResource, FcbLock, s_gd_lock,
 * bd_bh_lock or any resource needed by an admitted mutator or ordered flush.
 * The caller must protect the VCB and journal lifetime across this call.
 * Each waiter owns an event linked under the checkpoint mutex; the durable
 * cohort/abort predicates and event reset are inspected under that mutex.
 */
NTSTATUS
Ext2JournalForceCommit(PEXT2_VCB Vcb)
{
    journal_t *journal;
    LARGE_INTEGER deadline;
    LONG64 target;
    NTSTATUS status = STATUS_SUCCESS;
    struct ext4_force_waiter waiter, **link;

    if (!Vcb)
        return STATUS_SUCCESS;

    {
        LONG fatal = InterlockedCompareExchange(&Vcb->JournalFatalError, 0, 0);
        if (fatal)
            return Ext2WinntError((int)fatal);
    }

    if (!ExAcquireRundownProtection(&Vcb->JournalRundown))
        return STATUS_DELETE_PENDING;
    journal = EXT4_SB(&Vcb->sb)->s_journal;
    if (!journal) {
        LONG err = InterlockedCompareExchange(&Vcb->JournalCommitError, 0, 0);
        ExReleaseRundownProtection(&Vcb->JournalRundown);
        return err ? Ext2WinntError((int)err) : STATUS_SUCCESS;
    }

    /* Waiting on the caller's own open handle cannot make progress. */
    mutex_lock(&journal->j_checkpoint_mutex);
    {
        struct ext4_handle *active;
        for (active = journal->j_active_handle_list; active; active = active->NextActive) {
            if (active->owner == PsGetCurrentThread()) {
                mutex_unlock(&journal->j_checkpoint_mutex);
                ExReleaseRundownProtection(&Vcb->JournalRundown);
                return STATUS_CANT_WAIT;
            }
        }
    }
    if (journal->j_closing) {
        mutex_unlock(&journal->j_checkpoint_mutex);
        ExReleaseRundownProtection(&Vcb->JournalRundown);
        return STATUS_DELETE_PENDING;
    }
    if (is_journal_aborted(journal)) {
        mutex_unlock(&journal->j_checkpoint_mutex);
        status = Ext2JournalAbortStatus(Vcb);
        ExReleaseRundownProtection(&Vcb->JournalRundown);
        return status;
    }
    KeInitializeEvent(&waiter.event, NotificationEvent, FALSE);
    waiter.next = journal->j_force_waiters;
    journal->j_force_waiters = &waiter;
    InterlockedIncrement(&Vcb->JournalForceWaiters);
    target = ext4_close_admission_locked(journal);
    if (!journal->j_active_handles && !Vcb->PendingJournalHandle &&
        !Vcb->JournalCommitActive) {
        journal->j_durable_cohort = journal->j_handle_cohort;
        journal->j_admission_closed = FALSE;
    }
    mutex_unlock(&journal->j_checkpoint_mutex);
    KeCancelTimer(&Vcb->BatchTimer);
    InterlockedExchange(&Vcb->BatchTimerArmed, 0);
    KeSetEvent(&Vcb->KjournaldWake, 0, FALSE);
    KeQuerySystemTime(&deadline);
    deadline.QuadPart += (LONGLONG)30 * 1000 * 1000 * 10;
    for (;;) {
        mutex_lock(&journal->j_checkpoint_mutex);
        if (is_journal_aborted(journal))
            status = Ext2WinntError(journal->j_errno ? journal->j_errno : -EIO);
        else if (ext4_target_durable_locked(journal, target))
            status = STATUS_SUCCESS;
        else if (journal->j_closing || Vcb->KjournaldStop)
            status = STATUS_DELETE_PENDING;
        else if (Vcb->JournalCommitError)
            status = Ext2WinntError(Vcb->JournalCommitError);
        else {
            KeClearEvent(&waiter.event);
            mutex_unlock(&journal->j_checkpoint_mutex);
            status = KeWaitForSingleObject(&waiter.event, Executive, KernelMode, FALSE, &deadline);
            if (status != STATUS_TIMEOUT)
                continue;
            status = STATUS_IO_TIMEOUT;
            mutex_lock(&journal->j_checkpoint_mutex);
            if (is_journal_aborted(journal))
                status = Ext2WinntError(journal->j_errno ? journal->j_errno : -EIO);
            else if (ext4_target_durable_locked(journal, target))
                status = STATUS_SUCCESS;
        }
        link = (struct ext4_force_waiter **)&journal->j_force_waiters;
        while (*link && *link != &waiter)
            link = &(*link)->next;
        if (*link)
            *link = waiter.next;
        InterlockedDecrement(&Vcb->JournalForceWaiters);
        ext4_notify_cohort_locked(journal);
        mutex_unlock(&journal->j_checkpoint_mutex);
        ExReleaseRundownProtection(&Vcb->JournalRundown);
        return status;
    }
}
