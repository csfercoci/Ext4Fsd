/* Actual extracted flush functions, with deterministic host fault injection.
 * Stubs model status/ownership, not kernel scheduling, cache or IRP lifetimes. */
#include <assert.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define IN
#define TRUE 1
#define FALSE 0
#define ASSERT(x) assert(x)
#define DEBUG(level, args) ((void)0)
#define NT_SUCCESS(x) ((x) >= 0)
#define STATUS_SUCCESS 0
#define STATUS_PENDING 259
#define STATUS_IO_DEVICE_ERROR (-1)
#define STATUS_INVALID_DEVICE_REQUEST (-2)
#define STATUS_INSUFFICIENT_RESOURCES (-3)
#define STATUS_FILE_DELETED (-4)
#define STATUS_UNSUCCESSFUL (-5)
#define STATUS_NOT_SUPPORTED (-6)
#define EXT2FCB 1
#define EXT2VCB 2
#define EXT2ICX 3
#define FCB_DELETE_PENDING 1u
#define FCB_FILE_MODIFIED 2u
#define FCB_ALLOC_IN_WRITE 4u
#define CCB_LAST_WRITE_UPDATED 1u
#define FO_FILE_MODIFIED 1u
#define FILE_ATTRIBUTE_ARCHIVE 32u
#define FlagOn(x, f) ((x) & (f))
#define IsFlagOn(x, f) FlagOn(x, f)
#define ClearFlag(x, f) ((x) &= ~(f))
#define NonPagedPool 0
#define EXT2_FLIST_MAGIC 0
#define IRP_MJ_FLUSH_BUFFERS 9
#define NotificationEvent 0
#define Executive 0
#define KernelMode 0
#define InterlockedIncrement(p) (++*(p))
#define InterlockedDecrement(p) (--*(p))
#define InterlockedCompareExchange(p, exch, comp) (*(p))
#define IsDirectory(f) ((f)->Directory)
#define IsVcbReadOnly(v) ((v)->ReadOnly)
#define IsMounted(v) ((v) != NULL)
#define IsExt2FsDevice(d) ((d)->FsDevice)
#define CONTAINING_RECORD(p, t, m) ((t *)((char *)(p) - offsetof(t, m)))

typedef int NTSTATUS;
typedef int BOOLEAN;
typedef unsigned long ULONG;
typedef struct { long long QuadPart; } LARGE_INTEGER;
static void KeDelayExecutionThread(int a, int b, LARGE_INTEGER *t) { (void)a; (void)b; (void)t; }
typedef struct { NTSTATUS Status; size_t Information; } IO_STATUS_BLOCK;
typedef struct { int Type; size_t Size; } IDENTIFIER;
typedef struct { int Held; } RESOURCE;
typedef struct list { struct list *Flink, *Blink; } LIST_ENTRY, *PLIST_ENTRY;
typedef struct { int unused; } IO_STACK_LOCATION, *PIO_STACK_LOCATION;
typedef struct { IO_STATUS_BLOCK IoStatus; IO_STACK_LOCATION Stack; } IRP, *PIRP;
typedef struct { void *DeviceExtension; int FsDevice; } DEVICE_OBJECT, *PDEVICE_OBJECT;
typedef struct { void *FsContext, *FsContext2; ULONG Flags; } FILE_OBJECT, *PFILE_OBJECT;
typedef struct { ULONG Flags; } EXT2_CCB, *PEXT2_CCB;
typedef struct { long long LastWriteTime; ULONG FileAttr; } MCB;
typedef struct { long long i_mtime, i_mtime_extra; } INODE;
typedef struct { IDENTIFIER Identifier; RESOURCE MainResource; } EXT2_FCBVCB, *PEXT2_FCBVCB;
typedef struct { void *s_journal; } MOCK_SUPER_BLOCK;
#define EXT4_SB(sb) (sb)
typedef struct vcb {
    IDENTIFIER Identifier;
    RESOURCE MainResource, PagingIoResource, FcbLock;
    LIST_ENTRY FcbList;
    PDEVICE_OBJECT TargetDeviceObject;
    PFILE_OBJECT Volume;
    int ReadOnly;
    MOCK_SUPER_BLOCK sb;
} EXT2_VCB, *PEXT2_VCB;
typedef struct {
    IDENTIFIER Identifier;
    RESOURCE MainResource;
    LIST_ENTRY Next;
    PEXT2_VCB Vcb;
    INODE *Inode;
    MCB *Mcb;
    ULONG Flags;
    int Directory, ReferenceCount, OrderedDirtyRangeCount;
} EXT2_FCB, *PEXT2_FCB;
typedef struct { LIST_ENTRY Link; PEXT2_FCB Fcb; } EXT2_FLUSH_FCB_ENTRY, *PEXT2_FLUSH_FCB_ENTRY;
typedef struct {
    IDENTIFIER Identifier;
    PDEVICE_OBJECT DeviceObject;
    PIRP Irp;
    PFILE_OBJECT FileObject;
    int ExceptionInProgress;
} EXT2_IRP_CONTEXT, *PEXT2_IRP_CONTEXT;
typedef struct { int unused; } KEVENT;

