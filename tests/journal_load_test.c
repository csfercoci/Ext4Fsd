/* Host fault-injection harness for actual journal mount/recovery functions. */
#include <stdio.h>
#include <string.h>

#define DEBUG(level, args) ((void)0)
#define TRUE 1
#define EXT3_FEATURE_INCOMPAT_RECOVER 4
#define VCB_JOURNAL_RECOVER 8
#define EIO 5
#define EROFS 30
#define EINVAL 22
#define ENOMEM 12
#define IsFlagOn(value, flag) (((value) & (flag)) != 0)
#define ClearLongFlag(value, flag) ((value) &= ~(flag))
#define SetLongFlag(value, flag) ((value) |= (flag))
#define EXT4_SB(sb) (&(sb)->sbi)
#define IN
#define FALSE 0
#define STATUS_SUCCESS 0
#define STATUS_IO_DEVICE_ERROR (-1)
#define STATUS_FILE_CORRUPT_ERROR (-2)
#define STATUS_INVALID_PARAMETER (-3)
#define NT_SUCCESS(x) ((x) >= 0)
#define le32_to_cpu(v) (v)
#define cpu_to_le32(v) (v)

typedef int INT;
typedef int NTSTATUS;
typedef unsigned long ULONG, *PULONG;
typedef struct { int h_err; } handle_t;
typedef struct { handle_t *Handle; } IRP_CONTEXT, *PEXT2_IRP_CONTEXT;
struct inode { ULONG i_ino; struct super_block *i_sb; ULONG i_dtime, i_orphan; };
struct journal_s { struct inode *j_inode; };
typedef struct journal_s journal_t;
struct ext4_sb_info { journal_t *s_journal; void *s_journal_mcb; int s_gd_lock; };
struct super_block { struct ext4_sb_info sbi; };
struct block_device { int unused; };
struct ext3_super_block { ULONG s_feature_incompat, s_last_orphan; };
typedef struct { struct inode Inode; } EXT2_MCB, *PEXT2_MCB;
typedef struct {
    struct super_block sb;
    struct block_device bd;
    struct ext3_super_block *SuperBlock;
    int MainResource;
    int McbLock;
    struct ext4_sb_info sbi;
    ULONG Flags;
} EXT2_VCB, *PEXT2_VCB;

static EXT2_MCB mcb;
static journal_t journal;
static int fail_allocate, fail_load, fail_init, fail_replay, fail_wipe, fail_clean_load;
static int dirty_journal, load_calls, wipe_calls;
static int mcb_live, free_count, destroy_count, bad_destroy;
static int fail_refresh_super, fail_refresh_group, fail_save_super, fail_sync;
static int read_only, sync_calls;
static int inode_save_calls, fail_inode_save;

