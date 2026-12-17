#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef int NTSTATUS;
typedef uint32_t ULONG;
typedef uint64_t ULONGLONG;
typedef int64_t loff_t;
typedef struct { int64_t QuadPart; } LARGE_INTEGER, *PLARGE_INTEGER;
typedef struct { int marker; } FILE_OBJECT, *PFILE_OBJECT;
typedef struct { int marker; struct { void *s_journal; } sb; } VCB, *PEXT2_VCB;
typedef struct { int marker; } MCB;
typedef struct {
    int64_t i_size;
    int i_crtime, i_crtime_extra, i_ctime, i_ctime_extra;
    int i_mtime, i_mtime_extra, i_atime, i_atime_extra;
} INODE;
typedef struct {
    int SectionObject;
    struct { LARGE_INTEGER AllocationSize, FileSize, ValidDataLength; } Header;
    INODE *Inode;
    MCB *Mcb;
    int Flags;
} FCB, *PEXT2_FCB;
typedef struct {
    struct { struct { ULONG EaLength; } Create; } Parameters;
} IO_STACK_LOCATION, *PIO_STACK_LOCATION;
typedef struct {
    struct { void *SystemBuffer; } AssociatedIrp;
    int IoStatus;
    IO_STACK_LOCATION Stack;
} IRP;
static PIO_STACK_LOCATION IoGetCurrentIrpStackLocation(IRP *irp) { return &irp->Stack; }
typedef struct { IRP *Irp; } IRP_CONTEXT, *PEXT2_IRP_CONTEXT;
typedef void *PCC_FILE_SIZES;

#define IN
#define FALSE 0
#define STATUS_SUCCESS 0
#define STATUS_NOT_SUPPORTED (-1)
#define STATUS_USER_MAPPED_FILE (-2)
#define FILE_SUPERSEDE 0
#define FILE_OVERWRITE 1
#define FCB_ALLOC_IN_CREATE 1
#define BLOCK_SIZE 1024
#define CEILING_ALIGNED(type, value, alignment) \
    (((type)(value) + (type)(alignment) - 1) & ~((type)(alignment) - 1))
#define SetLongFlag(flags, bit) ((flags) |= (bit))
#define DEBUG(level, args) ((void)0)
#define EXT4_SB(sb) (sb)
#define INODE_HAS_EXTENT(inode) ((void)(inode), has_extent)

static int time_calls, mapped_calls, purge_calls, size_calls, expand_calls;
static int truncate_calls, inode_time_calls, save_calls, ea_calls, can_truncate;
static int has_extent;

static void KeQuerySystemTimePrecise(LARGE_INTEGER *time)
{ time_calls++; time->QuadPart = 123; }
static int MmCanFileBeTruncated(int *section, LARGE_INTEGER *size)
{ (void)section; assert(size->QuadPart == 0); mapped_calls++; return can_truncate; }
static void CcPurgeCacheSection(int *section, void *offset, int length, int uninitialize)
{ (void)section; (void)offset; (void)length; (void)uninitialize; purge_calls++; }
static void CcSetFileSizes(PFILE_OBJECT file, PCC_FILE_SIZES sizes)
{ (void)file; (void)sizes; size_calls++; }
static void Ext2ExpandFile(PEXT2_IRP_CONTEXT ctx, PEXT2_VCB vcb, MCB *mcb, LARGE_INTEGER *size)
{ (void)ctx; (void)vcb; (void)mcb; (void)size; expand_calls++; }
static void Ext2TruncateFile(PEXT2_IRP_CONTEXT ctx, PEXT2_VCB vcb, MCB *mcb, LARGE_INTEGER *size)
{ (void)ctx; (void)vcb; (void)mcb; (void)size; truncate_calls++; }
static void Ext2SetInodeTime(LARGE_INTEGER *time, int *field, int *extra)
{ assert(time->QuadPart == 123); *field = 123; *extra = 456; inode_time_calls++; }
static void Ext2SaveInode(PEXT2_IRP_CONTEXT ctx, PEXT2_VCB vcb, INODE *inode)
{ (void)ctx; (void)vcb; (void)inode; save_calls++; }
static NTSTATUS Ext2OverwriteEa(PEXT2_IRP_CONTEXT ctx, PEXT2_VCB vcb, PEXT2_FCB fcb, int *status)
{ (void)ctx; (void)vcb; (void)fcb; (void)status; ea_calls++; return STATUS_SUCCESS; }