static EXT2_VCB vcb;
static EXT2_FCB fcb;
static INODE inode;
static MCB mcb;
static EXT2_CCB ccb;
static DEVICE_OBJECT device, target;
static FILE_OBJECT file, volume;
static IRP original, lower;
static EXT2_IRP_CONTEXT ctx;
static int save_calls, fail_save_at, commit_calls, reset_calls, data_calls;
static int build_calls, lower_calls, wait_calls, complete_calls, forwarded;
static int fail_build, inject_write, injected, checks;
static NTSTATUS data_status, commit_status, volume_status, abort_status;
static NTSTATUS lower_return, lower_completion, completed_status;
static IO_STATUS_BLOCK *lower_ios;

static void InitializeListHead(PLIST_ENTRY p) { p->Flink = p->Blink = p; }
static int IsListEmpty(PLIST_ENTRY p) { return p->Flink == p; }
static void InsertTailList(PLIST_ENTRY head, PLIST_ENTRY p)
{
    p->Blink = head->Blink; p->Flink = head;
    head->Blink->Flink = p; head->Blink = p;
}
static PLIST_ENTRY RemoveHeadList(PLIST_ENTRY head)
{
    PLIST_ENTRY p = head->Flink;
    head->Flink = p->Flink; p->Flink->Blink = head;
    return p;
}
static int ExAcquireResourceSharedLite(RESOURCE *r, int wait)
{
    (void)wait;
    r->Held++; return TRUE;
}
static int ExAcquireResourceExclusiveLite(RESOURCE *r, int wait)
{ (void)wait; r->Held++; return TRUE; }
static int ExIsResourceAcquiredSharedLite(RESOURCE *r) { return r->Held; }
static void ExAcquireSharedStarveExclusive(RESOURCE *r, int wait)
{ (void)ExAcquireResourceSharedLite(r, wait); }
static void ExReleaseResourceLite(RESOURCE *r) { assert(r->Held); r->Held--; }
static void *Ext2AllocatePool(int pool, size_t size, int tag)
{ (void)pool; (void)tag; return malloc(size); }
static void Ext2FreePool(void *p, int tag) { (void)tag; free(p); }
static void Ext2ReferXcb(int *ref) { ++*ref; }
static void Ext2ReleaseFcb(PEXT2_FCB f) { --f->ReferenceCount; }
static void KeQuerySystemTimePrecise(LARGE_INTEGER *t) { t->QuadPart = 123; }
static void Ext2SetInodeTime(LARGE_INTEGER *t, long long *mtime, long long *extra)
{ *mtime = t->QuadPart; *extra = 0; }
static long long Ext2GetInodeTime(long long mtime, long long extra)
{ (void)extra; return mtime; }
static int Ext2SaveInode(PEXT2_IRP_CONTEXT c, PEXT2_VCB v, INODE *i)
{ (void)c; (void)v; (void)i; return ++save_calls != fail_save_at; }
static NTSTATUS Ext2FlushFcbOrderedData(PEXT2_FCB f)
{ (void)f; ++data_calls; return data_status; }
static NTSTATUS Ext2JournalForceCommit(PEXT2_VCB v)
{
    (void)v; ++commit_calls;
    /* Writer runs after durability, before ForceCommit returns to bulk caller. */
    if (inject_write && NT_SUCCESS(commit_status) && !injected) {
        assert(!fcb.MainResource.Held);
        fcb.Flags |= FCB_ALLOC_IN_WRITE | FCB_FILE_MODIFIED;
        fcb.OrderedDirtyRangeCount = 1;
        injected = 1;
    }
    return commit_status;
}
static NTSTATUS Ext2JournalAbortStatus(PEXT2_VCB v) { (void)v; return abort_status; }
static void Ext2ResetOrderedDirtyRanges(PEXT2_FCB f)
{ ++reset_calls; f->OrderedDirtyRangeCount = 0; }
static NTSTATUS Ext2FlushVcb(PEXT2_VCB v) { (void)v; return volume_status; }
static void Ext2VerifyVcb(PEXT2_IRP_CONTEXT c, PEXT2_VCB v) { (void)c; (void)v; }
static PIO_STACK_LOCATION IoGetCurrentIrpStackLocation(PIRP irp) { return &irp->Stack; }
static void Ext2CompleteIrpContext(PEXT2_IRP_CONTEXT c, NTSTATUS status)
{
    ++complete_calls; completed_status = status;
    assert(c->Irp == &original);
    c->Irp->IoStatus.Status = status;
    c->Irp = NULL;
}
static void KeInitializeEvent(KEVENT *e, int kind, int state)
{ (void)e; (void)kind; (void)state; }
static PIRP IoBuildSynchronousFsdRequest(int major, PDEVICE_OBJECT d,
    void *buffer, ULONG length, void *offset, KEVENT *event, IO_STATUS_BLOCK *ios)
{
    (void)buffer; (void)length; (void)offset; (void)event;
    assert(major == IRP_MJ_FLUSH_BUFFERS && d == &target);
    ++build_calls; lower_ios = ios;
    return fail_build ? NULL : &lower;
}
static NTSTATUS IoCallDriver(PDEVICE_OBJECT d, PIRP irp)
{
    assert(d == &target); ++lower_calls;
    if (irp == &original) ++forwarded;
    assert(irp == &lower);
    lower_ios->Status = lower_completion;
    return lower_return;
}
static void KeWaitForSingleObject(KEVENT *e, int reason, int mode, int alert, void *timeout)
{ (void)e; (void)reason; (void)mode; (void)alert; (void)timeout; ++wait_calls; }
NTSTATUS Ext2DiskFlushBuffers(PEXT2_VCB v);

