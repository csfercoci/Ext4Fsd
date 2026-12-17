/* Host simulation of extracted xattr fetch, writer, and reference release. */
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <errno.h>

#define TRUE 1
#define FALSE 0
#define ASSERT(x) do { if (!(x)) { fprintf(stderr, "assertion failed: %s\n", #x); return 1; } } while (0)
#define DbgPrint(...) ((void)0)
#define le32_to_cpu(x) (x)
#define cpu_to_le32(x) (x)
#define EXT4_XATTR_MAGIC 0xea020000u
#define EXT4_XATTR_REFCOUNT_MAX 1024u
#define EXT4_XATTR_SIZE(n) (((n) + 3) & ~3u)
#define EXT4_XATTR_LEN(n) (((n) + 19) & ~3u)
typedef int BOOL;
typedef uint32_t __u32;
typedef uint64_t __u64;
typedef uint64_t ext4_fsblk_t;
typedef uint64_t sector_t;
typedef struct { int h_err; } handle_t;
typedef struct { void *Handle; } IRP_CONTEXT;
struct inode { sector_t i_file_acl; __u64 i_blocks; };
struct ext4_xattr_ibody_header { uint32_t h_magic; };
struct ext4_xattr_header { uint32_t h_magic, h_refcount, h_blocks, h_hash, h_reserved[3]; };
struct ext4_xattr_entry { unsigned char bytes[16]; };
struct ext4_xattr_item { int in_inode; size_t data_size, name_len; char *name; void *data; };
struct buffer_head { void *b_data; sector_t b_blocknr; };
struct super_block { void *s_journal; };
struct fs { int InodeSize, BlockSize; struct super_block sb; };
struct inode_ref { struct inode Inode; };
struct mutex { int dummy; };
struct list { struct ext4_xattr_item *item; };
struct ext4_xattr_ref {
    IRP_CONTEXT *IrpContext;
    struct fs *fs;
    struct inode_ref *inode_ref;
    unsigned char *OnDiskInode;
    struct buffer_head *block_bh;
    struct list ordered_list;
    int dirty, block_loaded, IsOnDiskInodeDirty;
};
#define EXT4_SB(sb) (sb)
#define EXT4_XATTR_IHDR(inode) ((struct ext4_xattr_ibody_header *)((inode) + 128))
#define EXT4_XATTR_IFIRST(h) ((struct ext4_xattr_entry *)((h) + 1))
#define EXT4_XATTR_BHDR(bh) ((struct ext4_xattr_header *)(bh)->b_data)
#define EXT4_XATTR_BFIRST(bh) ((struct ext4_xattr_entry *)(EXT4_XATTR_BHDR(bh) + 1))
#define EXT4_XATTR_NAME(e) ((char *)(e) + sizeof(*(e)))
#define EXT4_XATTR_NEXT(e) ((struct ext4_xattr_entry *)((char *)(e) + 20))
#define list_for_each_entry(item, list, type, member) \
    for ((item) = (list)->item; (item) != NULL; (item) = NULL)

