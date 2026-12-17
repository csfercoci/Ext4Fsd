/* Host simulation of the extracted external-xattr copy-on-write writer.
 * Real entry layout, hashing and CRC32C block checksums (physical block
 * number included); allocation, buffer and journal plumbing are mocked.
 * No concurrency is exercised: the tests prove the per-block decision,
 * refcount bookkeeping and rollback behavior of the writer itself. */
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

typedef uint8_t __u8;
typedef uint16_t __le16;
typedef uint32_t __u32;
typedef uint32_t __le32;
typedef uint64_t __u64;
typedef uint64_t __le64;
typedef uint64_t ext4_fsblk_t;
typedef uint64_t sector_t;
typedef unsigned long ULONG;
typedef long LONG;
typedef int BOOL;

#define NAME_HASH_SHIFT 5
#define VALUE_HASH_SHIFT 16
#define BLOCK_HASH_SHIFT 16
#define EXT2_XATTR_BLOCK_LOCK_COUNT 64

#define TRUE 1
#define FALSE 0
#define EIO 5
#define ENOSPC 28
#define ASSERT(x) do { if (!(x)) { fprintf(stderr, "assertion failed: %s (line %d)\n", #x, __LINE__); return 1; } } while (0)
#define DbgPrint(...) ((void)0)
#define le32_to_cpu(x) (x)
#define le16_to_cpu(x) (x)
#define cpu_to_le32(x) (x)
#define cpu_to_le16(x) (x)
#define cpu_to_le64(x) (x)

#define EXT4_XATTR_MAGIC 0xea020000u
#define EXT4_XATTR_REFCOUNT_MAX 1024u
#define EXT4_XATTR_PAD_BITS 2
#define EXT4_XATTR_PAD (1 << EXT4_XATTR_PAD_BITS)
#define EXT4_XATTR_ROUND (EXT4_XATTR_PAD - 1)

struct ext4_xattr_header {
    __le32 h_magic, h_refcount, h_blocks, h_hash, h_checksum, h_reserved[3];
};
struct ext4_xattr_ibody_header { __le32 h_magic; };
struct ext4_xattr_entry {
    __u8 e_name_len;
    __u8 e_name_index;
    __le16 e_value_offs;
    __le32 e_value_block;
    __le32 e_value_size;
    __le32 e_hash;
};
struct raw_inode { unsigned char pad[128]; uint16_t i_extra_isize; unsigned char rest[128]; };

#define EXT4_XATTR_LEN(name_len) \
    (((name_len) + EXT4_XATTR_ROUND + sizeof(struct ext4_xattr_entry)) & ~EXT4_XATTR_ROUND)
#define EXT4_XATTR_NEXT(entry) \
    ((struct ext4_xattr_entry *)((char *)(entry) + EXT4_XATTR_LEN((entry)->e_name_len)))
#define EXT4_XATTR_SIZE(size) (((size) + EXT4_XATTR_ROUND) & ~EXT4_XATTR_ROUND)
#define EXT4_XATTR_NAME(entry) ((char *)((entry) + 1))
#define EXT4_XATTR_IHDR(raw) \
    ((struct ext4_xattr_ibody_header *)((char *)(raw) + 128 + \
     ((struct raw_inode *)(raw))->i_extra_isize))
#define EXT4_XATTR_IFIRST(hdr) ((struct ext4_xattr_entry *)((hdr) + 1))
#define EXT4_XATTR_BHDR(bh) ((struct ext4_xattr_header *)(bh)->b_data)
#define EXT4_XATTR_ENTRY(ptr) ((struct ext4_xattr_entry *)(ptr))
#define EXT4_XATTR_BFIRST(bh) EXT4_XATTR_ENTRY(EXT4_XATTR_BHDR(bh) + 1)
#define EXT4_XATTR_IS_LAST_ENTRY(entry) (*(__le32 *)(entry) == 0)

struct list_head { struct list_head *next, *prev; };
static void INIT_LIST_HEAD(struct list_head *l) { l->next = l->prev = l; }
#define container_of(ptr, type, member) \
    ((type *)((char *)(ptr) - offsetof(type, member)))
#define list_for_each_entry(item, list, type, member) \
    for ((item) = container_of((list)->next, type, member); \
         &((item)->member) != (list); \
         (item) = container_of((item)->member.next, type, member))