/* Minimal ordered tree and BH model for the extracted bounded staging walk. */
#define EINVAL 22
#define EIO 5
#define PASSIVE_LEVEL 0
#define WRITE 1
#define READ 0
#define SWRITE 2
#define container_of(p, t, m) CONTAINING_RECORD(p, t, m)
typedef unsigned long long sector_t;
struct rb_node { struct rb_node *next; };
struct rb_root { struct rb_node *first; };
struct block_device { void *bd_priv; RESOURCE bd_bh_lock; struct rb_root bd_bh_root; volatile int bd_staging; };
struct buffer_head {
    struct rb_node b_rb_node;
    sector_t b_blocknr;
    LIST_ENTRY b_link;
    int b_journal_managed, b_journal_refs, dirty, error, b_count, locked, uptodate;
};
static struct buffer_head walk_buffers[34];
static int walk_submits, walk_inject, walk_fail;
static int KeGetCurrentIrql(void) { return PASSIVE_LEVEL; }
static struct rb_node *rb_first(struct rb_root *r) { return r->first; }
static struct rb_node *rb_next(struct rb_node *n) { return n->next; }
static struct rb_node *rb_last(struct rb_root *r)
{
    struct rb_node *n = r->first;
    if (n) while (n->next) n = n->next;
    return n;
}
static int atomic_read(const int *v) { return *v; }
static void get_bh(struct buffer_head *bh) { ++bh->b_count; }
static void put_bh(struct buffer_head *bh) { --bh->b_count; }
static void RemoveEntryList(PLIST_ENTRY p)
{ p->Blink->Flink = p->Flink; p->Flink->Blink = p->Blink; }
static int test_clear_buffer_dirty(struct buffer_head *bh)
{ int dirty = bh->dirty; bh->dirty = 0; return dirty; }
static void clear_buffer_write_io_error(struct buffer_head *bh) { bh->error = 0; }
static int buffer_dirty(struct buffer_head *bh) { return bh->dirty; }
static int buffer_write_io_error(struct buffer_head *bh) { return bh->error; }
static int buffer_uptodate(struct buffer_head *bh) { return bh->uptodate; }
static int buffer_locked(struct buffer_head *bh) { return bh->locked; }
static void set_buffer_dirty(struct buffer_head *bh) { bh->dirty = 1; }
static int test_set_buffer_locked(struct buffer_head *bh)
{ int locked = bh->locked; bh->locked = 1; return locked; }
static int try_lock_buffer(struct buffer_head *bh)
{ return !test_set_buffer_locked(bh); }
static void unlock_buffer(struct buffer_head *bh) { bh->locked = 0; }
static void wait_on_buffer(struct buffer_head *bh) { assert(!bh->locked); }
static int submit_bh(int rw, struct buffer_head *bh)
{
    if (rw == READ) {
        /* Match the current pool-backed submit_bh read path: it does not
         * populate an invalid buffer. */
        unlock_buffer(bh);
        put_bh(bh);
        return 0;
    }
    assert(rw == WRITE);
    ++walk_submits;
    if (walk_inject && walk_submits == 1)
        walk_buffers[32].b_rb_node.next = &walk_buffers[33].b_rb_node;
    if (walk_fail) {
        bh->dirty = bh->error = 1;
        unlock_buffer(bh);
        put_bh(bh);
        return -EIO;
    }
    unlock_buffer(bh);
    put_bh(bh);
    return 0;
}

