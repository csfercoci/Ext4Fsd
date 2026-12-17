/*
 * Host harness for the actual Ext2ProcessOrphanList body extracted by
 * run_orphan_replay_tests.ps1 into orphan_replay_under_test.inc.
 *
 * The .inc also contains the real recover.c helpers the replay calls
 * (Ext2OrphanDel, Ext2OrphanDelLocked, Ext2OrphanLoadInode,
 * Ext2PublishOrphanState) and the real generic.c chain walker
 * (Ext2GetOrphanState).  Cross-file leaf I/O is stubbed: journal
 * start/stop, raw inode-table read/write, inode free, superblock persist,
 * truncate, and the inode-cache invalidation hook.
 *
 * SCOPE: simulated integration test over in-memory state only.  Every
 * piece of state lives in process memory; nothing touches a real disk, a
 * filesystem image, or the kernel.
 *
 * The harness deliberately does NOT simulate JBD2 transactional rollback
 * or crash-atomicity semantics: stub saves write through immediately, so a
 * mid-entry failure leaves already-persisted stub state in place
 * (observable as divergence between the cached orphan head and the
 * persisted shadow).  Assertions target the function's own state machine:
 * status codes, call ordering, orphan-head splice and rollback, handle
 * lifecycle, lock balance, and MCB lifetime.  They make no claim about
 * what a real kernel+journal would put on disk after a crash.
 *
 * Standalone file: production sources and tests\run_host_tests.ps1 are not
 * modified by this harness.
 */
#include <stdio.h>
#include <string.h>
#include <stddef.h>

/* --- driver types & constants (values mirror Ext4Fsd\include\*.h) ------- */

#define IN
#define OUT
#define VOID void
#define TRUE 1
#define FALSE 0
#define DEBUG(level, args) ((void)0)
#define RtlZeroMemory(dst, n) memset((dst), 0, (n))

typedef unsigned char BOOLEAN;
typedef unsigned long ULONG;
typedef long NTSTATUS;
typedef long long LONGLONG;

#define NT_SUCCESS(s) (((NTSTATUS)(s)) >= 0)
#define STATUS_SUCCESS                ((NTSTATUS)0x00000000L)
#define STATUS_UNSUCCESSFUL           ((NTSTATUS)0xC0000001L)
#define STATUS_INVALID_PARAMETER      ((NTSTATUS)0xC000000DL)
#define STATUS_NO_SUCH_FILE           ((NTSTATUS)0xC000000FL)
#define STATUS_INSUFFICIENT_RESOURCES ((NTSTATUS)0xC000009AL)
#define STATUS_UNEXPECTED_IO_ERROR    ((NTSTATUS)0xC00000E9L)
#define STATUS_FILE_CORRUPT_ERROR     ((NTSTATUS)0xC0000102L)
#define STATUS_IO_DEVICE_ERROR        ((NTSTATUS)0xC0000185L)
#define STATUS_NOT_SUPPORTED          ((NTSTATUS)0xC00000BBL)

typedef unsigned int __u32;
typedef unsigned short __u16;
typedef __u16 umode_t;
typedef long long loff_t;
typedef __u32 __le32;
#define le32_to_cpu(x) (x)
#define cpu_to_le32(x) (x)

typedef union _LARGE_INTEGER {
    LONGLONG QuadPart;
} LARGE_INTEGER, *PLARGE_INTEGER;

typedef struct _LIST_ENTRY {
    struct _LIST_ENTRY *Flink;
    struct _LIST_ENTRY *Blink;
} LIST_ENTRY, *PLIST_ENTRY;

#define CONTAINING_RECORD(address, type, field) \
    ((type *)((char *)(address) - offsetof(type, field)))

typedef struct { int unused; } ERESOURCE;

/* errno values used by the extracted bodies and the local Ext2LinuxError
 * subset; guarded because <stdio.h>/<string.h> pull in UCRT errno.h */
#ifndef EIO
#define EIO 5
#endif
#ifndef EINVAL
#define EINVAL 22
#endif
#ifndef ENOMEM
#define ENOMEM 12
#endif
#ifndef ENETDOWN
#define ENETDOWN 100
#endif

/* include\linux\ext4.h */
#define EXT4_GOOD_OLD_FIRST_INO 11
enum {
    EXT2_FT_UNKNOWN,
    EXT2_FT_REG_FILE,
    EXT2_FT_DIR
};
#define S_ISDIR(m) (((m) & 0170000) == 0040000)

/* include\ext2fs.h */
#define VCB_RO_COMPAT_READ_ONLY 0x01000000
#define VCB_READ_ONLY           0x08000000
#define VCB_WRITE_PROTECTED     0x10000000
#define IsFlagOn(value, flag) (((value) & (flag)) != 0)
#define IsVcbReadOnly(Vcb) (IsFlagOn((Vcb)->Flags, VCB_READ_ONLY) ||    \
                            IsFlagOn((Vcb)->Flags, VCB_RO_COMPAT_READ_ONLY) || \
                            IsFlagOn((Vcb)->Flags, VCB_WRITE_PROTECTED))
#define INODES_COUNT (Vcb->SuperBlock->s_inodes_count)

/* linux compat layer (fs.h / ext4.h / jbd2.h) — the fields touched by the
 * extracted bodies and by the stubs below */
typedef struct journal_s { int unused; } journal_t;

struct ext3_sb_info {
    ERESOURCE s_gd_lock;
    journal_t *s_journal;
    void *s_journal_mcb;
};

/* kernel-mode EXT4_SB resolves through super_block::s_fs_info, which the
 * driver points at Vcb->sbi */
struct super_block {
    void *s_fs_info;
};
#define EXT4_SB(sb) ((struct ext3_sb_info *)(sb)->s_fs_info)

struct jbd2_journal_handle {
    int h_err;
    int h_ref;
    unsigned int h_sync : 1;
    unsigned int h_aborted : 1;
};
typedef struct jbd2_journal_handle handle_t;

struct ext3_super_block {
    __le32 s_inodes_count;
    __le32 s_last_orphan;
};

struct inode {
    __u32               i_ino;
    loff_t              i_size;
    __u32               i_block[15];
    unsigned long long  i_blocks;
    __u32               i_flags;
    __u32               i_dtime;    /* NEXT_ORPHAN while on the chain */
    umode_t             i_mode;
    __u16               i_nlink;
    __u32               i_orphan;   /* in-memory membership bit */
    struct super_block *i_sb;
};
#define INODE_HAS_EXTENT(inode) ((inode)->i_flags & 0x80000u)

typedef struct _EXT2_MCB {
    LIST_ENTRY  Link;
    struct inode Inode;
} EXT2_MCB, *PEXT2_MCB;

typedef struct {
    handle_t *Handle;
} EXT2_IRP_CONTEXT, *PEXT2_IRP_CONTEXT;

typedef struct _EXT2_VCB {
    struct super_block       sb;
    struct ext3_super_block *SuperBlock;
    void                    *KjournaldThread;
    ULONG                    Flags;
    ERESOURCE                McbLock;
    LIST_ENTRY               McbList;
    struct ext3_sb_info      sbi;
} EXT2_VCB, *PEXT2_VCB;

/* --- harness state ------------------------------------------------------- */

#define FAKE_MAX_INO 66000u
#define EV_MAX 128

typedef enum {
    EV_ALLOC_MCB,
    EV_LOAD_INODE,
    EV_JOURNAL_START,
    EV_TRUNCATE,
    EV_SAVE_INODE,
    EV_FREE_INODE,
    EV_SAVE_SUPER,
    EV_JOURNAL_STOP,
    EV_FREE_MCB
} ev_kind_t;