struct ext4_xattr_item {
    BOOL in_inode;
    BOOL is_data;
    __u8 name_index;
    char *name;
    size_t name_len;
    void *data;
    size_t data_size;
    struct list_head list_node;
};

struct ext4_sb_info { __u32 s_csum_seed; void *s_journal; };
struct super_block { struct ext4_sb_info info; int csum; size_t blocksize; };
struct inode { struct super_block *i_sb; uint64_t i_file_acl; uint64_t i_blocks; };
struct buffer_head { void *b_data; sector_t b_blocknr; };
typedef struct { int h_err; } handle_t;
typedef struct { void *Handle; } IRP_CONTEXT, *PEXT2_IRP_CONTEXT;
struct mutex { int dummy; };
struct fs {
    int InodeSize;
    size_t BlockSize;
    struct super_block sb;
    struct mutex XattrBlockLocks[EXT2_XATTR_BLOCK_LOCK_COUNT];
    volatile long XattrBlockLocksReady;
};
typedef struct fs *PEXT2_VCB;
struct inode_ref { struct inode Inode; };
struct ext4_xattr_ref {
    IRP_CONTEXT *IrpContext;
    BOOL block_loaded;
    struct buffer_head *block_bh;
    struct inode_ref *inode_ref;
    void *OnDiskInode;
    BOOL IsOnDiskInodeDirty;
    BOOL dirty;
    size_t ea_size;
    size_t inode_size_rem;
    size_t block_size_rem;
    struct fs *fs;
    void *iter_arg;
    void *iter_from;
    void *root;
    struct list_head ordered_list;
};

#define EXT4_SB(sb) (&(sb)->info)
#define EXT4_BLOCK_SIZE(sb) ((sb)->blocksize)
#define ext4_has_feature_metadata_csum(sb) ((sb)->csum)
#define lock_buffer(bh) ((void)(bh))
#define unlock_buffer(bh) ((void)(bh))
#define buffer_lock_owned(bh) ((void)(bh), 0)
#define try_lock_buffer(bh) ((void)(bh), 1)

static uint32_t crc32c_bitwise(uint32_t crc, const unsigned char *p, size_t n)
{
    while (n--) {
        int i;
        crc ^= *p++;
        for (i = 0; i < 8; ++i)
            crc = (crc >> 1) ^ (0x82f63b78u & (0u - (crc & 1u)));
    }
    return crc;
}
static uint32_t ext4_chksum(struct ext4_sb_info *sbi, uint32_t crc,
                            const unsigned char *p, size_t n)
{ (void)sbi; return crc32c_bitwise(crc, p, n); }

static unsigned char old_block[1024], new_block_img[1024], raw_inode_img[256];
static struct buffer_head g_old_bh = { old_block, 77 };
static struct buffer_head g_new_bh = { new_block_img, 88 };
static handle_t handle = { 0 };
static IRP_CONTEXT ctx = { &handle };

static int alloc_calls, alloc_err;
static ext4_fsblk_t alloc_block = 88;
static int free_calls;
static ext4_fsblk_t freed_block;
static int bwrite_calls;
static int brelse_calls;
static int dirty_calls, dirty_result, dirty_fail_at;
static struct buffer_head *dirty_seen[8];
static int core_saves, tail_saves, destroy_calls;