#pragma warning(push)
#pragma warning(disable: 4100) /* Existing unused driver parameters. */
#include "flush_under_test.inc"
#pragma warning(pop)

#define CHECK(x) do { ++checks; if (!(x)) { \
    fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #x); return 1; } } while (0)

static void setup(void)
{
    memset(&vcb, 0, sizeof(vcb)); memset(&fcb, 0, sizeof(fcb));
    memset(&ctx, 0, sizeof(ctx)); memset(&original, 0, sizeof(original));
    memset(&file, 0, sizeof(file)); memset(&volume, 0, sizeof(volume));
    memset(&device, 0, sizeof(device)); memset(&ccb, 0, sizeof(ccb));
    vcb.Identifier.Type = EXT2VCB; vcb.Identifier.Size = sizeof(vcb);
    fcb.Identifier.Type = EXT2FCB; fcb.Identifier.Size = sizeof(fcb);
    ctx.Identifier.Type = EXT2ICX; ctx.Identifier.Size = sizeof(ctx);
    InitializeListHead(&vcb.FcbList); InsertTailList(&vcb.FcbList, &fcb.Next);
    fcb.Vcb = &vcb; fcb.Inode = &inode; fcb.Mcb = &mcb;
    fcb.Flags = FCB_FILE_MODIFIED | FCB_ALLOC_IN_WRITE;
    fcb.OrderedDirtyRangeCount = 1; fcb.ReferenceCount = 1;
    vcb.TargetDeviceObject = &target; vcb.Volume = &volume;
    device.DeviceExtension = &vcb; ctx.DeviceObject = &device;
    file.FsContext = &fcb; file.FsContext2 = &ccb; file.Flags = FO_FILE_MODIFIED;
    ctx.FileObject = &file; ctx.Irp = &original;
    ccb.Flags = CCB_LAST_WRITE_UPDATED;
    save_calls = fail_save_at = commit_calls = reset_calls = data_calls = 0;
    build_calls = lower_calls = wait_calls = complete_calls = forwarded = 0;
    fail_build = inject_write = injected = 0;
    data_status = commit_status = volume_status = abort_status = STATUS_SUCCESS;
    lower_return = lower_completion = completed_status = STATUS_SUCCESS;
}