static unsigned char block[1024], new_block_img[1024];
static struct buffer_head bh = {block, 42};
static struct buffer_head bh2 = {new_block_img, 88};
static struct mutex lock_token;
static int allocs, frees, core_saves, tail_saves, releases, forgets;
static int inline_fetches, block_fetches, validator_result, dirty_calls, dirty_result;
static int core_save_result = 1;
static int new_allocs, new_frees, bwrite_calls, lock_calls, unlock_calls;
static ext4_fsblk_t freed_block;
static int ext4_xattr_inode_space(struct ext4_xattr_ref *r) { return r->fs->InodeSize - 128; }
static int ext4_xattr_block_space(struct ext4_xattr_ref *r) { return r->fs->BlockSize; }
static int ext4_xattr_validate_entries(void *base, size_t size, size_t first)
{ (void)base; (void)size; (void)first; return validator_result; }
static int ext4_xattr_inode_fetch(struct ext4_xattr_ref *r) { (void)r; ++inline_fetches; return 0; }
static int ext4_xattr_block_fetch(struct ext4_xattr_ref *r) { (void)r; ++block_fetches; return 0; }
static int ext4_xattr_block_csum_verify(struct inode *i, struct buffer_head *b)
{ (void)i; (void)b; return 1; }
static int ext4_xattr_try_alloc_block(struct ext4_xattr_ref *r)
{ ++allocs; r->inode_ref->Inode.i_file_acl = 42; r->inode_ref->Inode.i_blocks += 2; r->block_bh = &bh; r->block_loaded = 1; return 0; }
static int ext4_xattr_try_free_block(struct ext4_xattr_ref *r)
{ ++frees; r->inode_ref->Inode.i_file_acl = 0; r->inode_ref->Inode.i_blocks -= 2; r->block_loaded = 0; r->block_bh = NULL; return 0; }
static ext4_fsblk_t ext4_inode_to_goal_block(struct inode *i) { (void)i; return 0; }
static ext4_fsblk_t ext4_new_meta_blocks(void *icb, struct inode *inode,
    ext4_fsblk_t goal, unsigned int flags, unsigned long *count, int *errp)
{
    (void)icb; (void)goal; (void)flags; (void)count;
    ++new_allocs;
    inode->i_blocks += 2;
    *errp = 0;
    return 88;
}
static int ext4_free_blocks(void *icb, struct inode *inode,
    ext4_fsblk_t block, int count, int flags)
{
    (void)icb; (void)flags;
    ++new_frees;
    freed_block = block;
    inode->i_blocks -= (unsigned long long)count * 2;
    return 0;
}
static struct buffer_head *extents_bwrite(struct super_block *sb, sector_t block)
{ (void)sb; ++bwrite_calls; bh2.b_blocknr = block; return &bh2; }
static struct mutex *ext4_xattr_block_lock(struct ext4_xattr_ref *r, ext4_fsblk_t block)
{ (void)r; (void)block; ++lock_calls; return &lock_token; }
static void ext4_xattr_block_unlock(struct mutex *m) { (void)m; ++unlock_calls; }
static void ext4_xattr_set_block_header(struct ext4_xattr_ref *r)
{ struct ext4_xattr_header *h = EXT4_XATTR_BHDR(r->block_bh); h->h_magic = EXT4_XATTR_MAGIC; h->h_refcount = h->h_blocks = 1; }
static void ext4_xattr_set_inode_entry(struct ext4_xattr_item *i, struct ext4_xattr_ibody_header *h, struct ext4_xattr_entry *e, void *p)
{ (void)i; (void)h; (void)e; (void)p; }
static void ext4_xattr_set_block_entry(struct ext4_xattr_item *i, struct ext4_xattr_header *h, struct ext4_xattr_entry *e, void *p)
{ (void)i; (void)h; (void)e; (void)p; }
static void ext4_xattr_compute_hash(struct ext4_xattr_header *h, struct ext4_xattr_entry *e) { (void)h; (void)e; }
static void ext4_xattr_rehash(struct ext4_xattr_header *h, struct ext4_xattr_entry *e) { (void)h; (void)e; }
static void ext4_xattr_block_csum_set(struct inode *i, struct buffer_head *b) { (void)i; (void)b; }
static int ext2_journal_dirty_metadata(IRP_CONTEXT *c, struct buffer_head *b) { (void)c; (void)b; ++dirty_calls; return dirty_result; }
static int Ext2SaveInode(IRP_CONTEXT *c, struct fs *f, struct inode *i) { (void)c; (void)f; (void)i; ++core_saves; return core_save_result; }
static int Ext2SaveInodeXattr(IRP_CONTEXT *c, struct fs *f, struct inode *i, void *p)
{ (void)c; (void)i; (void)p; ++tail_saves; return f->InodeSize > 128; }
static void extents_brelse(struct buffer_head *b) { (void)b; ++releases; }
static void extents_bforget(struct buffer_head *b) { (void)b; ++forgets; }
static void ext4_xattr_purge_items(struct ext4_xattr_ref *r) { (void)r; }
static void Ext2DestroyInode(struct fs *f, void *p) { (void)f; (void)p; }
#include "xattr_write_under_test.inc"