static int ext4_xattr_inode_space(struct ext4_xattr_ref *r)
{ (void)r; return 256 - 128 - 32; }
static int ext4_xattr_block_space(struct ext4_xattr_ref *r)
{ return (int)r->fs->BlockSize; }
static int ext4_xattr_try_alloc_block(struct ext4_xattr_ref *r)
{ (void)r; ++alloc_calls; return -999; }
static int ext4_xattr_try_free_block(struct ext4_xattr_ref *r)
{ (void)r; ++free_calls; return -999; }
static ext4_fsblk_t ext4_inode_to_goal_block(struct inode *i)
{ (void)i; return 0; }
static ext4_fsblk_t ext4_new_meta_blocks(void *icb, struct inode *inode,
    ext4_fsblk_t goal, unsigned int flags, unsigned long *count, int *errp)
{
    (void)icb; (void)goal; (void)flags; (void)count;
    ++alloc_calls;
    if (alloc_err) { *errp = alloc_err; return 0; }
    inode->i_blocks += (uint64_t)(1024 >> 9);
    *errp = 0;
    return alloc_block;
}
static int ext4_free_blocks(void *icb, struct inode *inode,
    ext4_fsblk_t block, int count, int flags)
{
    (void)icb; (void)flags;
    ++free_calls;
    freed_block = block;
    inode->i_blocks -= (uint64_t)count * (1024 >> 9);
    return 0;
}
static struct buffer_head *extents_bwrite(struct super_block *sb, sector_t block)
{
    (void)sb;
    ++bwrite_calls;
    g_new_bh.b_blocknr = block;
    return &g_new_bh;
}
static void extents_brelse(struct buffer_head *b) { (void)b; ++brelse_calls; }
static int mutex_init_calls, lock_calls, unlock_calls;
static long InterlockedCompareExchange(volatile long *v, long exchange, long comparand)
{ long old = *v; if (old == comparand) *v = exchange; return old; }
static long InterlockedExchange(volatile long *v, long exchange)
{ long old = *v; *v = exchange; return old; }
static void KeStallExecutionProcessor(unsigned long us) { (void)us; }
static void mutex_init_passive(struct mutex *m) { (void)m; ++mutex_init_calls; }
static void mutex_lock(struct mutex *m) { (void)m; ++lock_calls; }
static void mutex_unlock(struct mutex *m) { (void)m; ++unlock_calls; }
static int ext2_journal_dirty_metadata(IRP_CONTEXT *c, struct buffer_head *b)
{
    (void)c;
    if (dirty_calls < 8)
        dirty_seen[dirty_calls] = b;
    ++dirty_calls;
    if (dirty_result && dirty_calls == dirty_fail_at)
        return dirty_result;
    return 0;
}
static int Ext2SaveInode(IRP_CONTEXT *c, struct fs *f, struct inode *i)
{ (void)c; (void)f; (void)i; ++core_saves; return 1; }
static int Ext2SaveInodeXattr(IRP_CONTEXT *c, struct fs *f, struct inode *i, void *p)
{ (void)c; (void)f; (void)i; (void)p; ++tail_saves; return 1; }
static void ext4_xattr_purge_items(struct ext4_xattr_ref *r) { (void)r; }
static void Ext2DestroyInode(struct fs *f, void *p)
{ (void)f; (void)p; ++destroy_calls; }

#include "xattr_cow_under_test.inc"

static void reset_counters(void)
{
    alloc_calls = alloc_err = free_calls = bwrite_calls = brelse_calls = 0;
    mutex_init_calls = lock_calls = unlock_calls = 0;
    dirty_calls = dirty_result = dirty_fail_at = 0;
    core_saves = tail_saves = destroy_calls = 0;
    freed_block = 0;
    memset(dirty_seen, 0, sizeof(dirty_seen));
}

static void setup_env(struct fs *fs, struct inode_ref *ino)
{
    memset(fs, 0, sizeof(*fs));
    fs->InodeSize = 256;
    fs->BlockSize = sizeof(old_block);
    fs->sb.csum = 1;
    fs->sb.blocksize = sizeof(old_block);
    fs->sb.info.s_csum_seed = 0x81a2b3c4u;
    fs->sb.info.s_journal = &fs->sb;
    memset(ino, 0, sizeof(*ino));
    ino->Inode.i_sb = &fs->sb;
    ino->Inode.i_file_acl = 77;
    ino->Inode.i_blocks = 2;
    memset(raw_inode_img, 0, sizeof(raw_inode_img));
    ((struct raw_inode *)raw_inode_img)->i_extra_isize = 32;
}

static void build_block(unsigned char *img, size_t size, __u32 refs,
                        const char *name, const char *val, size_t vlen)
{
    struct ext4_xattr_header *h = (struct ext4_xattr_header *)img;
    struct ext4_xattr_entry *e = (struct ext4_xattr_entry *)(h + 1);
    memset(img, 0, size);
    h->h_magic = EXT4_XATTR_MAGIC;
    h->h_refcount = refs;
    h->h_blocks = 1;
    e->e_name_len = (unsigned char)strlen(name);
    e->e_name_index = 1;
    e->e_value_offs = (__le16)(size - EXT4_XATTR_SIZE(vlen));
    e->e_value_block = 0;
    e->e_value_size = (__le32)vlen;
    memcpy(EXT4_XATTR_NAME(e), name, strlen(name));
    memcpy(img + le16_to_cpu(e->e_value_offs), val, vlen);
}