static int file_cases(void)
{
    setup(); fail_save_at = 1;
    CHECK(Ext2FlushFile(&ctx, &fcb, &ccb) == STATUS_IO_DEVICE_ERROR);
    CHECK(save_calls == 1 && !commit_calls && !reset_calls);
    CHECK(fcb.Flags == (FCB_FILE_MODIFIED | FCB_ALLOC_IN_WRITE));
    setup(); ccb.Flags = 0; fail_save_at = 1;
    CHECK(Ext2FlushFile(&ctx, &fcb, &ccb) == STATUS_IO_DEVICE_ERROR);
    CHECK(!data_calls && !commit_calls && !reset_calls);
    CHECK(fcb.Flags == (FCB_FILE_MODIFIED | FCB_ALLOC_IN_WRITE));
    setup(); ccb.Flags = 0; fail_save_at = 2;
    CHECK(Ext2FlushFile(&ctx, &fcb, &ccb) == STATUS_IO_DEVICE_ERROR);
    CHECK(save_calls == 2 && !commit_calls && !reset_calls);
    CHECK(fcb.Flags == (FCB_FILE_MODIFIED | FCB_ALLOC_IN_WRITE));
    setup(); commit_status = STATUS_UNSUCCESSFUL;
    CHECK(Ext2FlushFile(&ctx, &fcb, &ccb) == STATUS_UNSUCCESSFUL);
    CHECK(save_calls == 1 && commit_calls == 1 && !reset_calls);
    CHECK(fcb.Flags == (FCB_FILE_MODIFIED | FCB_ALLOC_IN_WRITE));
    setup(); data_status = STATUS_UNSUCCESSFUL;
    CHECK(Ext2FlushFile(&ctx, &fcb, &ccb) == STATUS_UNSUCCESSFUL);
    CHECK(!save_calls && !commit_calls && !reset_calls);
    CHECK(fcb.Flags == (FCB_FILE_MODIFIED | FCB_ALLOC_IN_WRITE));
    setup();
    CHECK(Ext2FlushFile(&ctx, &fcb, &ccb) == STATUS_SUCCESS);
    CHECK(save_calls == 1 && commit_calls == 1);
    setup(); fail_save_at = 1;
    CHECK(Ext2FlushFiles(&ctx, &vcb, FALSE) == STATUS_IO_DEVICE_ERROR);
    CHECK(!reset_calls && fcb.Flags == (FCB_FILE_MODIFIED | FCB_ALLOC_IN_WRITE));
    setup(); commit_status = STATUS_UNSUCCESSFUL;
    CHECK(Ext2FlushFiles(&ctx, &vcb, FALSE) == STATUS_UNSUCCESSFUL);
    CHECK(!reset_calls && fcb.Flags == (FCB_FILE_MODIFIED | FCB_ALLOC_IN_WRITE));
    setup();
    CHECK(Ext2FlushFiles(&ctx, &vcb, FALSE) == STATUS_SUCCESS);
    CHECK(commit_calls == 1 && save_calls == 1);
    CHECK(fcb.Flags == (FCB_FILE_MODIFIED | FCB_ALLOC_IN_WRITE));
    CHECK(fcb.ReferenceCount == 1 && !fcb.MainResource.Held && !vcb.FcbLock.Held);
    setup(); vcb.MainResource.Held = 1;
    CHECK(Ext2FlushFiles(&ctx, &vcb, FALSE) == STATUS_SUCCESS);
    CHECK(data_calls == 1 && commit_calls == 1);
    setup(); vcb.sb.s_journal = &vcb; fcb.MainResource.Held = 1;
    ccb.Flags = 0;
    CHECK(Ext2FlushFile(&ctx, &fcb, &ccb) == STATUS_SUCCESS);
    CHECK(save_calls == 2 && data_calls == 1 && commit_calls == 1);
    setup(); vcb.sb.s_journal = &vcb; fcb.MainResource.Held = 1;
    fcb.Directory = 1; ccb.Flags = 0;
    CHECK(Ext2FlushFile(&ctx, &fcb, &ccb) == STATUS_SUCCESS);
    CHECK(save_calls == 1 && !data_calls && commit_calls == 1 && !reset_calls);
    return 0;
}

