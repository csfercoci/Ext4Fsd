/* Actual Ext2FreeBlock with a small simulated bitmap and metadata store. */
#include <stdio.h>
#include <string.h>
#include <limits.h>
#define IN
#define TRUE 1
#define FALSE 0
typedef int BOOLEAN;
#define MAXULONG ULONG_MAX
#define DEBUG(level, args) ((void)0)
#define DbgBreak() ((void)0)
#define STATUS_SUCCESS 0
#define STATUS_UNSUCCESSFUL (-1)
#define STATUS_DISK_CORRUPT_ERROR (-2)
#define STATUS_INSUFFICIENT_RESOURCES (-3)
#define STATUS_IO_DEVICE_ERROR (-4)
#define NT_SUCCESS(x) ((x) >= 0)
#define min(a,b) ((a) < (b) ? (a) : (b))
#define TOTAL_BLOCKS (Vcb->total)
#define EXT2_FIRST_DATA_BLOCK (Vcb->first)
#define BLOCKS_PER_GROUP (Vcb->per_group)

typedef unsigned long ULONG, *PULONG;
typedef unsigned long long ULONGLONG, ext4_fsblk_t, ext3_fsblk_t;
typedef unsigned int __u32;
typedef int NTSTATUS;
typedef struct { int h_err; } handle_t;
typedef struct { handle_t *Handle; } IRP_CONTEXT, *PEXT2_IRP_CONTEXT;
struct super_block { int unused; };
struct buffer_head { ULONG bits; char *b_data; };
typedef struct { ULONG free; } EXT2_GROUP_DESC, *PEXT2_GROUP_DESC;
typedef struct {
    struct super_block sb;
    struct { ULONG s_groups_count; } sbi;
    ULONGLONG total;
    ULONG first, per_group;
    int MetaBlock;
} EXT2_VCB, *PEXT2_VCB;
typedef struct { PULONG data; ULONG size; } RTL_BITMAP;

static EXT2_GROUP_DESC groups[2];
static struct buffer_head bitmaps[2];
static unsigned int metadata_calls, locks, revoke_calls;
static int fail_bitmap_block, fail_read_block;

#include "group_geometry_under_test.inc"

static void ExAcquireResourceExclusiveLite(int *lock, int wait) { (void)lock; (void)wait; ++locks; }
static void ExReleaseResourceLite(int *lock) { (void)lock; --locks; }
static void fini_bh(struct buffer_head **bh) { *bh = NULL; }
static PEXT2_GROUP_DESC ext4_get_group_desc(struct super_block *sb, ULONG group, struct buffer_head **bh)
{ (void)sb; (void)bh; return group < 2 ? &groups[group] : NULL; }
static ext4_fsblk_t ext4_block_bitmap(struct super_block *sb, PEXT2_GROUP_DESC gd)
{ (void)sb; return (ext4_fsblk_t)(gd - groups + 1); }
static struct buffer_head *sb_getblk(struct super_block *sb, ext4_fsblk_t block)
{ (void)sb; return block != (ext4_fsblk_t)fail_bitmap_block && block >= 1 && block <= 2 ? &bitmaps[(unsigned int)block - 1] : NULL; }
static int buffer_uptodate(struct buffer_head *bh) { return bh - bitmaps + 1 != fail_read_block; }
static int bh_submit_read(struct buffer_head *bh) { return bh - bitmaps + 1 == fail_read_block ? -3 : 0; }
static NTSTATUS Ext2WinntError(int error) { return error; }
static int Ext2LinuxError(int error) { return error; }
static int ext2_journal_pending_free(void *ctx, struct buffer_head *bh,
                                    ULONGLONG first, ULONG count)
{ (void)ctx; (void)bh; (void)first; (void)count; return 0; }
static void RtlInitializeBitMap(RTL_BITMAP *bm, PULONG bits, ULONG size) { bm->data = bits; bm->size = size; }
static void RtlClearBits(RTL_BITMAP *bm, ULONG start, ULONG count)
{ ULONG i; for (i = start; i < start + count; ++i) *bm->data &= ~(1UL << i); }
static void RtlSetBits(RTL_BITMAP *bm, ULONG start, ULONG count)
{ ULONG i; for (i = start; i < start + count; ++i) *bm->data |= 1UL << i; }
static ULONG RtlNumberOfClearBits(RTL_BITMAP *bm)
{ ULONG i, n = 0; for (i = 0; i < bm->size; ++i) if (!(*bm->data & (1UL << i))) ++n; return n; }
static ext3_fsblk_t ext4_free_blks_count(struct super_block *sb, PEXT2_GROUP_DESC gd)
{ (void)sb; return gd->free; }
static void ext4_free_blks_set(struct super_block *sb, PEXT2_GROUP_DESC gd, __u32 count)
{ (void)sb; gd->free = count; }
static NTSTATUS Ext2DirtyMetadata(PEXT2_IRP_CONTEXT ctx, PEXT2_VCB vcb, struct buffer_head *bh)
{ (void)ctx; (void)vcb; (void)bh; ++metadata_calls; return STATUS_SUCCESS; }
static void Ext2ApplyGroupBlkDelta(PEXT2_VCB vcb, ext3_fsblk_t old, ext3_fsblk_t new_count)
{ (void)vcb; (void)old; (void)new_count; }
static int Ext2SaveSuper(PEXT2_IRP_CONTEXT ctx, PEXT2_VCB vcb) { (void)ctx; (void)vcb; return TRUE; }
static void ext4_block_bitmap_csum_set(struct super_block *sb, ULONG group, PEXT2_GROUP_DESC gd, struct buffer_head *bh)
{ (void)sb; (void)group; (void)gd; (void)bh; }
static int Ext2SaveGroup(PEXT2_IRP_CONTEXT ctx, PEXT2_VCB vcb, ULONG group)
{ (void)ctx; (void)vcb; (void)group; return TRUE; }
static NTSTATUS Ext2JournalRevokeBlock(PEXT2_IRP_CONTEXT ctx, ULONGLONG block)
{ (void)block; if (ctx && ctx->Handle) ++revoke_calls; return STATUS_SUCCESS; }
static int Ext2RemoveBlockExtent(PEXT2_VCB vcb, void *owner, ULONG block, ULONG count)
{ (void)vcb; (void)owner; (void)block; (void)count; return TRUE; }

