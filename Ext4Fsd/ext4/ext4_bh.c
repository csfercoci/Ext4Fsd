#include <ext2fs.h>
#include <linux/module.h>
#include <linux/errno.h>

/*
 * extents_bread: Read the coherent, pool-backed metadata image.
 * 
 * @sb:    the device we need to undergo buffered IO on.
 * @block: the block we want to read from.
 *
 * If the call to this routine succeeds, the pages underlying the buffer header
 * will be locked into memory, so that the buffer header returned for use is safe.
 */
struct buffer_head *
extents_bread(struct super_block *sb, sector_t block)
{
    struct buffer_head *bh = sb_getblk(sb, block);
    if (bh && bh_submit_read(bh)) {
        brelse(bh);
        bh = NULL;
    }
    return bh;
}

/*
 * extents_bwrite: Allocate a zeroed pool-backed metadata image.
 * 
 * @sb:    the device we need to undergo buffered IO on.
 * @block: the block we want to write to.
 */
struct buffer_head *
extents_bwrite(struct super_block *sb, sector_t block)
{
    struct buffer_head *bh = sb_getblk_zero(sb, block);
    if (bh) {
        RtlZeroMemory(bh->b_data, bh->b_size);
        set_buffer_uptodate(bh);
    }
    return bh;

}

/*
 * extents_mark_buffer_dirty: Mark the buffer dirtied and so
 *                            that changes will be written back.
 * 
 * @bh: The corresponding buffer header that is modified.
 */
void extents_mark_buffer_dirty(struct buffer_head *bh)
{
    set_buffer_dirty(bh);
}

/*
 * extents_brelse: Release the corresponding buffer header.
 *
 * @bh: The corresponding buffer header that is going to be freed.
 *
 * The pages underlying the buffer header will be unlocked.
 */
void extents_brelse(struct buffer_head *bh)
{
    brelse(bh);
}

/*
 * extents_bforget: Release the corresponding buffer header.
 * NOTE: The page owned by @bh will be marked invalidated.
 *
 * @bh: The corresponding buffer header that is going to be freed.
 *
 * The pages underlying the buffer header will be unlocked.
 */
void extents_bforget(struct buffer_head *bh)
{
    clear_buffer_uptodate(bh);
    bforget(bh);
}
