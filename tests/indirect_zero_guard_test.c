/* Tests extracted production functions with in-memory stubs, not disk I/O. */
#include <stdio.h>
#include <string.h>

typedef int NTSTATUS;
typedef unsigned long ULONG;
typedef long long LONGLONG;
typedef long long loff_t;
typedef unsigned int __u32;
typedef int BOOLEAN;
#define TRUE 1
#define FALSE 0
#define STATUS_SUCCESS 0
#define STATUS_NOT_SUPPORTED ((NTSTATUS)0xC00000BB)
#define STATUS_INVALID_DEVICE_STATE ((NTSTATUS)0xC0000184)
#define STATUS_INVALID_PARAMETER ((NTSTATUS)0xC000000D)
#define STATUS_IO_DEVICE_ERROR ((NTSTATUS)0xC0000185)
#define NT_SUCCESS(s) ((s) >= 0)
#define ASSERT(x) ((void)0)
#define DbgBreak() ((void)0)
#define MCB_ZONE_INITED 1
#define ClearFlag(f, b) ((f) &= ~(b))
#define ClearLongFlag(f, b) ClearFlag(f, b)

typedef struct { LONGLONG QuadPart; } LARGE_INTEGER, *PLARGE_INTEGER;
typedef struct { int runs; } TEST_MCB;
typedef struct {
    __u32 i_block[15];
    unsigned long long i_blocks;
    loff_t i_size;
    unsigned int i_nlink;
    unsigned int i_mode;
    unsigned int i_flags;
    int extent;
} INODE;
typedef struct { INODE Inode; TEST_MCB Extents, MetaExts; int Flags; } MCB, *PEXT2_MCB;
typedef struct { void *s_journal; unsigned int s_mount_opt; } SBI;
#define S_ISREG(m) (((m) & 0170000) == 0100000)
#define EXT4_JOURNAL_DATA_FL 0x00004000
#define EXT4_MOUNT_DATA_FLAGS 0x0C00
#define EXT4_MOUNT_JOURNAL_DATA 0x0400
typedef struct { SBI sbi; } VCB, *PEXT2_VCB;
typedef struct { int h_err; } handle_t;
typedef struct { handle_t *Handle; } IRP, *PEXT2_IRP_CONTEXT;
#define sb sbi
#define EXT4_SB(p) (p)
#define INODE_HAS_EXTENT(p) ((p)->extent)
#define IsZoneInited(p) (((p)->Flags & MCB_ZONE_INITED) != 0)

static int starts, saves, orphan_adds, frees, initializations, truncate_calls;
static int fail_save;
static NTSTATUS truncate_status;
static handle_t test_handle;
static int Ext2LinuxError(NTSTATUS status) { (void)status; return -5; }
static NTSTATUS Ext2JournalStart(IRP *c, VCB *v, int n)
{ (void)v; (void)n; ++starts; c->Handle = &test_handle; return STATUS_SUCCESS; }
static NTSTATUS Ext2JournalStop(IRP *c, VCB *v)
{ (void)v; c->Handle = NULL; return STATUS_SUCCESS; }
static int Ext2SaveInode(IRP *c, VCB *v, INODE *i)
{ (void)c; (void)v; (void)i; ++saves; return !fail_save; }
static NTSTATUS Ext2OrphanAdd(IRP *c, VCB *v, INODE *i)
{ (void)c; (void)v; (void)i; ++orphan_adds; return STATUS_SUCCESS; }
static NTSTATUS Ext2OrphanDel(IRP *c, VCB *v, INODE *i)
{ (void)c; (void)v; (void)i; return STATUS_SUCCESS; }
static NTSTATUS Ext2TruncateExtent(IRP *c, VCB *v, MCB *m, LARGE_INTEGER *s)
{ (void)c; (void)v; (void)m; (void)s; ++truncate_calls; return truncate_status; }
static NTSTATUS Ext2TruncateIndirect(IRP *c, VCB *v, MCB *m, LARGE_INTEGER *s)
{ (void)c; (void)v; (void)m; (void)s; ++truncate_calls; return truncate_status; }
static int Ext2ListExtents(TEST_MCB *m) { (void)m; return 0; }
static void Ext2ClearAllExtents(TEST_MCB *m) { m->runs = 0; }
static int FsRtlNumberOfRunsInLargeMcb(TEST_MCB *m) { return m->runs; }
static int FsRtlGetNextLargeMcbEntry(TEST_MCB *m, int i, LONGLONG *v,
                                    LONGLONG *l, LONGLONG *n)
{ (void)m; (void)i; (void)v; (void)l; (void)n; return 0; }
static NTSTATUS Ext2FreeBlock(IRP *c, VCB *v, ULONG b, ULONG n)
{ (void)c; (void)v; (void)b; (void)n; ++frees; return STATUS_SUCCESS; }
static NTSTATUS Ext2FreeBlockEx(IRP *c, VCB *v, ULONG b, ULONG n, int revoke)
{ (void)revoke; return Ext2FreeBlock(c, v, b, n); }
static NTSTATUS Ext2InitializeZone(IRP *c, VCB *v, MCB *m)
{ (void)c; (void)v; ++initializations; m->Flags |= MCB_ZONE_INITED; return STATUS_SUCCESS; }