typedef struct {
    ev_kind_t    kind;
    unsigned int ino;
    unsigned int head;      /* cached s_last_orphan at SAVE_SUPER */
    long long    size;      /* truncate target */
    int          dtime;     /* i_dtime at SAVE_INODE / FREE_MCB */
    int          nlink;     /* i_nlink at TRUNCATE */
    int          ft;        /* file type at FREE_INODE */
    int          h_sync;    /* handle flag at TRUNCATE / STOP */
    int          h_err;     /* handle error at STOP */
    int          orphan_bit;/* i_orphan at TRUNCATE / FREE_MCB */
} ev_t;

static int total_failures;

static struct inode  disk_inodes[FAKE_MAX_INO + 1];   /* fake inode table */
static unsigned char disk_valid[FAKE_MAX_INO + 1];
static unsigned int  disk_inodes_count;
static struct { unsigned int s_inodes_count; unsigned int s_last_orphan; }
    disk_sb;                                          /* persisted sb shadow */

static EXT2_IRP_CONTEXT    ctx;
static EXT2_VCB            vcb;
static struct ext3_super_block esb;
static journal_t           the_journal;
static handle_t            cur_handle;
static EXT2_MCB            the_mcb;
static int                 mcb_live;
static int                 bad_mcb_op;   /* invalid alloc/free/handle usage */

/* failure injection: "<name>_at" N fails the Nth call (0 disables) */
static int      fail_alloc_mcb;
static int      fail_truncate_at;
static int      fail_save_inode_at;
static int      fail_free_inode_at;
static int      fail_save_super_at;
static int      fail_journal_stop_at;
static int      fail_journal_start;
static int      fail_preflight_load_at;
static NTSTATUS journal_start_error;
static int      journal_start_no_handle;  /* SUCCESS but leaves Handle NULL */
static NTSTATUS journal_stop_error;

static int alloc_calls, free_calls, load_calls, start_calls, stop_calls;
static int preflight_load_calls;
static int truncate_calls, save_inode_calls, free_inode_calls, save_super_calls;
static int invalidate_calls, lock_acquires, lock_releases;

static ev_t ev[EV_MAX];
static int  ev_n;
static int  ev_overflow;
static int  log_quiet;

/* Starts an event record; returns NULL when logging is quiet or full, in
 * which case the caller must not touch the event. */
static ev_t *ev_begin(ev_kind_t kind)
{
    ev_t *e;
    if (log_quiet)
        return NULL;
    if (ev_n >= EV_MAX) {
        ++ev_overflow;
        return NULL;
    }
    e = &ev[ev_n++];
    RtlZeroMemory(e, sizeof(*e));
    e->kind = kind;
    return e;
}

/* --- fake disk helpers (in-memory only) ---------------------------------- */

static void disk_reset(unsigned int inodes_count)
{
    memset(disk_inodes, 0, sizeof(disk_inodes));
    memset(disk_valid, 0, sizeof(disk_valid));
    memset(&disk_sb, 0, sizeof(disk_sb));
    disk_inodes_count = inodes_count;
    disk_sb.s_inodes_count = inodes_count;
    /* Failure injectors live with the Arrange phase: every test starts with
     * disk_reset(), so clearing here lets tests set injectors after the
     * disk setup and still before run_list_fixed()'s internal reset. */
    fail_alloc_mcb = 0;
    fail_truncate_at = 0;
    fail_save_inode_at = 0;
    fail_free_inode_at = 0;
    fail_save_super_at = 0;
    fail_journal_stop_at = 0;
    fail_journal_start = 0;
    fail_preflight_load_at = 0;
    journal_start_error = STATUS_SUCCESS;
    journal_start_no_handle = 0;
    journal_stop_error = STATUS_SUCCESS;
}

static void disk_put(unsigned int ino, unsigned int nlink, unsigned int dtime,
                     long long size, umode_t mode)
{
    struct inode *in;
    if (ino == 0 || ino > FAKE_MAX_INO) {
        printf("disk_put: bad ino %u\n", ino);
        ++total_failures;
        return;
    }
    in = &disk_inodes[ino];
    RtlZeroMemory(in, sizeof(*in));
    in->i_ino = ino;
    in->i_nlink = (__u16)nlink;
    in->i_dtime = dtime;
    in->i_size = size;
    in->i_mode = mode;
    disk_valid[ino] = 1;
}

/* --- dependency stubs ----------------------------------------------------- */

static PEXT2_MCB Ext2AllocateMcb(PEXT2_VCB Vcb, const void *Name,
                                 void *Parent, ULONG Flags)
{
    (void)Vcb; (void)Name; (void)Parent; (void)Flags;
    ++alloc_calls;
    if (mcb_live)
        ++bad_mcb_op;
    if (fail_alloc_mcb)
        return NULL;
    RtlZeroMemory(&the_mcb, sizeof(the_mcb));
    mcb_live = 1;
    ev_begin(EV_ALLOC_MCB);
    return &the_mcb;
}

static void Ext2FreeMcb(PEXT2_VCB Vcb, PEXT2_MCB Mcb)
{
    ev_t *e;
    (void)Vcb;
    if (Mcb != &the_mcb || !mcb_live) {
        ++bad_mcb_op;
        return;
    }
    mcb_live = 0;
    ++free_calls;
    e = ev_begin(EV_FREE_MCB);
    if (e) {
        e->ino = Mcb->Inode.i_ino;
        e->dtime = (int)Mcb->Inode.i_dtime;
        e->orphan_bit = (int)Mcb->Inode.i_orphan;
    }
}

/* Raw inode-table read: the leaf the extracted Ext2GetOrphanState walks. */
static BOOLEAN Ext2LoadInodeRaw(PEXT2_VCB Vcb, struct inode *Inode)
{
    const struct inode *src;
    (void)Vcb;
    if (Inode->i_ino == 0 || Inode->i_ino > FAKE_MAX_INO ||
        !disk_valid[Inode->i_ino])
        return FALSE;
    src = &disk_inodes[Inode->i_ino];
    Inode->i_size = src->i_size;
    Inode->i_dtime = src->i_dtime;
    Inode->i_mode = src->i_mode;
    Inode->i_nlink = src->i_nlink;
    memcpy(Inode->i_block, src->i_block, sizeof(Inode->i_block));
    Inode->i_blocks = src->i_blocks;
    Inode->i_flags = src->i_flags;
    return TRUE;
}

static BOOLEAN Ext2LoadInodeForOrphanScan(PEXT2_VCB Vcb, struct inode *Inode)
{
    ++preflight_load_calls;
    if (fail_preflight_load_at && preflight_load_calls == fail_preflight_load_at)
        return FALSE;
    return Ext2LoadInodeRaw(Vcb, Inode);
}