static int irp_cases(void)
{
    /* Real I/O error from lower disk flush must surface. */
    setup(); lower_return = lower_completion = STATUS_IO_DEVICE_ERROR;
    CHECK(Ext2Flush(&ctx) == STATUS_IO_DEVICE_ERROR);
    CHECK(complete_calls == 1 && completed_status == STATUS_IO_DEVICE_ERROR);
    CHECK(original.IoStatus.Status == STATUS_IO_DEVICE_ERROR && !ctx.Irp && !forwarded);
    CHECK(build_calls == 1 && lower_calls == 1 && !wait_calls);
    setup(); lower_return = STATUS_PENDING; lower_completion = STATUS_IO_DEVICE_ERROR;
    CHECK(Ext2Flush(&ctx) == STATUS_IO_DEVICE_ERROR);
    CHECK(complete_calls == 1 && original.IoStatus.Status == STATUS_IO_DEVICE_ERROR);
    CHECK(wait_calls == 1 && !ctx.Irp && !forwarded);
    /* Unsupported device flush (virtual disks / partitions) is treated as success. */
    setup(); lower_return = lower_completion = STATUS_INVALID_DEVICE_REQUEST;
    CHECK(Ext2Flush(&ctx) == STATUS_SUCCESS);
    CHECK(complete_calls == 1 && completed_status == STATUS_SUCCESS);
    setup(); fail_save_at = 1;
    CHECK(Ext2Flush(&ctx) == STATUS_IO_DEVICE_ERROR);
    CHECK(original.IoStatus.Status == STATUS_IO_DEVICE_ERROR && complete_calls == 1);
    CHECK(!build_calls && !lower_calls && !forwarded);
    setup(); commit_status = STATUS_UNSUCCESSFUL;
    CHECK(Ext2Flush(&ctx) == STATUS_UNSUCCESSFUL);
    CHECK(original.IoStatus.Status == STATUS_UNSUCCESSFUL && complete_calls == 1);
    CHECK(!build_calls && !lower_calls && !forwarded);
    setup(); fail_build = 1;
    CHECK(Ext2Flush(&ctx) == STATUS_INSUFFICIENT_RESOURCES);
    CHECK(original.IoStatus.Status == STATUS_INSUFFICIENT_RESOURCES && complete_calls == 1);
    CHECK(build_calls == 1 && !lower_calls && !forwarded);
    setup(); lower_return = STATUS_PENDING;
    CHECK(Ext2Flush(&ctx) == STATUS_SUCCESS);
    CHECK(complete_calls == 1 && wait_calls == 1 && !forwarded && !ctx.Irp);
    setup(); file.FsContext = &vcb; volume_status = STATUS_UNSUCCESSFUL;
    CHECK(Ext2Flush(&ctx) == STATUS_UNSUCCESSFUL);
    CHECK(complete_calls == 1 && !build_calls && !forwarded);
    setup(); vcb.ReadOnly = 1; abort_status = STATUS_IO_DEVICE_ERROR;
    CHECK(Ext2Flush(&ctx) == STATUS_IO_DEVICE_ERROR);
    CHECK(complete_calls == 1 && !build_calls && !forwarded);
    setup(); vcb.sb.s_journal = &vcb; ccb.Flags = 0;
    CHECK(Ext2Flush(&ctx) == STATUS_SUCCESS);
    CHECK(save_calls == 2 && data_calls == 1 && commit_calls == 1 && build_calls == 1);
    CHECK(complete_calls == 1 && !fcb.MainResource.Held);
    return 0;
}