static PEXT2_MCB Ext2AllocateMcb(PEXT2_VCB vcb, void *name, void *parent, int flags)
{
    (void)vcb; (void)name; (void)parent; (void)flags;
    if (fail_allocate) return NULL;
    memset(&mcb, 0, sizeof(mcb));
    mcb_live = 1;
    return &mcb;
}
static int Ext2LoadInode(PEXT2_VCB vcb, struct inode *inode)
{
    (void)vcb; (void)inode;
    return !fail_load;
}
static void Ext2FreeMcb(PEXT2_VCB vcb, PEXT2_MCB value)
{
    (void)vcb;
    if (value != &mcb || !mcb_live) { fprintf(stderr, "invalid MCB free\n"); ++bad_destroy; }
    mcb_live = 0;
    ++free_count;
}
static void ExAcquireResourceExclusiveLite(int *resource, int wait) { (void)resource; (void)wait; }
static void ExReleaseResourceLite(int *resource) { (void)resource; }
static int Ext2CheckJournal(PEXT2_VCB vcb, PULONG ino) { (void)vcb; *ino = 8; return 1; }
static journal_t *jbd2_journal_init_inode(struct inode *inode)
{
    if (fail_init) return NULL;
    journal.j_inode = inode;
    return &journal;
}
static int jbd2_journal_load(journal_t *value)
{
    (void)value;
    ++load_calls;
    return (fail_replay || fail_clean_load) ? -1 : 0;
}
static int jbd2_journal_wipe(journal_t *value, int write)
{
    (void)value; (void)write;
    ++wipe_calls;
    return fail_wipe ? -1 : 0;
}
static int ext4_has_feature_journal_needs_recovery(struct super_block *sb)
{
    (void)sb;
    return dirty_journal;
}
static int Ext2RefreshSuper(PEXT2_IRP_CONTEXT ctx, PEXT2_VCB vcb) { (void)ctx; (void)vcb; return !fail_refresh_super; }
static int Ext2RefreshGroup(PEXT2_IRP_CONTEXT ctx, PEXT2_VCB vcb) { (void)ctx; (void)vcb; return !fail_refresh_group; }
static int Ext2SaveSuper(PEXT2_IRP_CONTEXT ctx, PEXT2_VCB vcb) { (void)ctx; (void)vcb; return !fail_save_super; }
static int sync_blockdev(struct block_device *bd) { (void)bd; return ++sync_calls == fail_sync ? -EIO : 0; }
static int IsVcbReadOnly(PEXT2_VCB vcb) { (void)vcb; return read_only; }
static int jbd2_journal_destroy(journal_t *value)
{
    ++destroy_count;
    /* A real destroy calls iput on a non-NULL j_inode. */
    if (value != &journal || value->j_inode != NULL || !mcb_live) ++bad_destroy;
    return 0;
}
static int Ext2SaveOrphanInode(PEXT2_IRP_CONTEXT ctx, PEXT2_VCB vcb, struct inode *inode)
{
    (void)ctx; (void)vcb; (void)inode;
    return ++inode_save_calls != fail_inode_save;
}
static int Ext2GetOrphanState(PEXT2_VCB vcb, ULONG ino, ULONG *member, ULONG *next)
{
    (void)ino;
    *member = vcb->SuperBlock->s_last_orphan != 6;
    *next = 3;
    return 1;
}
static void Ext2PublishOrphanState(PEXT2_VCB vcb, ULONG ino, ULONG member, ULONG next)
{
    (void)vcb; (void)ino; (void)member; (void)next;
}
static int Ext2OrphanLoadInode(PEXT2_VCB vcb, ULONG ino, struct inode *inode)
{
    inode->i_ino = ino;
    inode->i_sb = &vcb->sb;
    inode->i_dtime = 8;
    inode->i_orphan = 1;
    return 1;
}

#include "journal_load_under_test.inc"