static BOOLEAN Ext2LoadInode(PEXT2_VCB Vcb, struct inode *Inode)
{
    const struct inode *src;
    ev_t *e;
    (void)Vcb;
    if (mcb_live) {
        ++load_calls;
        e = ev_begin(EV_LOAD_INODE);
        if (e)
            e->ino = Inode->i_ino;
    } else {
        ++preflight_load_calls;
        if (fail_preflight_load_at && preflight_load_calls == fail_preflight_load_at)
            return FALSE;
    }
    if (Inode->i_ino == 0 || Inode->i_ino > FAKE_MAX_INO ||
        !disk_valid[Inode->i_ino])
        return FALSE;
    src = &disk_inodes[Inode->i_ino];
    /* Ext2LoadInode's real membership lookup checks the current link. */
    if (src->i_dtime == Inode->i_ino || (src->i_dtime &&
        (src->i_dtime < EXT4_GOOD_OLD_FIRST_INO || src->i_dtime > INODES_COUNT)))
        return FALSE;
    Inode->i_size = src->i_size;
    Inode->i_dtime = src->i_dtime;
    Inode->i_mode = src->i_mode;
    Inode->i_nlink = src->i_nlink;
    memcpy(Inode->i_block, src->i_block, sizeof(Inode->i_block));
    Inode->i_blocks = src->i_blocks;
    Inode->i_flags = src->i_flags;
    return TRUE;
}

static NTSTATUS Ext2JournalStart(PEXT2_IRP_CONTEXT IrpContext, PEXT2_VCB Vcb,
                                 ULONG Blocks)
{
    (void)Vcb; (void)Blocks;
    ++start_calls;
    if (IrpContext->Handle != NULL)
        ++bad_mcb_op;      /* production asserts Handle == NULL here */
    ev_begin(EV_JOURNAL_START);   /* log the attempt regardless of outcome */
    if (fail_journal_start)
        return journal_start_error;
    if (journal_start_no_handle)
        return STATUS_SUCCESS;
    RtlZeroMemory(&cur_handle, sizeof(cur_handle));
    IrpContext->Handle = &cur_handle;
    return STATUS_SUCCESS;
}

static NTSTATUS Ext2JournalStop(PEXT2_IRP_CONTEXT IrpContext, PEXT2_VCB Vcb)
{
    handle_t *h;
    ev_t *e;
    (void)Vcb;
    h = (handle_t *)IrpContext->Handle;
    if (h == NULL) {
        ++bad_mcb_op;      /* production treats this as a no-op; here it
                              would break the one-handle-per-entry invariant */
        return STATUS_SUCCESS;
    }
    ++stop_calls;
    e = ev_begin(EV_JOURNAL_STOP);
    if (e) {
        e->h_err = h->h_err;
        e->h_sync = (int)h->h_sync;
    }
    IrpContext->Handle = NULL;   /* production clears before mapping the error */
    if (fail_journal_stop_at && stop_calls == fail_journal_stop_at)
        return journal_stop_error;
    return STATUS_SUCCESS;
}

static NTSTATUS Ext2TruncateFile(PEXT2_IRP_CONTEXT IrpContext, PEXT2_VCB Vcb,
                                 PEXT2_MCB Mcb, PLARGE_INTEGER Size)
{
    ev_t *e;
    (void)Vcb;
    ++truncate_calls;
    if (Mcb->Inode.i_sb != &vcb.sb)
        ++bad_mcb_op;
    e = ev_begin(EV_TRUNCATE);
    if (e) {
        e->ino = Mcb->Inode.i_ino;
        e->size = Size->QuadPart;
        e->nlink = (int)Mcb->Inode.i_nlink;
        e->orphan_bit = (int)Mcb->Inode.i_orphan;
        e->h_sync = (int)((handle_t *)IrpContext->Handle)->h_sync;
    }
    if (fail_truncate_at && truncate_calls == fail_truncate_at)
        return STATUS_IO_DEVICE_ERROR;
    return STATUS_SUCCESS;
}

/* Orphan splice save (production: Ext2SaveOrphanInode -> internal writer).
 * A failed save must not persist. */
static BOOLEAN Ext2SaveOrphanInode(PEXT2_IRP_CONTEXT IrpContext, PEXT2_VCB Vcb,
                                   struct inode *Inode)
{
    struct inode *dst;
    ev_t *e;
    (void)IrpContext; (void)Vcb;
    ++save_inode_calls;
    e = ev_begin(EV_SAVE_INODE);
    if (e) {
        e->ino = Inode->i_ino;
        e->dtime = (int)Inode->i_dtime;
    }
    if (Inode->i_ino == 0 || Inode->i_ino > FAKE_MAX_INO ||
        !disk_valid[Inode->i_ino])
        return FALSE;
    if (fail_save_inode_at && save_inode_calls == fail_save_inode_at)
        return FALSE;
    dst = &disk_inodes[Inode->i_ino];
    dst->i_size = Inode->i_size;
    dst->i_dtime = Inode->i_dtime;
    dst->i_mode = Inode->i_mode;
    dst->i_nlink = Inode->i_nlink;
    return TRUE;
}

static NTSTATUS Ext2FreeInode(PEXT2_IRP_CONTEXT IrpContext, PEXT2_VCB Vcb,
                              ULONG Inode, ULONG Type)
{
    ev_t *e;
    (void)IrpContext; (void)Vcb;
    ++free_inode_calls;
    e = ev_begin(EV_FREE_INODE);
    if (e) {
        e->ino = Inode;
        e->ft = (int)Type;
    }
    if (fail_free_inode_at && free_inode_calls == fail_free_inode_at)
        return STATUS_IO_DEVICE_ERROR;
    if (Inode == 0 || Inode > FAKE_MAX_INO || !disk_valid[Inode])
        return STATUS_NO_SUCH_FILE;
    disk_valid[Inode] = 0;
    RtlZeroMemory(&disk_inodes[Inode], sizeof(struct inode));
    return STATUS_SUCCESS;
}

static BOOLEAN Ext2SaveSuper(PEXT2_IRP_CONTEXT IrpContext, PEXT2_VCB Vcb)
{
    ev_t *e;
    (void)IrpContext;
    ++save_super_calls;
    e = ev_begin(EV_SAVE_SUPER);
    if (e)
        e->head = Vcb->SuperBlock->s_last_orphan;
    if (fail_save_super_at && save_super_calls == fail_save_super_at)
        return FALSE;    /* failed save must not persist */
    disk_sb.s_last_orphan = Vcb->SuperBlock->s_last_orphan;
    return TRUE;
}

static VOID Ext2InvalidateInodeCache(PEXT2_VCB Vcb, ULONG Ino)
{
    (void)Vcb; (void)Ino;
    ++invalidate_calls;
}

BOOLEAN Ext2GetOrphanState(PEXT2_VCB Vcb, ULONG Ino, ULONG *Member, ULONG *Next);

static BOOLEAN ExAcquireResourceExclusiveLite(ERESOURCE *Resource, BOOLEAN Wait)
{
    (void)Resource; (void)Wait;
    ++lock_acquires;
    return TRUE;
}

static VOID ExReleaseResourceLite(ERESOURCE *Resource)
{
    (void)Resource;
    ++lock_releases;
}

/* Subset of misc.c Ext2LinuxError covering the statuses this function can
 * pass it; every status missing from the production switch falls back to
 * -EINVAL there, mirrored here. */
static int Ext2LinuxError(NTSTATUS Status)
{
    if (NT_SUCCESS(Status))
        return 0;
    if (Status == STATUS_NO_SUCH_FILE)
        return -ENETDOWN;
    if (Status == STATUS_INSUFFICIENT_RESOURCES)
        return -ENOMEM;
    return -EINVAL;
}

/* --- real bodies extracted from Ext4Fsd sources by the runner script -----
 * orphan_replay_under_test.inc contains, in order:
 *   Ext2GetOrphanState      (ext3\generic.c)
 *   Ext2PublishOrphanState  (ext3\recover.c, static)
 *   Ext2OrphanLoadInode     (ext3\recover.c, static)
 *   Ext2OrphanDelLocked     (ext3\recover.c)
 *   Ext2OrphanDel           (ext3\recover.c)
 *   Ext2ProcessOrphanList   (ext3\recover.c)
 */