static void stamp_header(__u32 refs)
{
    struct ext4_xattr_header *h = EXT4_XATTR_BHDR(&bh);
    memset(block, 0, sizeof(block));
    h->h_magic = EXT4_XATTR_MAGIC;
    h->h_refcount = refs;
    h->h_blocks = 1;
}

int main(void)
{
    unsigned char raw[256], before[1024], data[4] = {1, 2, 3, 4};
    struct fs fs = {128, 1024, {NULL}};
    struct inode_ref inode = {{0, 0}};
    handle_t handle = {0};
    IRP_CONTEXT ctx = {&handle};
    struct ext4_xattr_item item = {0, 4, 1, "a", data};
    struct ext4_xattr_ref r = {&ctx, &fs, &inode, raw, NULL, {&item}, 1, 0, 0};

    memset(raw, 0x5a, sizeof(raw));
    memcpy(before, raw, sizeof(raw));
    ASSERT(ext4_xattr_write_to_disk(&r) == -EOPNOTSUPP);
    ASSERT(!allocs && !dirty_calls && !memcmp(raw, before, sizeof(raw)));
    fs.sb.s_journal = &fs;
    ASSERT(ext4_fs_put_xattr_ref(&r) == 0);
    ASSERT(allocs == 1 && inode.Inode.i_file_acl == 42 && inode.Inode.i_blocks == 2);
    ASSERT(core_saves == 1 && tail_saves == 0 && dirty_calls == 1 && releases == 1);

    fs.sb.s_journal = NULL;
    r = (struct ext4_xattr_ref){&ctx, &fs, &inode, raw, &bh, {NULL}, 1, 1, 0};
    stamp_header(1);
    memcpy(before, block, sizeof(block));
    ASSERT(ext4_fs_put_xattr_ref(&r) == -EOPNOTSUPP);
    ASSERT(frees == 0 && inode.Inode.i_file_acl == 42 && !memcmp(before, block, sizeof(block)) && forgets == 0);
    r = (struct ext4_xattr_ref){&ctx, &fs, &inode, raw, &bh, {&item}, 1, 1, 0};
    ASSERT(ext4_fs_put_xattr_ref(&r) == -EOPNOTSUPP && !memcmp(before, block, sizeof(block)));

    /* Shared block (h_refcount == 2) with only inline entries: detach.
     * The peers keep the block; it must not be freed or rewritten. */
    fs.sb.s_journal = &fs;
    stamp_header(2);
    memcpy(before, block, sizeof(block));
    r = (struct ext4_xattr_ref){&ctx, &fs, &inode, raw, &bh, {NULL}, 1, 1, 0};
    ASSERT(ext4_fs_put_xattr_ref(&r) == 0);
    ASSERT(frees == 0 && new_allocs == 0 && new_frees == 0);
    ASSERT(EXT4_XATTR_BHDR(&bh)->h_refcount == 1);
    ASSERT(!memcmp(before + 8, block + 8, sizeof(block) - 8));
    ASSERT(inode.Inode.i_file_acl == 0 && inode.Inode.i_blocks == 0);

    /* Sole owner (h_refcount == 1) with no entries left: real free. */
    inode.Inode.i_file_acl = 42;
    inode.Inode.i_blocks = 2;
    stamp_header(1);
    r = (struct ext4_xattr_ref){&ctx, &fs, &inode, raw, &bh, {NULL}, 1, 1, 0};
    ASSERT(ext4_fs_put_xattr_ref(&r) == 0 && frees == 1);

    fs.InodeSize = 256;
    item.in_inode = 1;
    item.data_size = 124;
    memset(raw, 0x5a, sizeof(raw));
    memcpy(before, raw, sizeof(raw));
    r = (struct ext4_xattr_ref){&ctx, &fs, &inode, raw, NULL, {&item}, 1, 0, 0};
    ASSERT(ext4_xattr_write_to_disk(&r) == -EOPNOTSUPP && !memcmp(raw, before, sizeof(raw)));
    memset(raw, 0x5a, sizeof(raw));
    r = (struct ext4_xattr_ref){&ctx, &fs, &inode, raw, NULL, {NULL}, 0, 0, 0};
    ASSERT(ext4_xattr_fetch(&r) == 0 && inline_fetches == 0);
    EXT4_XATTR_IHDR(raw)->h_magic = EXT4_XATTR_MAGIC;
    validator_result = -EIO;
    ASSERT(ext4_xattr_fetch(&r) == -EIO && inline_fetches == 0);
    validator_result = 0;
    ASSERT(ext4_xattr_fetch(&r) == 0 && inline_fetches == 1);
    fs.sb.s_journal = NULL;
    item.data_size = 4;
    r = (struct ext4_xattr_ref){&ctx, &fs, &inode, raw, NULL, {&item}, 1, 0, 0};
    ASSERT(ext4_fs_put_xattr_ref(&r) == 0 && tail_saves == 1);

    /* Two inodes may hold the same external image.  A shared block with
     * external entries copy-on-writes into a fresh block and only drops
     * one reference on the old image; the entries there are never
     * rewritten.  A missing journal handle still fails before mutation. */
    {
        struct inode_ref peer = {{42, 2}};
        int release_before = releases;
        int dirty_before = dirty_calls;
        int free_before = frees;
        fs.sb.s_journal = &fs;
        inode.Inode.i_file_acl = 42;
        inode.Inode.i_blocks = 2;
        item.in_inode = 0;
        stamp_header(2);
        memcpy(before, block, sizeof(block));
        r = (struct ext4_xattr_ref){NULL, &fs, &peer, raw, &bh, {&item}, 1, 1, 0};
        ASSERT(ext4_fs_put_xattr_ref(&r) == -EIO);
        ASSERT(releases == release_before + 1 && forgets == 0);
        ASSERT(!memcmp(before, block, sizeof(block)));
        ASSERT(peer.Inode.i_file_acl == 42 && peer.Inode.i_blocks == 2);

        r = (struct ext4_xattr_ref){&ctx, &fs, &inode, raw, &bh, {&item}, 1, 1, 0};
        ASSERT(ext4_fs_put_xattr_ref(&r) == 0);
        ASSERT(new_allocs == 1 && bwrite_calls == 1 && new_frees == 0 && frees == free_before);
        ASSERT(dirty_calls == dirty_before + 2);
        ASSERT(EXT4_XATTR_BHDR(&bh)->h_refcount == 1);
        ASSERT(!memcmp(before + 8, block + 8, sizeof(block) - 8));
        ASSERT(inode.Inode.i_file_acl == 88 && inode.Inode.i_blocks == 2);
        ASSERT(releases == release_before + 3);

        /* Peer now owns the old block alone (refcount 1): in-place
         * rewrite, no second copy-on-write. */
        r = (struct ext4_xattr_ref){&ctx, &fs, &peer, raw, &bh, {&item}, 1, 1, 0};
        ASSERT(ext4_fs_put_xattr_ref(&r) == 0);
        ASSERT(new_allocs == 1 && frees == free_before);
        ASSERT(peer.Inode.i_file_acl == 42 && peer.Inode.i_blocks == 2);
    }

    /* An external rewrite or final inode-save failure aborts the handle and
     * releases the BH without invoking the write-through forget helper. */
    stamp_header(1);
    item.in_inode = 0;
    inode.Inode.i_file_acl = 42;
    inode.Inode.i_blocks = 2;
    dirty_result = -EIO;
    handle.h_err = 0;
    r = (struct ext4_xattr_ref){&ctx, &fs, &inode, raw, &bh, {&item}, 1, 1, 0};
    ASSERT(ext4_fs_put_xattr_ref(&r) == -EIO && handle.h_err == -EIO && forgets == 0);
    ASSERT(inode.Inode.i_file_acl == 42 && inode.Inode.i_blocks == 2);
    dirty_result = 0;
    handle.h_err = 0;
    core_save_result = 0;
    r = (struct ext4_xattr_ref){&ctx, &fs, &inode, raw, &bh, {&item}, 1, 1, 0};
    ASSERT(ext4_fs_put_xattr_ref(&r) == -EIO && handle.h_err == -EIO && forgets == 0);
    ASSERT(inode.Inode.i_file_acl == 42 && inode.Inode.i_blocks == 2);
    puts("PASS: xattr guards, COW refcount accounting, and mocked failure release");
    return 0;
}