static int run_case(int scenario)
{
    EXT2_VCB vcb = {0};
    struct ext3_super_block disk_sb = {0};
    int rc, expected_free, expected_destroy;

    vcb.SuperBlock = &disk_sb;
    fail_allocate = scenario == 1;
    fail_load = scenario == 2;
    fail_init = scenario == 3;
    fail_replay = scenario == 4;
    fail_wipe = scenario == 5;
    fail_clean_load = scenario == 6;
    fail_refresh_super = scenario == 8;
    fail_refresh_group = scenario == 9;
    fail_save_super = scenario == 10;
    fail_sync = scenario == 11 ? 1 : scenario == 12 ? 2 : 0;
    read_only = scenario == 13;
    dirty_journal = scenario == 4 || (scenario >= 7 && scenario <= 12);
    disk_sb.s_feature_incompat = dirty_journal ? EXT3_FEATURE_INCOMPAT_RECOVER : 0;
    vcb.Flags = dirty_journal ? VCB_JOURNAL_RECOVER : 0;
    mcb_live = free_count = destroy_count = bad_destroy = 0;
    load_calls = wipe_calls = 0;
    sync_calls = 0;
    memset(&journal, 0, sizeof(journal));
    rc = Ext2RecoverJournal(NULL, &vcb);
    expected_free = (scenario >= 2 && scenario <= 6) || (scenario >= 8 && scenario <= 12);
    expected_destroy = (scenario >= 4 && scenario <= 6) || (scenario >= 8 && scenario <= 12);
    if (((scenario == 0 || scenario == 7) ? rc != 0 : rc == 0) ||
        free_count != expected_free || destroy_count != expected_destroy || bad_destroy ||
        (scenario != 0 && scenario != 7 && (mcb_live || vcb.sb.sbi.s_journal || vcb.sb.sbi.s_journal_mcb)) ||
        ((scenario == 0 || scenario == 7) && (!mcb_live || vcb.sb.sbi.s_journal != &journal ||
                                             vcb.sb.sbi.s_journal_mcb != &mcb)) ||
        load_calls != ((scenario == 0 || scenario == 4 || scenario == 6 ||
                        (scenario >= 7 && scenario <= 12)) ? 1 : 0) ||
        wipe_calls != ((scenario == 0 || scenario == 5 || scenario == 6) ? 1 : 0) ||
        (scenario >= 8 && scenario <= 12 &&
         (!(disk_sb.s_feature_incompat & EXT3_FEATURE_INCOMPAT_RECOVER) ||
          !(vcb.Flags & VCB_JOURNAL_RECOVER)))) {
        fprintf(stderr, "FAIL scenario=%d rc=%d free=%d destroy=%d invalid=%d live=%d load=%d wipe=%d\n",
                scenario, rc, free_count, destroy_count, bad_destroy, mcb_live, load_calls, wipe_calls);
        return 1;
    }
    return 0;
}

static int run_orphan_case(int head, int fail_inode, int fail_super, int add)
{
    struct ext3_super_block disk_sb = {0};
    EXT2_VCB vcb = {0};
    handle_t handle = {0};
    IRP_CONTEXT ctx = {&handle};
    struct inode inode = {0};
    NTSTATUS status;
    vcb.SuperBlock = &disk_sb;
    vcb.sb.sbi.s_journal = &journal;
    inode.i_ino = 8;
    inode.i_sb = &vcb.sb;
    inode.i_dtime = add ? 0 : 3;
    inode.i_orphan = add ? 0 : 1;
    disk_sb.s_last_orphan = add ? 6 : head ? 8 : 7;
    inode_save_calls = 0;
    fail_inode_save = fail_inode;
    fail_save_super = fail_super;
    status = add ? Ext2OrphanAdd(&ctx, &vcb, &inode) :
                   Ext2OrphanDel(&ctx, &vcb, &inode);
    if (fail_inode || fail_super) {
        if (status == STATUS_SUCCESS || handle.h_err != -EIO ||
            disk_sb.s_last_orphan != (add ? 6u : head ? 8u : 7u) ||
            inode.i_dtime != (add ? 0u : 3u) || inode.i_orphan != (add ? 0u : 1u))
            return 1;
    } else if (status != STATUS_SUCCESS || handle.h_err) {
        return 1;
    }
    return 0;
}

int main(void)
{
    int i;
    for (i = 0; i <= 13; ++i)
        if (run_case(i)) return 1;
    if (run_orphan_case(1, 0, 1, 0) || run_orphan_case(1, 1, 0, 0) ||
        run_orphan_case(0, 1, 0, 0) || run_orphan_case(0, 2, 0, 0) ||
        run_orphan_case(0, 1, 0, 1) || run_orphan_case(0, 0, 1, 1) ||
        run_orphan_case(1, 0, 0, 0) || run_orphan_case(0, 0, 0, 0)) {
        fputs("FAIL: orphan save failure atomicity\n", stderr);
        return 1;
    }
    puts("PASS: journal mount/recovery failures and orphan save failure atomicity");
    return 0;
}