#include "orphan_replay_under_test.inc"

/* --- run helpers ---------------------------------------------------------- */

/* harness_reset() copies disk_inodes_count into the cached superblock, so
 * disk_reset()/disk_put() must run before it (run_list_fixed does that
 * ordering implicitly by being called after the disk_* helpers). */
static void harness_reset(void)
{
    memset(&ctx, 0, sizeof(ctx));
    memset(&vcb, 0, sizeof(vcb));
    memset(&esb, 0, sizeof(esb));
    vcb.SuperBlock = &esb;
    vcb.sb.s_fs_info = &vcb.sbi;
    EXT4_SB(&vcb.sb)->s_journal = &the_journal;
    vcb.McbList.Flink = &vcb.McbList;
    vcb.McbList.Blink = &vcb.McbList;
    esb.s_inodes_count = disk_inodes_count;
    memset(&cur_handle, 0, sizeof(cur_handle));
    /* injectors are NOT cleared here — tests set them between disk setup
     * and the run; see disk_reset() */
    alloc_calls = free_calls = load_calls = start_calls = stop_calls = 0;
    preflight_load_calls = 0;
    truncate_calls = save_inode_calls = free_inode_calls = save_super_calls = 0;
    invalidate_calls = lock_acquires = lock_releases = 0;
    ev_n = 0;
    ev_overflow = 0;
    mcb_live = 0;
    bad_mcb_op = 0;
}

/* Seed both the cached and the persisted orphan head, then run the real
 * function.  Tests configure the fake disk before calling this. */
static NTSTATUS run_list_fixed(unsigned int head)
{
    NTSTATUS st;
    harness_reset();
    esb.s_last_orphan = head;
    disk_sb.s_last_orphan = head;
    st = Ext2ProcessOrphanList(&ctx, &vcb);
    return st;
}

static NTSTATUS run_list_quiet(unsigned int head)
{
    NTSTATUS st;
    log_quiet = 1;
    st = run_list_fixed(head);
    log_quiet = 0;
    return st;
}

#define CHECK(cond) do {                                                  \
    if (!(cond)) {                                                        \
        printf("    check failed: %s (line %d)\n", #cond, __LINE__);      \
        ++total_failures;                                                 \
    }                                                                     \
} while (0)

/* default 3-entry chain: 12 -> 13 -> 14 */
static void put_chain_12_13_14(void)
{
    disk_reset(200);
    disk_put(12, 0, 13, 4096, (umode_t)(0040000 | 0755)); /* delete, dir  */
    disk_put(13, 2, 14, 8192, (umode_t)0100644);          /* truncate orphan */
    disk_put(14, 0, 0, 12345, (umode_t)0100644);          /* chain tail */
}

/* --- tests ----------------------------------------------------------------- */

/* Per replayed head entry the real body emits:
 *   alloc, load, start, truncate,
 *   [Ext2OrphanDel: save_super (splice), save_inode (dtime clear),
 *    invalidate], [free_inode if nlink==0], save_super (re-splice),
 *   stop, free_mcb
 */
static void t01_happy_mixed_chain_commit_sequence(void)
{
    static const ev_kind_t seq[] = {
        EV_ALLOC_MCB, EV_LOAD_INODE, EV_JOURNAL_START, EV_TRUNCATE,
        EV_SAVE_SUPER, EV_SAVE_INODE, EV_FREE_INODE, EV_SAVE_SUPER,
        EV_JOURNAL_STOP, EV_FREE_MCB,
        EV_ALLOC_MCB, EV_LOAD_INODE, EV_JOURNAL_START, EV_TRUNCATE,
        EV_SAVE_SUPER, EV_SAVE_INODE, EV_SAVE_SUPER,
        EV_JOURNAL_STOP, EV_FREE_MCB,
        EV_ALLOC_MCB, EV_LOAD_INODE, EV_JOURNAL_START, EV_TRUNCATE,
        EV_SAVE_SUPER, EV_SAVE_INODE, EV_FREE_INODE, EV_SAVE_SUPER,
        EV_JOURNAL_STOP, EV_FREE_MCB
    };
    NTSTATUS st;
    int i;
    put_chain_12_13_14();
    st = run_list_fixed(12);
    CHECK(st == STATUS_SUCCESS);
    CHECK(ev_n == 29 && ev_overflow == 0);
    for (i = 0; i < 29 && i < ev_n; ++i)
        CHECK(ev[i].kind == seq[i]);
    /* entry 12: nlink 0 dir -> truncate to 0, deleted, freed as FT_DIR.
     * Del splices+persistence precedes the dtime-clear save. */
    CHECK(ev[3].kind == EV_TRUNCATE && ev[3].ino == 12 && ev[3].size == 0 &&
          ev[3].nlink == 0 && ev[3].h_sync == 1 && ev[3].orphan_bit == 1);
    CHECK(ev[4].kind == EV_SAVE_SUPER && ev[4].head == 13);
    CHECK(ev[5].kind == EV_SAVE_INODE && ev[5].ino == 12 && ev[5].dtime == 0);
    CHECK(ev[6].kind == EV_FREE_INODE && ev[6].ino == 12 &&
          ev[6].ft == EXT2_FT_DIR);
    CHECK(ev[7].kind == EV_SAVE_SUPER && ev[7].head == 13);
    CHECK(ev[8].kind == EV_JOURNAL_STOP && ev[8].h_err == 0 &&
          ev[8].h_sync == 1);
    CHECK(ev[9].kind == EV_FREE_MCB && ev[9].ino == 12 &&
          ev[9].orphan_bit == 0);
    /* entry 13: nlink 2 -> truncated to i_size, inode kept, not freed */
    CHECK(ev[13].kind == EV_TRUNCATE && ev[13].ino == 13 &&
          ev[13].size == 8192 && ev[13].nlink == 2 && ev[13].h_sync == 1);
    CHECK(ev[14].kind == EV_SAVE_SUPER && ev[14].head == 14);
    CHECK(ev[15].kind == EV_SAVE_INODE && ev[15].ino == 13 &&
          ev[15].dtime == 0);
    CHECK(ev[17].kind == EV_JOURNAL_STOP && ev[17].h_err == 0);
    CHECK(ev[18].kind == EV_FREE_MCB && ev[18].orphan_bit == 0);
    /* entry 14: chain tail, nlink 0 reg -> freed, head emptied */
    CHECK(ev[22].kind == EV_TRUNCATE && ev[22].ino == 14 && ev[22].size == 0);
    CHECK(ev[25].kind == EV_FREE_INODE && ev[25].ino == 14 &&
          ev[25].ft == EXT2_FT_REG_FILE);
    CHECK(ev[26].kind == EV_SAVE_SUPER && ev[26].head == 0);
    /* per-entry commits land on the fake disk in order */
    CHECK(disk_valid[12] == 0 && disk_valid[14] == 0 && disk_valid[13] == 1);
    CHECK(disk_inodes[13].i_dtime == 0 && disk_inodes[13].i_nlink == 2 &&
          disk_inodes[13].i_size == 8192);
    CHECK(esb.s_last_orphan == 0 && disk_sb.s_last_orphan == 0);
    CHECK(start_calls == 3 && stop_calls == 3 && truncate_calls == 3 &&
          save_inode_calls == 3);
    CHECK(save_super_calls == 6);   /* Del splice + re-splice per entry */
    CHECK(free_inode_calls == 2 && load_calls == 3 && alloc_calls == 3 &&
          free_calls == 3);
    CHECK(invalidate_calls == 3);   /* one publish per Del */
    CHECK(lock_acquires == 6 && lock_releases == 6);   /* 2 per Del, balanced */
    CHECK(mcb_live == 0 && bad_mcb_op == 0 && ctx.Handle == NULL);
}