static void ref_init(struct ext4_xattr_ref *r, struct fs *fs,
                     struct inode_ref *ino, struct buffer_head *bh)
{
    memset(r, 0, sizeof(*r));
    r->IrpContext = &ctx;
    r->block_loaded = 1;
    r->block_bh = bh;
    r->inode_ref = ino;
    r->OnDiskInode = raw_inode_img;
    r->dirty = 1;
    r->fs = fs;
    INIT_LIST_HEAD(&r->ordered_list);
}

static void item_add(struct ext4_xattr_ref *r, struct ext4_xattr_item *it,
                     int in_inode, const char *name, const void *data,
                     size_t data_size)
{
    memset(it, 0, sizeof(*it));
    it->in_inode = in_inode;
    it->name_index = 1;
    it->name = (char *)name;
    it->name_len = strlen(name);
    it->data = (void *)data;
    it->data_size = data_size;
    it->list_node.next = it->list_node.prev = &it->list_node;
    it->list_node.prev = r->ordered_list.prev;
    it->list_node.next = &r->ordered_list;
    r->ordered_list.prev->next = &it->list_node;
    r->ordered_list.prev = &it->list_node;
}

int main(void)
{
    struct fs fs;
    struct inode_ref ino;
    struct ext4_xattr_ref r;
    struct ext4_xattr_item item;
    unsigned char before[1024];
    struct buffer_head probe;

    /* 1: shared block (h_refcount == 2) + external entry: COW.  The new
     * block carries the rebuilt entries with a checksum over the NEW
     * physical block number; the old block only loses one reference. */
    setup_env(&fs, &ino);
    reset_counters();
    build_block(old_block, sizeof(old_block), 2, "foo", "VAL1", 4);
    ext4_xattr_block_csum_set(&ino.Inode, &g_old_bh);
    memcpy(before, old_block, sizeof(before));
    ref_init(&r, &fs, &ino, &g_old_bh);
    item_add(&r, &item, 0, "bar", "NEW1", 4);
    ASSERT(ext4_xattr_write_to_disk(&r) == 0);
    ASSERT(lock_calls == 1 && unlock_calls == 1);
    ASSERT(mutex_init_calls == EXT2_XATTR_BLOCK_LOCK_COUNT);
    ASSERT(alloc_calls == 1 && free_calls == 0 && bwrite_calls == 1);
    ASSERT(dirty_calls == 2 && dirty_seen[0] == &g_new_bh && dirty_seen[1] == &g_old_bh);
    ASSERT(EXT4_XATTR_BHDR(&g_new_bh)->h_magic == EXT4_XATTR_MAGIC);
    ASSERT(le32_to_cpu(EXT4_XATTR_BHDR(&g_new_bh)->h_refcount) == 1);
    ASSERT(le32_to_cpu(EXT4_XATTR_BHDR(&g_new_bh)->h_blocks) == 1);
    ASSERT(EXT4_XATTR_BFIRST(&g_new_bh)->e_name_len == 3);
    ASSERT(!memcmp(EXT4_XATTR_NAME(EXT4_XATTR_BFIRST(&g_new_bh)), "bar", 3));
    ASSERT(le32_to_cpu(EXT4_XATTR_BFIRST(&g_new_bh)->e_value_size) == 4);
    ASSERT(!memcmp((char *)EXT4_XATTR_BHDR(&g_new_bh) +
                   le16_to_cpu(EXT4_XATTR_BFIRST(&g_new_bh)->e_value_offs),
                   "NEW1", 4));
    ASSERT(EXT4_XATTR_IS_LAST_ENTRY(EXT4_XATTR_NEXT(EXT4_XATTR_BFIRST(&g_new_bh))));
    /* Checksum with the new physical block number: verifies at 88 and
     * must not verify at any other block number. */
    ASSERT(ext4_xattr_block_csum_verify(&ino.Inode, &g_new_bh));
    probe = g_new_bh;
    probe.b_blocknr = 77;
    ASSERT(!ext4_xattr_block_csum_verify(&ino.Inode, &probe));
    /* Old shared block: entries untouched, one reference less, checksum
     * refreshed over its own (unchanged) physical block number. */
    ASSERT(le32_to_cpu(EXT4_XATTR_BHDR(&g_old_bh)->h_refcount) == 1);
    ASSERT(!memcmp(before + 32, old_block + 32, sizeof(before) - 32));
    ASSERT(ext4_xattr_block_csum_verify(&ino.Inode, &g_old_bh));
    ASSERT(ino.Inode.i_file_acl == 88);
    ASSERT(ino.Inode.i_blocks == 2);
    ASSERT(ext4_fs_put_xattr_ref(&r) == 0);
    ASSERT(core_saves == 1 && tail_saves == 1 && brelse_calls == 2);
    ASSERT(r.block_bh == NULL && !r.block_loaded);

    /* 2: shared block, update fits inline: detach only.  No new block,
     * no free: the peers keep the old block with one reference less. */
    setup_env(&fs, &ino);
    reset_counters();
    build_block(old_block, sizeof(old_block), 2, "foo", "VAL1", 4);
    ext4_xattr_block_csum_set(&ino.Inode, &g_old_bh);
    memcpy(before, old_block, sizeof(before));
    ref_init(&r, &fs, &ino, &g_old_bh);
    item_add(&r, &item, 1, "inl", "X", 1);
    ASSERT(ext4_xattr_write_to_disk(&r) == 0);
    ASSERT(lock_calls == 1 && unlock_calls == 1);
    ASSERT(alloc_calls == 0 && free_calls == 0 && bwrite_calls == 0);
    ASSERT(dirty_calls == 1 && dirty_seen[0] == &g_old_bh);
    ASSERT(le32_to_cpu(EXT4_XATTR_BHDR(&g_old_bh)->h_refcount) == 1);
    ASSERT(!memcmp(before + 32, old_block + 32, sizeof(before) - 32));
    ASSERT(ext4_xattr_block_csum_verify(&ino.Inode, &g_old_bh));
    ASSERT(ino.Inode.i_file_acl == 0);
    ASSERT(ino.Inode.i_blocks == 0);
    ASSERT(ext4_fs_put_xattr_ref(&r) == 0);
    ASSERT(core_saves == 1 && tail_saves == 1 && brelse_calls == 1);

    /* 3: cross-inode shared update.  First inode COWs (2 -> 1); the peer
     * then sees a private block and may rewrite it in place, without a
     * second copy-on-write. */
    setup_env(&fs, &ino);
    reset_counters();
    build_block(old_block, sizeof(old_block), 2, "foo", "VAL1", 4);
    ext4_xattr_block_csum_set(&ino.Inode, &g_old_bh);
    ref_init(&r, &fs, &ino, &g_old_bh);
    item_add(&r, &item, 0, "bar", "NEW1", 4);
    ASSERT(ext4_xattr_write_to_disk(&r) == 0);
    ASSERT(le32_to_cpu(EXT4_XATTR_BHDR(&g_old_bh)->h_refcount) == 1);
    ASSERT(ext4_fs_put_xattr_ref(&r) == 0);
    {
        struct inode_ref peer;
        struct ext4_xattr_ref r2;
        struct ext4_xattr_item item2;
        memset(&peer, 0, sizeof(peer));
        peer.Inode.i_sb = &fs.sb;
        peer.Inode.i_file_acl = 77;
        peer.Inode.i_blocks = 2;
        ref_init(&r2, &fs, &peer, &g_old_bh);
        item_add(&r2, &item2, 0, "baz", "NEW2", 4);
        ASSERT(ext4_xattr_write_to_disk(&r2) == 0);
        ASSERT(alloc_calls == 1 && bwrite_calls == 1);
        ASSERT(lock_calls == 2 && unlock_calls == 2);
        ASSERT(mutex_init_calls == EXT2_XATTR_BLOCK_LOCK_COUNT);
        ASSERT(peer.Inode.i_file_acl == 77 && peer.Inode.i_blocks == 2);
        ASSERT(le32_to_cpu(EXT4_XATTR_BHDR(&g_old_bh)->h_refcount) == 1);
        ASSERT(EXT4_XATTR_BFIRST(&g_old_bh)->e_name_len == 3);
        ASSERT(!memcmp(EXT4_XATTR_NAME(EXT4_XATTR_BFIRST(&g_old_bh)), "baz", 3));
        ASSERT(ext4_xattr_block_csum_verify(&peer.Inode, &g_old_bh));
        ASSERT(ext4_fs_put_xattr_ref(&r2) == 0);
    }

    /* 4a: COW allocation failure: nothing is mutated, nothing journaled,
     * and the handle is poisoned without partial refcount changes. */
    setup_env(&fs, &ino);
    reset_counters();
    build_block(old_block, sizeof(old_block), 2, "foo", "VAL1", 4);
    ext4_xattr_block_csum_set(&ino.Inode, &g_old_bh);
    memcpy(before, old_block, sizeof(before));
    ref_init(&r, &fs, &ino, &g_old_bh);
    item_add(&r, &item, 0, "bar", "NEW1", 4);
    alloc_err = -ENOSPC;
    handle.h_err = 0;
    ASSERT(ext4_fs_put_xattr_ref(&r) == -ENOSPC && handle.h_err == -ENOSPC);
    ASSERT(dirty_calls == 0 && free_calls == 0 && brelse_calls == 1);
    ASSERT(!memcmp(before, old_block, sizeof(before)));
    ASSERT(ino.Inode.i_file_acl == 77 && ino.Inode.i_blocks == 2);
    alloc_err = 0;

    /* 4b: new-block journal failure: old block untouched, the COW block
     * is freed again and the old buffer returns to the release path. */
    setup_env(&fs, &ino);
    reset_counters();
    build_block(old_block, sizeof(old_block), 2, "foo", "VAL1", 4);
    ext4_xattr_block_csum_set(&ino.Inode, &g_old_bh);
    memcpy(before, old_block, sizeof(before));
    ref_init(&r, &fs, &ino, &g_old_bh);
    item_add(&r, &item, 0, "bar", "NEW1", 4);
    dirty_result = -EIO;
    dirty_fail_at = 1;
    ASSERT(ext4_xattr_write_to_disk(&r) == -EIO);
    ASSERT(free_calls == 1 && freed_block == 88);
    ASSERT(brelse_calls == 1 && r.block_bh == &g_old_bh);
    ASSERT(!memcmp(before, old_block, sizeof(before)));
    ASSERT(ino.Inode.i_file_acl == 77 && ino.Inode.i_blocks == 2);
    dirty_result = dirty_fail_at = 0;

    /* 4c: old-block reference drop fails to journal: the live refcount is
     * rolled back so no peer can mistake the block for a private one. */
    setup_env(&fs, &ino);
    reset_counters();
    build_block(old_block, sizeof(old_block), 2, "foo", "VAL1", 4);
    ext4_xattr_block_csum_set(&ino.Inode, &g_old_bh);
    memcpy(before, old_block, sizeof(before));
    ref_init(&r, &fs, &ino, &g_old_bh);
    item_add(&r, &item, 0, "bar", "NEW1", 4);
    dirty_result = -EIO;
    dirty_fail_at = 2;
    ASSERT(ext4_xattr_write_to_disk(&r) == -EIO);
    ASSERT(le32_to_cpu(EXT4_XATTR_BHDR(&g_old_bh)->h_refcount) == 2);
    ASSERT(ext4_xattr_block_csum_verify(&ino.Inode, &g_old_bh));
    ASSERT(free_calls == 1 && freed_block == 88);
    ASSERT(ino.Inode.i_file_acl == 77 && ino.Inode.i_blocks == 2);
    dirty_result = dirty_fail_at = 0;

    /* 4d: corrupt shared block: validation fails before any mutation. */
    setup_env(&fs, &ino);
    reset_counters();
    build_block(old_block, sizeof(old_block), 2, "foo", "VAL1", 4);
    ext4_xattr_block_csum_set(&ino.Inode, &g_old_bh);
    memcpy(before, old_block, sizeof(before));
    old_block[64] ^= 0xff;
    ref_init(&r, &fs, &ino, &g_old_bh);
    item_add(&r, &item, 0, "bar", "NEW1", 4);
    ASSERT(ext4_xattr_write_to_disk(&r) == -EIO);
    ASSERT(lock_calls == 1 && unlock_calls == 1);
    ASSERT(alloc_calls == 0 && dirty_calls == 0);
    ASSERT(ino.Inode.i_file_acl == 77 && ino.Inode.i_blocks == 2);

    puts("PASS: external xattr COW refcount, checksum block number, detach, and rollback");
    return 0;
}