#include "overwrite_ea_under_test.inc"

static void reset_calls(void)
{
    time_calls = mapped_calls = purge_calls = size_calls = expand_calls = 0;
    truncate_calls = inode_time_calls = save_calls = ea_calls = 0;
    can_truncate = 1;
    has_extent = 1;
}

static void run_case(int has_ea, ULONG disposition, int64_t allocation, int mapped,
                     int extent)
{
    int ea = 7;
    IRP irp = { { has_ea ? &ea : NULL }, 73, { { { 0 } } } }, irp_before = irp;
    IRP_CONTEXT context = { &irp }, context_before = context;
    FILE_OBJECT file = { 11 }, file_before = file;
    VCB vcb = { 12, { (void *)1 } }, vcb_before = vcb;
    MCB mcb = { 13 }, mcb_before = mcb;
    INODE inode = { 4096, 1, 2, 3, 4, 5, 6, 7, 8 }, inode_before = inode;
    FCB fcb = { 9, { {4096}, {3000}, {2000} }, &inode, &mcb, 16 }, fcb_before = fcb;
    LARGE_INTEGER size = { allocation }, size_before = size;
    NTSTATUS status;

    reset_calls();
    has_extent = extent;
    can_truncate = !mapped;
    status = Ext2SupersedeOrOverWriteFile(&context, &file, &vcb, &fcb, &size, disposition);
    assert(memcmp(&irp, &irp_before, sizeof(irp)) == 0);
    assert(memcmp(&context, &context_before, sizeof(context)) == 0);
    assert(memcmp(&file, &file_before, sizeof(file)) == 0);
    assert(memcmp(&vcb, &vcb_before, sizeof(vcb)) == 0);
    assert(memcmp(&mcb, &mcb_before, sizeof(mcb)) == 0);
    assert(memcmp(&size, &size_before, sizeof(size)) == 0);
    if (has_ea || !extent || mapped) {
        assert(status == ((has_ea || !extent) ? STATUS_NOT_SUPPORTED : STATUS_USER_MAPPED_FILE));
        assert(memcmp(&fcb, &fcb_before, sizeof(fcb)) == 0);
        assert(memcmp(&inode, &inode_before, sizeof(inode)) == 0);
        assert(time_calls == (!has_ea && extent) && mapped_calls == (!has_ea && extent));
        assert(!purge_calls && !size_calls && !expand_calls && !truncate_calls);
        assert(!inode_time_calls && !save_calls && !ea_calls);
    } else {
        int64_t aligned = (allocation + 1023) & ~INT64_C(1023);
        assert(status == STATUS_SUCCESS && time_calls == 1 && mapped_calls == 1);
        assert(purge_calls == 1 && size_calls == (aligned ? 2 : 1));
        assert(expand_calls == (aligned > 4096) && truncate_calls == (aligned <= 4096));
        assert(fcb.Header.AllocationSize.QuadPart == aligned);
        assert(fcb.Header.FileSize.QuadPart == 0 && fcb.Header.ValidDataLength.QuadPart == 0);
        assert(fcb.Flags == (16 | (aligned ? FCB_ALLOC_IN_CREATE : 0)));
        assert(inode.i_size == 0 && inode.i_mtime == 123 && inode.i_atime == 123);
        assert(inode.i_crtime == (disposition == FILE_SUPERSEDE ? 123 : 1));
        assert(inode.i_ctime == (disposition == FILE_SUPERSEDE ? 123 : 3));
        assert(inode_time_calls == (disposition == FILE_SUPERSEDE ? 4 : 2));
        assert(save_calls == 1 && ea_calls == 1);
    }
}

int main(void)
{
    run_case(1, FILE_SUPERSEDE, 0, 0, 1);
    run_case(1, FILE_OVERWRITE, 5000, 1, 1);
    run_case(0, FILE_OVERWRITE, 0, 0, 1);
    run_case(0, FILE_SUPERSEDE, 5000, 0, 1);
    run_case(0, FILE_OVERWRITE, 1024, 1, 1);
    run_case(0, FILE_OVERWRITE, 0, 0, 0);
    puts("overwrite EA and indirect guards: 6 extracted-function cases passed");
    return 0;
}