static void t02_nlink_positive_keeps_inode(void)
{
    NTSTATUS st;
    disk_reset(50);
    disk_put(12, 1, 0, 7777, (umode_t)0100644);
    st = run_list_fixed(12);
    CHECK(st == STATUS_SUCCESS);
    CHECK(ev_n == 9 && ev_overflow == 0); /* no FREE_INODE event */
    CHECK(ev[3].kind == EV_TRUNCATE && ev[3].size == 7777 && ev[3].nlink == 1);
    CHECK(ev[4].kind == EV_SAVE_SUPER && ev[4].head == 0);
    CHECK(free_inode_calls == 0);
    CHECK(disk_valid[12] == 1 && disk_inodes[12].i_dtime == 0 &&
          disk_inodes[12].i_size == 7777);
    CHECK(esb.s_last_orphan == 0 && disk_sb.s_last_orphan == 0);
    CHECK(start_calls == 1 && stop_calls == 1 && ctx.Handle == NULL);
    CHECK(mcb_live == 0 && bad_mcb_op == 0);
    CHECK(save_super_calls == 2 && invalidate_calls == 1);
}

static void t03_nlink_zero_dir_freed(void)
{
    NTSTATUS st;
    disk_reset(50);
    disk_put(12, 0, 0, 4096, (umode_t)(0040000 | 0755));
    st = run_list_fixed(12);
    CHECK(st == STATUS_SUCCESS);
    CHECK(ev_n == 10 && ev_overflow == 0);
    CHECK(ev[3].kind == EV_TRUNCATE && ev[3].size == 0);
    CHECK(ev[6].kind == EV_FREE_INODE && ev[6].ft == EXT2_FT_DIR);
    CHECK(disk_valid[12] == 0);
    CHECK(esb.s_last_orphan == 0 && disk_sb.s_last_orphan == 0);
    CHECK(free_inode_calls == 1 && mcb_live == 0 && ctx.Handle == NULL);
}

static void t04_empty_list_noop(void)
{
    NTSTATUS st;
    disk_reset(50);
    st = run_list_fixed(0);
    CHECK(st == STATUS_SUCCESS);
    CHECK(ev_n == 0 && ev_overflow == 0);
    CHECK(start_calls == 0 && stop_calls == 0 && alloc_calls == 0 &&
          load_calls == 0);
    CHECK(esb.s_last_orphan == 0 && mcb_live == 0 && bad_mcb_op == 0);
}

static void t05_no_journal_noop(void)
{
    NTSTATUS st;
    disk_reset(50);
    disk_put(12, 0, 0, 4096, (umode_t)0100644);
    harness_reset();
    EXT4_SB(&vcb.sb)->s_journal = NULL;
    esb.s_last_orphan = 12;
    disk_sb.s_last_orphan = 12;
    st = Ext2ProcessOrphanList(&ctx, &vcb);
    CHECK(st == STATUS_SUCCESS);
    CHECK(ev_n == 0 && start_calls == 0 && load_calls == 0);
    CHECK(esb.s_last_orphan == 12 && bad_mcb_op == 0);
}

static void t06_read_only_noop(void)
{
    NTSTATUS st;
    disk_reset(50);
    disk_put(12, 0, 0, 4096, (umode_t)0100644);
    harness_reset();
    vcb.Flags = VCB_READ_ONLY;
    esb.s_last_orphan = 12;
    disk_sb.s_last_orphan = 12;
    st = Ext2ProcessOrphanList(&ctx, &vcb);
    CHECK(st == STATUS_SUCCESS);
    CHECK(ev_n == 0 && start_calls == 0);
    CHECK(esb.s_last_orphan == 12 && disk_sb.s_last_orphan == 12);
}

static void t07_null_vcb_success(void)
{
    NTSTATUS st;
    disk_reset(50);
    harness_reset();
    st = Ext2ProcessOrphanList(&ctx, NULL);
    CHECK(st == STATUS_SUCCESS);
    CHECK(ev_n == 0 && bad_mcb_op == 0);
}

static void t08_null_irpcontext_rejected(void)
{
    NTSTATUS st;
    disk_reset(50);
    disk_put(12, 0, 0, 4096, (umode_t)0100644);
    harness_reset();
    esb.s_last_orphan = 12;
    disk_sb.s_last_orphan = 12;
    st = Ext2ProcessOrphanList(NULL, &vcb);
    CHECK(st == STATUS_INVALID_PARAMETER);
    CHECK(ev_n == 0 && start_calls == 0 && load_calls == 0);
    CHECK(esb.s_last_orphan == 12 && ctx.Handle == NULL);
}

static void t09_preset_handle_rejected(void)
{
    NTSTATUS st;
    handle_t sentinel;
    disk_reset(50);
    disk_put(12, 0, 0, 4096, (umode_t)0100644);
    harness_reset();
    esb.s_last_orphan = 12;
    disk_sb.s_last_orphan = 12;
    ctx.Handle = &sentinel;
    st = Ext2ProcessOrphanList(&ctx, &vcb);
    CHECK(st == STATUS_INVALID_PARAMETER);
    CHECK(ctx.Handle == &sentinel);   /* caller's handle untouched */
    CHECK(ev_n == 0 && start_calls == 0 && bad_mcb_op == 0);
}

static void t10_kjournald_thread_rejected(void)
{
    NTSTATUS st;
    disk_reset(50);
    disk_put(12, 0, 0, 4096, (umode_t)0100644);
    harness_reset();
    vcb.KjournaldThread = (void *)1;
    esb.s_last_orphan = 12;
    disk_sb.s_last_orphan = 12;
    st = Ext2ProcessOrphanList(&ctx, &vcb);
    CHECK(st == STATUS_INVALID_PARAMETER);
    CHECK(ev_n == 0 && start_calls == 0 && ctx.Handle == NULL);
    CHECK(esb.s_last_orphan == 12);
}

static void t11_reserved_head_ino_corrupt(void)
{
    NTSTATUS st;
    disk_reset(50);
    st = run_list_fixed(5);   /* below EXT4_GOOD_OLD_FIRST_INO */
    CHECK(st == STATUS_FILE_CORRUPT_ERROR);
    CHECK(ev_n == 0 && alloc_calls == 0 && load_calls == 0);
    CHECK(esb.s_last_orphan == 5 && disk_sb.s_last_orphan == 5);
    CHECK(mcb_live == 0 && bad_mcb_op == 0);
}

static void t12_head_beyond_inode_count_corrupt(void)
{
    NTSTATUS st;
    disk_reset(50);
    st = run_list_fixed(60);  /* 60 > s_inodes_count (50) */
    CHECK(st == STATUS_FILE_CORRUPT_ERROR);
    CHECK(ev_n == 0 && alloc_calls == 0);
    CHECK(esb.s_last_orphan == 60 && mcb_live == 0);
}