static int walk_case(void)
{
    struct block_device bd;
    struct buffer_head *one = &walk_buffers[0];
    int i;
    memset(&bd, 0, sizeof(bd));
    memset(walk_buffers, 0, sizeof(walk_buffers));
    bd.bd_priv = &vcb;
    bd.bd_bh_root.first = &walk_buffers[0].b_rb_node;
    for (i = 0; i < 34; ++i) {
        walk_buffers[i].b_blocknr = (sector_t)i;
        walk_buffers[i].dirty = 1;
        InitializeListHead(&walk_buffers[i].b_link);
        if (i < 32)
            walk_buffers[i].b_rb_node.next = &walk_buffers[i + 1].b_rb_node;
    }
    walk_submits = walk_fail = 0; walk_inject = 1;
    CHECK(ext2_flush_dirty_buffers(&bd) == 0);
    CHECK(walk_submits == 33 && walk_buffers[33].dirty);
    for (i = 0; i < 34; ++i) CHECK(walk_buffers[i].b_count == 0);
    /* An in-flight submit has cleared dirty but has not reached Cc yet. */
    walk_inject = 0;
    walk_buffers[0].locked = 1;
    CHECK(ext2_flush_dirty_buffers(&bd) == -EIO);
    CHECK(walk_buffers[0].locked && !walk_buffers[0].dirty);
    for (i = 0; i < 34; ++i) CHECK(walk_buffers[i].b_count == 0);
    walk_buffers[0].locked = 0;
    CHECK(ext2_flush_dirty_buffers(&bd) == 0);
    walk_buffers[0].b_count = 1;
    walk_buffers[0].dirty = 1;
    walk_buffers[0].locked = 1;
    CHECK(sync_dirty_buffer(&walk_buffers[0]) == -EIO);
    CHECK(walk_buffers[0].locked && walk_buffers[0].dirty);
    i = walk_submits;
    ll_rw_block(SWRITE, 1, &one);
    CHECK(walk_submits == i && walk_buffers[0].locked && walk_buffers[0].dirty);
    walk_buffers[0].locked = 0;
    CHECK(sync_dirty_buffer(&walk_buffers[0]) == 0);
    CHECK(!walk_buffers[0].locked && !walk_buffers[0].dirty);
    walk_buffers[0].dirty = 1;
    walk_fail = 1;
    CHECK(sync_dirty_buffer(&walk_buffers[0]) == -EIO);
    CHECK(walk_buffers[0].dirty && walk_buffers[0].error &&
          !walk_buffers[0].locked);
    walk_fail = 0;
    CHECK(sync_dirty_buffer(&walk_buffers[0]) == 0);
    CHECK(!walk_buffers[0].dirty && !walk_buffers[0].error);
    walk_buffers[0].uptodate = 0;
    walk_buffers[0].locked = 1;
    CHECK(bh_submit_read(&walk_buffers[0]) == -EIO);
    CHECK(walk_buffers[0].locked && !walk_buffers[0].uptodate);
    walk_buffers[0].locked = 0;
    CHECK(bh_submit_read(&walk_buffers[0]) == -EIO);
    CHECK(!walk_buffers[0].locked && !walk_buffers[0].uptodate);
    walk_buffers[0].uptodate = 1;
    CHECK(bh_submit_read(&walk_buffers[0]) == 0);
    walk_buffers[0].b_count = 0;
    return 0;
}

int main(void)
{
    if (file_cases() || irp_cases() || walk_case()) return 1;
    printf("PASS: %d flush failure/status/ownership checks\n", checks);
    setup(); fcb.Flags = FCB_FILE_MODIFIED; inject_write = 1;
    CHECK(Ext2FlushFiles(&ctx, &vcb, FALSE) == STATUS_SUCCESS);
    CHECK(injected && save_calls == 0);
    CHECK(fcb.Flags & FCB_ALLOC_IN_WRITE);
    CHECK(fcb.Flags & FCB_FILE_MODIFIED);
    CHECK(fcb.OrderedDirtyRangeCount == 1);
    puts("PASS: post-commit bulk write retains allocation/modified flags and dirty range");
    return 0;
}
