#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef uint32_t ULONG, *PULONG;
typedef uint64_t ULONGLONG;
typedef int64_t LONGLONG;
typedef uint64_t sector_t;
typedef int NTSTATUS;
typedef int BOOLEAN;
typedef struct handle { int h_err; } handle_t;
typedef struct context { handle_t *Handle; } *PEXT2_IRP_CONTEXT;
typedef struct inode { uint64_t i_blocks; ULONG i_ino; ULONG i_mode; ULONG i_flags; } INODE;
typedef struct mcb { INODE Inode; int Flags; int Extents; int MetaExts; } *PEXT2_MCB;
typedef struct vcb { struct { int unused; } sb; int bd; ULONG max_blocks_per_layer[4]; } *PEXT2_VCB;
struct buffer_head { void *b_data; };

#define S_ISREG(m) (((m) & 0170000) == 0100000)
#define EXT4_JOURNAL_DATA_FL 0x00004000
#define EXT4_MOUNT_DATA_FLAGS 0x0C00
#define EXT4_MOUNT_JOURNAL_DATA 0x0400

#define IN
#define TRUE 1
#define FALSE 0
#define STATUS_SUCCESS 0
#define STATUS_INVALID_DEVICE_STATE (-1)
#define STATUS_FILE_CORRUPT_ERROR (-2)
#define STATUS_UNEXPECTED_IO_ERROR (-3)
#define STATUS_NOT_SUPPORTED (-4)
#define NT_SUCCESS(x) ((x) >= 0)
#define BLOCK_BITS 10
#define BLOCK_SIZE 1024
#define TOTAL_BLOCKS 1000
#define EXT4_SB(sb) (&sbi)
#define ASSERT(x) ((void)0)
#define UNREFERENCED_PARAMETER(x) ((void)(x))
#define RtlZeroMemory(p, n) memset((p), 0, (n))
#define MCB_ZONE_INITED 1
#define IsZoneInited(m) (((m)->Flags & MCB_ZONE_INITED) != 0)
#define ClearFlag(f, b) ((f) &= ~(b))
static struct { void *s_journal; ULONG s_mount_opt; } sbi;
static ULONG data[256];
static struct buffer_head buffer = { data };
static int frees, dirty_calls, read_calls;
static ULONG freed_block;
static int data_frees, meta_frees;
static NTSTATUS Ext2FreeBlockEx(PEXT2_IRP_CONTEXT ctx, PEXT2_VCB vcb, ULONG block, ULONG count, BOOLEAN revoke)
{ (void)ctx; (void)vcb; frees++; freed_block = block; assert(count == 1);
  if (revoke) meta_frees++; else data_frees++; return STATUS_SUCCESS; }
static NTSTATUS Ext2FreeBlock(PEXT2_IRP_CONTEXT ctx, PEXT2_VCB vcb, ULONG block, ULONG count)
{ return Ext2FreeBlockEx(ctx, vcb, block, count, TRUE); }
static int Ext2LinuxError(NTSTATUS status) { return status; }
static int Ext2RemoveBlockExtent(PEXT2_VCB v, PEXT2_MCB m, ULONG b, ULONG n)
{ (void)v; (void)m; (void)b; (void)n; return 1; }
static int Ext2RemoveMcbMetaExts(PEXT2_VCB v, PEXT2_MCB m, ULONG b, ULONG n)
{ (void)v; (void)m; (void)b; (void)n; return 1; }
static void Ext2ClearAllExtents(int *p) { (void)p; }
static void DbgBreak(void) { assert(0); }
static struct buffer_head *sb_getblk(void *sb, sector_t block)
{ (void)sb; (void)block; read_calls++; return &buffer; }
static int bh_submit_read(struct buffer_head *bh) { (void)bh; return 0; }
static NTSTATUS Ext2IndirectDirty(PEXT2_IRP_CONTEXT ctx, struct buffer_head *bh)
{ (void)ctx; (void)bh; dirty_calls++; return STATUS_SUCCESS; }
static void brelse(struct buffer_head *bh) { (void)bh; }

#include "indirect_under_test.inc"

int main(void)
{
    struct vcb v = {0};
    struct mcb m = {0};
    handle_t handle = {0};
    struct context ctx = { &handle };
    ULONG extra, blocks[2];
    NTSTATUS status;
    sbi.s_journal = &sbi;
    m.Inode.i_mode = 0100644;
    v.max_blocks_per_layer[1] = 256;
    v.max_blocks_per_layer[2] = 65536;

    blocks[0] = 1000; extra = 1; m.Inode.i_blocks = 2;
    status = Ext2TruncateBlock(&ctx, &v, &m, 0, 0, 1, 1, blocks, &extra);
    assert(status == STATUS_FILE_CORRUPT_ERROR && blocks[0] == 1000);
    assert(!read_calls && !frees && handle.h_err == status);

    handle.h_err = 0; blocks[0] = 50; data[0] = 1000; extra = 1;
    status = Ext2TruncateBlock(&ctx, &v, &m, 0, 0, 2, 1, blocks, &extra);
    assert(status == STATUS_FILE_CORRUPT_ERROR && blocks[0] == 50 && data[0] == 1000);
    assert(read_calls == 1 && dirty_calls == 1 && !frees && handle.h_err == status);

    handle.h_err = 0; blocks[0] = 20; extra = 1; m.Inode.i_blocks = 1;
    status = Ext2TruncateBlock(&ctx, &v, &m, 0, 0, 0, 1, blocks, &extra);
    assert(status == STATUS_FILE_CORRUPT_ERROR && blocks[0] == 20);
    assert(!frees && m.Inode.i_blocks == 1 && handle.h_err == status);

    handle.h_err = 0; blocks[0] = 20; blocks[1] = 30; extra = 2;
    m.Inode.i_blocks = 2;
    status = Ext2TruncateBlock(&ctx, &v, &m, 0, 0, 0, 2, blocks, &extra);
    assert(status == STATUS_FILE_CORRUPT_ERROR && frees == 1 && freed_block == 30);
    assert(blocks[0] == 20 && blocks[1] == 0 && handle.h_err == status);

    handle.h_err = 0; blocks[0] = 20; extra = 1; m.Inode.i_blocks = 2;
    status = Ext2TruncateBlock(&ctx, &v, &m, 0, 0, 0, 1, blocks, &extra);
    assert(status == STATUS_SUCCESS && blocks[0] == 0 && m.Inode.i_blocks == 0);
    assert(frees == 2 && !handle.h_err && dirty_calls == 1);
    sbi.s_journal = NULL; blocks[0] = 20; extra = 1; m.Inode.i_blocks = 2;
    status = Ext2TruncateBlock(&ctx, &v, &m, 0, 0, 0, 1, blocks, &extra);
    assert(status == STATUS_NOT_SUPPORTED && blocks[0] == 20 && m.Inode.i_blocks == 2);
    assert(frees == 2 && extra == 1);
    puts("indirect truncate guards: 6 extracted-function cases passed");
    return 0;
}