static void t13_self_loop_corrupt(void)
{
    NTSTATUS st;
    disk_reset(50);
    disk_put(12, 0, 12, 4096, (umode_t)0100644);  /* NEXT_ORPHAN == self */
    st = run_list_fixed(12);
    CHECK(st == STATUS_FILE_CORRUPT_ERROR);
    CHECK(ev_n == 0 && ev_overflow == 0);
    CHECK(start_calls == 0 && truncate_calls == 0);
    CHECK(esb.s_last_orphan == 12);   /* chain left for the next mount */
    CHECK(free_calls == 0 && mcb_live == 0 && bad_mcb_op == 0);
}

static void t14_next_beyond_inode_count_corrupt(void)
{
    NTSTATUS st;
    disk_reset(50);
    disk_put(12, 0, 60, 4096, (umode_t)0100644);  /* next 60 > count 50 */
    st = run_list_fixed(12);
    CHECK(st == STATUS_FILE_CORRUPT_ERROR);
    CHECK(ev_n == 0);
    CHECK(start_calls == 0 && esb.s_last_orphan == 12);
    CHECK(free_calls == 0 && mcb_live == 0);
}

static void t15_next_reserved_ino_corrupt(void)
{
    NTSTATUS st;
    disk_reset(50);
    disk_put(12, 0, 5, 4096, (umode_t)0100644);   /* next 5 is reserved */
    st = run_list_fixed(12);
    CHECK(st == STATUS_FILE_CORRUPT_ERROR);
    CHECK(ev_n == 0);
    CHECK(start_calls == 0 && esb.s_last_orphan == 12);
    CHECK(free_calls == 0 && mcb_live == 0);
}

static void t16_dangling_load_keeps_chain(void)
{
    NTSTATUS st;
    disk_reset(50);           /* head 12 never written to the fake table */
    st = run_list_fixed(12);
    CHECK(st == STATUS_NO_SUCH_FILE);
    CHECK(ev_n == 0);
    CHECK(start_calls == 0 && truncate_calls == 0);
    CHECK(esb.s_last_orphan == 12);   /* unchanged so the next mount retries */
    CHECK(free_calls == 0 && mcb_live == 0 && bad_mcb_op == 0);
}

static void t17_mcb_alloc_failure(void)
{
    NTSTATUS st;
    disk_reset(50);
    disk_put(12, 0, 0, 4096, (umode_t)0100644);
    fail_alloc_mcb = 1;
    st = run_list_fixed(12);
    CHECK(st == STATUS_INSUFFICIENT_RESOURCES);
    CHECK(alloc_calls == 1 && free_calls == 0 && load_calls == 0);
    CHECK(ev_n == 0 && mcb_live == 0);
    CHECK(esb.s_last_orphan == 12 && ctx.Handle == NULL);
}

static void t18_journal_start_failure(void)
{
    NTSTATUS st;
    disk_reset(50);
    disk_put(12, 0, 0, 4096, (umode_t)0100644);
    fail_journal_start = 1;
    journal_start_error = STATUS_INSUFFICIENT_RESOURCES;
    st = run_list_fixed(12);
    CHECK(st == STATUS_INSUFFICIENT_RESOURCES);
    CHECK(ev_n == 4 && ev_overflow == 0);
    CHECK(ev[0].kind == EV_ALLOC_MCB && ev[1].kind == EV_LOAD_INODE &&
          ev[2].kind == EV_JOURNAL_START && ev[3].kind == EV_FREE_MCB);
    CHECK(truncate_calls == 0 && stop_calls == 0);
    CHECK(esb.s_last_orphan == 12 && ctx.Handle == NULL);
    CHECK(mcb_live == 0 && bad_mcb_op == 0);
}

static void t19_start_success_without_handle_mapped(void)
{
    NTSTATUS st;
    disk_reset(50);
    disk_put(12, 0, 0, 4096, (umode_t)0100644);
    journal_start_no_handle = 1;
    st = run_list_fixed(12);
    CHECK(st == STATUS_UNEXPECTED_IO_ERROR);
    CHECK(ev_n == 4 && ev[3].kind == EV_FREE_MCB);
    CHECK(truncate_calls == 0 && stop_calls == 0);
    CHECK(esb.s_last_orphan == 12 && mcb_live == 0);
}

static void t20_truncate_failure_rolls_back(void)
{
    NTSTATUS st;
    disk_reset(50);
    disk_put(12, 0, 0, 4096, (umode_t)0100644);
    fail_truncate_at = 1;
    st = run_list_fixed(12);
    CHECK(st == STATUS_IO_DEVICE_ERROR);
    CHECK(ev_n == 6 && ev_overflow == 0);
    CHECK(ev[0].kind == EV_ALLOC_MCB && ev[1].kind == EV_LOAD_INODE &&
          ev[2].kind == EV_JOURNAL_START && ev[3].kind == EV_TRUNCATE &&
          ev[4].kind == EV_JOURNAL_STOP && ev[5].kind == EV_FREE_MCB);
    CHECK(ev[4].h_err == -EINVAL && ev[4].h_sync == 1);
    CHECK(save_inode_calls == 0 && free_inode_calls == 0 &&
          save_super_calls == 0);
    CHECK(esb.s_last_orphan == 12);   /* head rolled back */
    CHECK(ev[5].dtime == 0 && mcb_live == 0 && ctx.Handle == NULL);
}

/* The orphan-inode save now lives inside Ext2OrphanDel, which has already
 * spliced and persisted the head when the save fails: Del's save_failure
 * rolls the cached head back, but the persisted shadow keeps the splice.
 * This divergence is fake-disk behavior (no journal-rollback simulation),
 * asserted here as the real in-memory state machine's outcome. */
static void t21_save_inode_failure_rolls_back(void)
{
    NTSTATUS st;
    disk_reset(50);
    disk_put(12, 0, 13, 4096, (umode_t)0100644);
    disk_put(13, 0, 0, 8192, (umode_t)0100644);
    fail_save_inode_at = 1;
    st = run_list_fixed(12);
    CHECK(st == STATUS_IO_DEVICE_ERROR);
    CHECK(ev_n == 8 && ev_overflow == 0);
    CHECK(ev[3].kind == EV_TRUNCATE && ev[4].kind == EV_SAVE_SUPER &&
          ev[5].kind == EV_SAVE_INODE && ev[6].kind == EV_JOURNAL_STOP &&
          ev[7].kind == EV_FREE_MCB);
    CHECK(ev[4].head == 13);          /* splice value was set before the save */
    CHECK(ev[5].dtime == 0);          /* clear was attempted */
    CHECK(ev[6].h_err == -EIO);       /* retain the splice's original error */
    CHECK(free_inode_calls == 0);
    CHECK(save_super_calls == 1);
    /* failed orphan-inode save must not persist the NEXT_ORPHAN clear */
    CHECK(disk_inodes[12].i_dtime == 13);
    CHECK(esb.s_last_orphan == 12);       /* cached head rolled back */
    CHECK(disk_sb.s_last_orphan == 13);   /* earlier splice did persist */
    CHECK(ev[7].dtime == 13);         /* Mcb dtime restored to next */
    CHECK(mcb_live == 0 && ctx.Handle == NULL);
}

