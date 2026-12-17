/* Host test of the extracted production symlink writer, not kernel I/O. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define IN
#define OUT
#define TRUE 1
#define FALSE 0
#define STATUS_SUCCESS 0
#define STATUS_NOT_SUPPORTED (-1)
#define STATUS_IO_DEVICE_ERROR (-2)
#define NT_SUCCESS(s) ((s) >= 0)
#define EXT2_LINKLEN_IN_INODE 60
#define EXT4_EXTENTS_FL 0x80000u
#define ClearFlag(flags, mask) ((flags) &= ~(mask))
#define RtlCopyMemory(dst, src, len) memcpy((dst), (src), (len))

typedef int NTSTATUS, BOOLEAN;
typedef uint32_t ULONG, *PULONG;
typedef unsigned char UCHAR, *PUCHAR;
typedef void *PVOID;
typedef struct { int LowPart, HighPart; } LARGE_INTEGER;
typedef struct { int h_err; } handle_t;
typedef struct { handle_t *Handle; } IRP_CONTEXT, *PEXT2_IRP_CONTEXT;
typedef struct { int unused; } VCB, *PEXT2_VCB;
typedef struct { unsigned int i_block[15], i_flags, i_blocks, i_size; } INODE;
typedef struct { INODE Inode; } MCB, *PEXT2_MCB;

static handle_t handle;
static int truncate_calls, save_calls, stop_calls, fail_save;
static NTSTATUS truncate_status = STATUS_NOT_SUPPORTED;
static NTSTATUS Ext2JournalNestedStart(IRP_CONTEXT *ctx, VCB *vcb, int credits, BOOLEAN *owned)
{ (void)vcb; (void)credits; ctx->Handle = &handle; *owned = TRUE; return STATUS_SUCCESS; }
static NTSTATUS Ext2JournalStop(IRP_CONTEXT *ctx, VCB *vcb)
{ (void)vcb; ctx->Handle = NULL; ++stop_calls; return STATUS_SUCCESS; }
static NTSTATUS Ext2TruncateFile(IRP_CONTEXT *ctx, VCB *vcb, MCB *mcb, LARGE_INTEGER *size)
{
    (void)ctx; (void)vcb; (void)size;
    ++truncate_calls;
    if (NT_SUCCESS(truncate_status))
        mcb->Inode.i_blocks = 0;
    return truncate_status;
}
static int Ext2SaveInode(IRP_CONTEXT *ctx, VCB *vcb, INODE *inode)
{ (void)ctx; (void)vcb; (void)inode; ++save_calls; return !fail_save; }
static NTSTATUS Ext2WriteInode(IRP_CONTEXT *ctx, VCB *vcb, MCB *mcb, int offset,
                               void *buffer, ULONG size, BOOLEAN zero, ULONG *written)
{ (void)ctx; (void)vcb; (void)mcb; (void)offset; (void)buffer; (void)size; (void)zero; (void)written; return STATUS_SUCCESS; }
static int Ext2LinuxError(NTSTATUS status) { return status; }

#include "symlink_truncate_under_test.inc"

int main(void)
{
    IRP_CONTEXT ctx = {0};
    VCB vcb = {0};
    MCB mcb;
    INODE before;
    ULONG written = 99;
    char target[] = "abc";

    memset(&mcb, 0x5a, sizeof(mcb));
    mcb.Inode.i_blocks = 8;
    before = mcb.Inode;
    assert(Ext2WriteSymlink(&ctx, &vcb, &mcb, target, 3, &written) == STATUS_NOT_SUPPORTED);
    assert(!memcmp(&before, &mcb.Inode, sizeof(before)));
    assert(truncate_calls == 1 && save_calls == 0 && stop_calls == 1);
    assert(written == 99 && handle.h_err == 0);

    truncate_status = STATUS_SUCCESS;
    assert(Ext2WriteSymlink(&ctx, &vcb, &mcb, target, 3, &written) == STATUS_SUCCESS);
    assert(truncate_calls == 2 && save_calls == 1 && stop_calls == 2);
    assert(mcb.Inode.i_blocks == 0 && mcb.Inode.i_size == 3 && written == 3);
    assert(!memcmp(mcb.Inode.i_block, target, 3));

    memset(&mcb, 0, sizeof(mcb));
    fail_save = 1;
    written = 99;
    assert(Ext2WriteSymlink(&ctx, &vcb, &mcb, target, 3, &written) == STATUS_IO_DEVICE_ERROR);
    assert(handle.h_err == STATUS_IO_DEVICE_ERROR && written == 99);
    puts("PASS: symlink truncate rejection preserves inode and save failures poison handle");
    return 0;
}