#include "indirect_zero_guard_under_test.inc"

static int failures;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

int main(void)
{
    VCB v = { { (void *)1 } };
    IRP c = { 0 };
    MCB m;
    LARGE_INTEGER size = { 0 };
    unsigned int i;

    for (i = 0; i < 15; ++i) {
        memset(&m, 0, sizeof(m));
        m.Inode.i_nlink = 1;
        m.Inode.i_size = 4096;
        m.Inode.i_block[i] = 123;
        CHECK(Ext2TruncateFile(&c, &v, &m, &size) == STATUS_NOT_SUPPORTED);
        CHECK(m.Inode.i_size == 4096 && m.Inode.i_block[i] == 123);
        CHECK(starts == 0 && saves == 0 && orphan_adds == 0);
        size.QuadPart = 1024;
        CHECK(Ext2TruncateFile(&c, &v, &m, &size) == STATUS_NOT_SUPPORTED);
        CHECK(m.Inode.i_size == 4096 && m.Inode.i_block[i] == 123);
        CHECK(starts == 0 && saves == 0 && orphan_adds == 0 && truncate_calls == 0);
        c.Handle = &test_handle;
        CHECK(Ext2TruncateFile(&c, &v, &m, &size) == STATUS_NOT_SUPPORTED);
        CHECK(test_handle.h_err == 0 && saves == 0 && truncate_calls == 0);
        size.QuadPart = 0;
        CHECK(Ext2TruncateIndirectFast(&c, &v, &m) == STATUS_NOT_SUPPORTED);
        CHECK(frees == 0 && initializations == 0);
        c.Handle = NULL;
    }
    memset(&m, 0, sizeof(m));
    m.Inode.i_blocks = 8;
    CHECK(Ext2TruncateFile(&c, &v, &m, &size) == STATUS_NOT_SUPPORTED);
    CHECK(starts == 0 && saves == 0 && orphan_adds == 0);
    c.Handle = &test_handle;
    CHECK(Ext2TruncateIndirectFast(&c, &v, &m) == STATUS_NOT_SUPPORTED);
    m.Inode.i_blocks = 0;
    m.Flags = MCB_ZONE_INITED;
    m.Extents.runs = 1;
    CHECK(Ext2TruncateIndirectFast(&c, &v, &m) == STATUS_NOT_SUPPORTED);
    c.Handle = NULL;
    CHECK(Ext2TruncateFile(&c, &v, &m, &size) == STATUS_NOT_SUPPORTED);
    CHECK(starts == 0 && saves == 0 && orphan_adds == 0);
    c.Handle = &test_handle;
    m.Extents.runs = 0;
    m.MetaExts.runs = 1;
    CHECK(Ext2TruncateIndirectFast(&c, &v, &m) == STATUS_NOT_SUPPORTED);
    c.Handle = NULL;
    CHECK(Ext2TruncateFile(&c, &v, &m, &size) == STATUS_NOT_SUPPORTED);
    CHECK(starts == 0 && saves == 0 && orphan_adds == 0);
    c.Handle = &test_handle;
    CHECK(frees == 0);
    m.MetaExts.runs = 0;
    CHECK(Ext2TruncateIndirectFast(&c, &v, &m) == STATUS_SUCCESS);
    CHECK(frees == 0);
    c.Handle = NULL;
    size.QuadPart = 1024;
    memset(&m, 0, sizeof(m));
    m.Inode.i_size = 4096;
    m.Inode.i_nlink = 1;
    m.Inode.i_blocks = 2;
    CHECK(Ext2TruncateFile(&c, &v, &m, &size) == STATUS_NOT_SUPPORTED);
    CHECK(starts == 0 && saves == 0 && orphan_adds == 0 && truncate_calls == 0);
    m.Inode.i_blocks = 0;
    CHECK(Ext2TruncateFile(&c, &v, &m, &size) == STATUS_SUCCESS);
    CHECK(starts == 1 && saves == 2 && orphan_adds == 1 && truncate_calls == 1);

    /* A failed truncate must poison even a caller-owned journal handle. */
    memset(&m, 0, sizeof(m));
    m.Inode.extent = 1;
    m.Inode.i_nlink = 1;
    m.Inode.i_size = 4096;
    c.Handle = &test_handle;
    fail_save = 1;
    CHECK(Ext2TruncateFile(&c, &v, &m, &size) == STATUS_IO_DEVICE_ERROR);
    CHECK(test_handle.h_err == -5 && c.Handle == &test_handle);
    fail_save = 0;
    test_handle.h_err = -12;
    truncate_status = STATUS_IO_DEVICE_ERROR;
    m.Inode.i_size = 1024;
    CHECK(Ext2TruncateFile(&c, &v, &m, &size) == STATUS_IO_DEVICE_ERROR);
    CHECK(test_handle.h_err == -12);
    if (!failures) puts("PASS: indirect truncate guards and failed cohort poisoning");
    return failures != 0;
}