static void t22_free_inode_failure_rolls_back(void)
{
    NTSTATUS st;
    disk_reset(50);
    disk_put(12, 0, 13, 4096, (umode_t)0100644);
    disk_put(13, 0, 0, 8192, (umode_t)0100644);
    fail_free_inode_at = 1;
    st = run_list_fixed(12);
    CHECK(st == STATUS_IO_DEVICE_ERROR);
    CHECK(ev_n == 9 && ev_overflow == 0);
    CHECK(ev[4].kind == EV_SAVE_SUPER && ev[5].kind == EV_SAVE_INODE &&
          ev[6].kind == EV_FREE_INODE && ev[7].kind == EV_JOURNAL_STOP &&
          ev[8].kind == EV_FREE_MCB);
    CHECK(ev[7].h_err == -EINVAL);
    CHECK(save_super_calls == 1);     /* re-splice save never reached */
    CHECK(disk_valid[12] == 1);       /* failed free keeps the inode */
    /* write-through fake disk: Del's save already persisted dtime=0; the
     * function rolls back only the in-memory head — no journal-rollback
     * semantics are simulated here. */
    CHECK(disk_inodes[12].i_dtime == 0);
    CHECK(esb.s_last_orphan == 12);
    CHECK(ev[8].dtime == 13 && mcb_live == 0 && ctx.Handle == NULL);
}

static void t23_save_super_failure_rolls_back(void)
{
    NTSTATUS st;
    disk_reset(50);
    disk_put(12, 1, 13, 4096, (umode_t)0100644);  /* nlink > 0: no free */
    disk_put(13, 1, 0, 4096, (umode_t)0100644);
    fail_save_super_at = 1;   /* Del's splice persistence fails */
    st = run_list_fixed(12);
    CHECK(st == STATUS_IO_DEVICE_ERROR);
    CHECK(ev_n == 7 && ev_overflow == 0);
    CHECK(ev[3].kind == EV_TRUNCATE && ev[4].kind == EV_SAVE_SUPER &&
          ev[5].kind == EV_JOURNAL_STOP && ev[6].kind == EV_FREE_MCB);
    CHECK(ev[5].h_err == -EIO);       /* retain the splice's original error */
    CHECK(save_inode_calls == 0 && free_inode_calls == 0);
    CHECK(save_super_calls == 1);
    CHECK(disk_sb.s_last_orphan == 12);   /* failed persist keeps old head */
    CHECK(esb.s_last_orphan == 12);       /* cached head rolled back */
    CHECK(ev[6].dtime == 13 && mcb_live == 0);
}

static void t24_journal_stop_failure_rolls_back_splice(void)
{
    NTSTATUS st;
    disk_reset(50);
    disk_put(12, 0, 0, 4096, (umode_t)0100644);   /* single-entry chain */
    fail_journal_stop_at = 1;
    journal_stop_error = STATUS_IO_DEVICE_ERROR;
    st = run_list_fixed(12);
    CHECK(st == STATUS_IO_DEVICE_ERROR);
    CHECK(ev_n == 10 && ev_overflow == 0);
    CHECK(ev[6].kind == EV_FREE_INODE && ev[7].kind == EV_SAVE_SUPER &&
          ev[8].kind == EV_JOURNAL_STOP && ev[9].kind == EV_FREE_MCB);
    CHECK(ev[8].h_err == 0 && ev[8].h_sync == 1); /* entry itself had no err */
    /* stop failed after a successful entry: splice is undone in memory.
     * Write-through note: truncate/free/saves already hit the fake disk and
     * are NOT undone — no crash-atomicity claim is made. */
    CHECK(esb.s_last_orphan == 12);
    CHECK(disk_sb.s_last_orphan == 0);    /* both saves did persist */
    CHECK(truncate_calls == 1 && free_inode_calls == 1);
    CHECK(save_super_calls == 2);
    CHECK(ev[9].dtime == 0 && mcb_live == 0 && ctx.Handle == NULL);
}

static void t25_partial_commit_visible_before_failure(void)
{
    NTSTATUS st;
    put_chain_12_13_14();
    fail_truncate_at = 2;    /* entry 12 commits, entry 13 fails */
    st = run_list_fixed(12);
    CHECK(st == STATUS_IO_DEVICE_ERROR);
    CHECK(ev_n == 16 && ev_overflow == 0);
    CHECK(ev[4].kind == EV_SAVE_SUPER && ev[4].head == 13 &&
          ev[7].kind == EV_SAVE_SUPER && ev[8].kind == EV_JOURNAL_STOP &&
          ev[9].kind == EV_FREE_MCB);
    CHECK(ev[13].kind == EV_TRUNCATE && ev[14].kind == EV_JOURNAL_STOP &&
          ev[15].kind == EV_FREE_MCB);
    CHECK(ev[14].h_err == -EINVAL);
    /* entry 12 fully committed; replay stops with head at the failing entry */
    CHECK(disk_valid[12] == 0 && free_inode_calls == 1);
    CHECK(disk_sb.s_last_orphan == 13);   /* persisted per-entry commit */
    CHECK(esb.s_last_orphan == 13);       /* rolled back to failing entry */
    CHECK(start_calls == 2 && stop_calls == 2 && save_super_calls == 2);
    CHECK(truncate_calls == 2 && save_inode_calls == 1);
    CHECK(mcb_live == 0 && ctx.Handle == NULL);
}

static void t26_double_fault_first_error_wins(void)
{
    NTSTATUS st;
    disk_reset(50);
    disk_put(12, 0, 0, 4096, (umode_t)0100644);
    fail_truncate_at = 1;
    fail_journal_stop_at = 1;
    journal_stop_error = STATUS_INVALID_PARAMETER;
    st = run_list_fixed(12);
    CHECK(st == STATUS_IO_DEVICE_ERROR);   /* truncate error kept */
    CHECK(ev_n == 6);
    CHECK(ev[4].kind == EV_JOURNAL_STOP && ev[4].h_err == -EINVAL);
    CHECK(esb.s_last_orphan == 12 && mcb_live == 0 && ctx.Handle == NULL);
}

static void t27_chain_cap_left_for_next_mount(void)
{
    NTSTATUS st;
    unsigned int i;
    const unsigned int count = 0x10000u + 1;   /* one past the safety cap */
    disk_reset(65600);
    for (i = 0; i < count; ++i)
        disk_put(12 + i, 1, (i + 1 < count) ? 12 + i + 1 : 0, 100,
                 (umode_t)0100644);
    st = run_list_quiet(12);
    CHECK(st == STATUS_NOT_SUPPORTED);
    CHECK(start_calls == 0 && stop_calls == 0);
    CHECK(load_calls == 0 && truncate_calls == 0 && save_inode_calls == 0);
    CHECK(preflight_load_calls == 0x10000 && save_super_calls == 0);
    CHECK(free_inode_calls == 0);
    CHECK(esb.s_last_orphan == 12);
    CHECK(disk_sb.s_last_orphan == 12);
    CHECK(disk_valid[12 + 0x10000] == 1);
    CHECK(disk_valid[12 + 0x10000 - 1] == 1);   /* last processed kept */
    CHECK(disk_inodes[12 + 0x10000 - 1].i_dtime == 12 + 0x10000);
    CHECK(mcb_live == 0 && bad_mcb_op == 0 && ctx.Handle == NULL);
    CHECK(ev_overflow == 0);
}

/* A dangling next orphan is rejected before the first entry is changed. */
static void t28_dangling_next_load_stops_cleanly(void)
{
    NTSTATUS st;
    disk_reset(50);
    disk_put(12, 0, 13, 4096, (umode_t)0100644);   /* 13 exists only as
                                                      a chain link */
    st = run_list_fixed(12);
    CHECK(st == STATUS_NO_SUCH_FILE);
    CHECK(ev_n == 0 && ev_overflow == 0);
    CHECK(start_calls == 0 && stop_calls == 0);
    CHECK(disk_valid[12] == 1 && free_inode_calls == 0);
    CHECK(esb.s_last_orphan == 12 && disk_sb.s_last_orphan == 12);
    CHECK(mcb_live == 0 && bad_mcb_op == 0 && ctx.Handle == NULL);
}