#include "free_block_under_test.inc"

int main(void)
{
    EXT2_VCB vcb = {0};
    NTSTATUS status;
    handle_t handle = {0};
    IRP_CONTEXT context = {&handle};
    vcb.total = 17; vcb.first = 1; vcb.per_group = 8; vcb.sbi.s_groups_count = 2;
    bitmaps[0].bits = bitmaps[1].bits = 0xff;
    bitmaps[0].b_data = (char *)&bitmaps[0].bits;
    bitmaps[1].b_data = (char *)&bitmaps[1].bits;
    if (Ext2FreeBlock(NULL, &vcb, 0, 1) != STATUS_DISK_CORRUPT_ERROR ||
        Ext2FreeBlock(NULL, &vcb, 17, 1) != STATUS_DISK_CORRUPT_ERROR ||
        Ext2FreeBlock(NULL, &vcb, 16, 2) != STATUS_DISK_CORRUPT_ERROR ||
        Ext2FreeBlock(NULL, &vcb, 16, 0) != STATUS_SUCCESS ||
        bitmaps[0].bits != 0xff || bitmaps[1].bits != 0xff || metadata_calls || locks) {
        fputs("FAIL: invalid range modified bitmap or returned incorrect status\n", stderr);
        return 1;
    }
    vcb.total = 0x100000010ULL;
    if (Ext2FreeBlock(NULL, &vcb, MAXULONG, 2) != STATUS_DISK_CORRUPT_ERROR || metadata_calls || locks) {
        fputs("FAIL: 32-bit block range wrapped\n", stderr);
        return 1;
    }
    vcb.total = 17;
    vcb.sbi.s_groups_count = 1;
    if (Ext2FreeBlock(NULL, &vcb, 9, 1) != STATUS_DISK_CORRUPT_ERROR || metadata_calls || locks) {
        fputs("FAIL: nonexistent group accepted\n", stderr);
        return 1;
    }
    vcb.sbi.s_groups_count = 2;
    status = Ext2FreeBlock(NULL, &vcb, 7, 4);
    if (status != STATUS_SUCCESS || bitmaps[0].bits != 0x3f || bitmaps[1].bits != 0xfc ||
        groups[0].free != 2 || groups[1].free != 2 || metadata_calls != 2 || locks) {
        fprintf(stderr, "FAIL: cross-group free status=%d bitmaps=%lx/%lx metadata=%u\n",
                status, bitmaps[0].bits, bitmaps[1].bits, metadata_calls);
        return 1;
    }
    bitmaps[0].bits = bitmaps[1].bits = 0xff;
    fail_bitmap_block = 2;
    status = Ext2FreeBlock(&context, &vcb, 7, 4);
    if (status != STATUS_INSUFFICIENT_RESOURCES || !handle.h_err ||
        bitmaps[0].bits != 0x3f || bitmaps[1].bits != 0xff || locks)
        return 1;
    fail_bitmap_block = 0; fail_read_block = 2; handle.h_err = 0;
    bitmaps[0].bits = bitmaps[1].bits = 0xff;
    status = Ext2FreeBlock(&context, &vcb, 7, 4);
    if (status != -3 || !handle.h_err || bitmaps[0].bits != 0x3f ||
        bitmaps[1].bits != 0xff || locks)
        return 1;

    /* Revoke policy: data-only frees never revoke; the metadata wrapper
     * revokes every block. */
    fail_read_block = 0; handle.h_err = 0;
    bitmaps[0].bits = bitmaps[1].bits = 0xff;
    revoke_calls = 0;
    status = Ext2FreeBlockEx(&context, &vcb, 7, 4, FALSE);
    if (status != STATUS_SUCCESS || bitmaps[0].bits != 0x3f ||
        bitmaps[1].bits != 0xfc || revoke_calls != 0 || locks)
        return 1;
    bitmaps[0].bits = bitmaps[1].bits = 0xff;
    status = Ext2FreeBlock(&context, &vcb, 7, 4);
    if (status != STATUS_SUCCESS || bitmaps[0].bits != 0x3f ||
        bitmaps[1].bits != 0xfc || revoke_calls != 4 || locks)
        return 1;
    puts("PASS: invalid ranges, cross-group free, revoke policy for data and metadata frees");
    return 0;
}