static void t29_indirect_orphan_with_blocks_fails_closed(void)
{
    NTSTATUS st;
    disk_reset(50);
    disk_put(12, 0, 0, 0, (umode_t)0100644);
    disk_inodes[12].i_block[14] = 123;
    disk_inodes[12].i_blocks = 8;
    st = run_list_fixed(12);
    CHECK(st == STATUS_NOT_SUPPORTED);
    CHECK(esb.s_last_orphan == 12 && disk_sb.s_last_orphan == 12);
    CHECK(disk_valid[12] == 1 && start_calls == 0 && truncate_calls == 0 &&
          free_inode_calls == 0 && mcb_live == 0);

    disk_reset(50);
    disk_put(12, 1, 0, 0, (umode_t)0100644);
    disk_inodes[12].i_block[0] = 123;
    st = run_list_fixed(12);
    CHECK(st == STATUS_NOT_SUPPORTED);
    CHECK(esb.s_last_orphan == 12 && start_calls == 0 && truncate_calls == 0);

    disk_reset(50);
    disk_put(12, 1, 0, 0, (umode_t)0100644);
    disk_inodes[12].i_blocks = 8;
    st = run_list_fixed(12);
    CHECK(st == STATUS_NOT_SUPPORTED);
    CHECK(esb.s_last_orphan == 12 && start_calls == 0 && truncate_calls == 0);
}

static void t30_cycle_rejected_before_replay(void)
{
    NTSTATUS st;
    disk_reset(50);
    disk_put(12, 0, 13, 0, (umode_t)0100644);
    disk_put(13, 0, 14, 0, (umode_t)0100644);
    disk_put(14, 0, 13, 0, (umode_t)0100644);
    st = run_list_fixed(12);
    CHECK(st == STATUS_FILE_CORRUPT_ERROR);
    CHECK(esb.s_last_orphan == 12 && disk_sb.s_last_orphan == 12);
    CHECK(disk_valid[12] && disk_valid[13] && disk_valid[14]);
    CHECK(start_calls == 0 && truncate_calls == 0 && free_inode_calls == 0);
    CHECK(preflight_load_calls > 0 && mcb_live == 0);
}

static void t31_preflight_read_failure_preserves_chain(void)
{
    NTSTATUS st;
    disk_reset(50);
    disk_put(12, 0, 13, 0, (umode_t)0100644);
    disk_put(13, 0, 0, 0, (umode_t)0100644);
    fail_preflight_load_at = 2;
    st = run_list_fixed(12);
    CHECK(st == STATUS_NO_SUCH_FILE);
    CHECK(esb.s_last_orphan == 12 && disk_sb.s_last_orphan == 12);
    CHECK(disk_valid[12] && disk_valid[13]);
    CHECK(start_calls == 0 && truncate_calls == 0 && free_inode_calls == 0);
}

static void t32_all_indirect_inode_slots_fail_closed(void)
{
    unsigned int slot, links;
    NTSTATUS st;
    for (links = 0; links <= 1; ++links) {
        for (slot = 0; slot < 15; ++slot) {
            disk_reset(50);
            disk_put(12, links, 0, 0, (umode_t)0100644);
            disk_inodes[12].i_block[slot] = 123;
            disk_inodes[12].i_blocks = 8;
            st = run_list_fixed(12);
            CHECK(st == STATUS_NOT_SUPPORTED);
            CHECK(esb.s_last_orphan == 12 && disk_sb.s_last_orphan == 12);
            CHECK(disk_valid[12] && start_calls == 0 && truncate_calls == 0 &&
                  free_inode_calls == 0);
        }
    }
}

/* --- runner ----------------------------------------------------------------- */

struct test_entry {
    const char *name;
    void (*fn)(void);
};

static const struct test_entry tests[] = {
    { "t01_happy_mixed_chain_commit_sequence",
      t01_happy_mixed_chain_commit_sequence },
    { "t02_nlink_positive_keeps_inode",        t02_nlink_positive_keeps_inode },
    { "t03_nlink_zero_dir_freed",              t03_nlink_zero_dir_freed },
    { "t04_empty_list_noop",                   t04_empty_list_noop },
    { "t05_no_journal_noop",                   t05_no_journal_noop },
    { "t06_read_only_noop",                    t06_read_only_noop },
    { "t07_null_vcb_success",                  t07_null_vcb_success },
    { "t08_null_irpcontext_rejected",          t08_null_irpcontext_rejected },
    { "t09_preset_handle_rejected",            t09_preset_handle_rejected },
    { "t10_kjournald_thread_rejected",         t10_kjournald_thread_rejected },
    { "t11_reserved_head_ino_corrupt",         t11_reserved_head_ino_corrupt },
    { "t12_head_beyond_inode_count_corrupt",
      t12_head_beyond_inode_count_corrupt },
    { "t13_self_loop_corrupt",                 t13_self_loop_corrupt },
    { "t14_next_beyond_inode_count_corrupt",
      t14_next_beyond_inode_count_corrupt },
    { "t15_next_reserved_ino_corrupt",         t15_next_reserved_ino_corrupt },
    { "t16_dangling_load_keeps_chain",         t16_dangling_load_keeps_chain },
    { "t17_mcb_alloc_failure",                 t17_mcb_alloc_failure },
    { "t18_journal_start_failure",             t18_journal_start_failure },
    { "t19_start_success_without_handle_mapped",
      t19_start_success_without_handle_mapped },
    { "t20_truncate_failure_rolls_back",       t20_truncate_failure_rolls_back },
    { "t21_save_inode_failure_rolls_back",     t21_save_inode_failure_rolls_back },
    { "t22_free_inode_failure_rolls_back",     t22_free_inode_failure_rolls_back },
    { "t23_save_super_failure_rolls_back",     t23_save_super_failure_rolls_back },
    { "t24_journal_stop_failure_rolls_back_splice",
      t24_journal_stop_failure_rolls_back_splice },
    { "t25_partial_commit_visible_before_failure",
      t25_partial_commit_visible_before_failure },
    { "t26_double_fault_first_error_wins",     t26_double_fault_first_error_wins },
    { "t27_chain_cap_left_for_next_mount",     t27_chain_cap_left_for_next_mount },
    { "t28_dangling_next_load_stops_cleanly",
      t28_dangling_next_load_stops_cleanly },
    { "t29_indirect_orphan_with_blocks_fails_closed",
      t29_indirect_orphan_with_blocks_fails_closed },
    { "t30_cycle_rejected_before_replay", t30_cycle_rejected_before_replay },
    { "t31_preflight_read_failure_preserves_chain", t31_preflight_read_failure_preserves_chain },
    { "t32_all_indirect_inode_slots_fail_closed", t32_all_indirect_inode_slots_fail_closed }
};

int main(void)
{
    const size_t n = sizeof(tests) / sizeof(tests[0]);
    size_t i;
    int failed = 0;

    for (i = 0; i < n; ++i) {
        int before = total_failures;
        int bad;
        tests[i].fn();
        bad = total_failures != before;
        printf("%s %s\n", bad ? "FAIL" : "PASS", tests[i].name);
        if (bad)
            failed = 1;
    }

    if (!failed)
        printf("PASS: orphan replay harness - %u tests\n", (unsigned)n);
    else
        printf("FAIL: %d check(s) failed\n", total_failures);
    return failed;
}
