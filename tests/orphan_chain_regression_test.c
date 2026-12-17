/* Exercise actual runtime orphan functions against a tiny in-memory inode store.
 * This does not model journal commits, locking, or crash consistency. */
#include <stdio.h>
#include <string.h>
#include <stddef.h>

#define IN
#define TRUE 1
#define FALSE 0
#define DEBUG(level, args) ((void)0)
#define EIO 5
#define STATUS_SUCCESS 0
#define STATUS_IO_DEVICE_ERROR (-1)
#define STATUS_FILE_CORRUPT_ERROR (-2)
#define STATUS_INVALID_PARAMETER (-3)
#define NT_SUCCESS(x) ((x) >= 0)
#define INODES_COUNT 12
#define EXT4_GOOD_OLD_FIRST_INO 11
#define VOID void
#define CONTAINING_RECORD(p,t,f) ((t *)((char *)(p) - offsetof(t,f)))
#define ExAcquireResourceExclusiveLite(p,w) ((void)(p))
#define ExReleaseResourceLite(p) ((void)(p))
#define le32_to_cpu(x) (x)
#define cpu_to_le32(x) (x)
#define EXT4_SB(sb) (&(sb)->sbi)

typedef unsigned long ULONG;
typedef int NTSTATUS;
typedef int BOOLEAN;
typedef struct list_entry { struct list_entry *Flink, *Blink; } LIST_ENTRY, *PLIST_ENTRY;
typedef struct { int h_err; } handle_t;
typedef struct { handle_t *Handle; } IRP_CONTEXT, *PEXT2_IRP_CONTEXT;
struct super_block;
struct inode { ULONG i_ino, i_dtime, i_orphan, i_nlink; struct super_block *i_sb; };
typedef struct { struct inode Inode; LIST_ENTRY Link; } EXT2_MCB, *PEXT2_MCB;
struct ext4_sb_info { void *s_journal; int s_gd_lock; };
struct super_block { struct ext4_sb_info sbi; };
struct ext3_super_block { ULONG s_last_orphan; };
typedef struct { struct super_block sb; struct ext3_super_block *SuperBlock;
    struct ext4_sb_info sbi; int McbLock; LIST_ENTRY McbList; } EXT2_VCB, *PEXT2_VCB;

/* Inodes saved by number are separate from the caller's live copies. */
static struct inode stored[13];
static int fail_save, saves;
static int Ext2OrphanLoadInode(PEXT2_VCB vcb, ULONG ino, struct inode *inode);
static int Ext2ReconcileOrphanInode(PEXT2_VCB vcb, struct inode *inode, ULONG dtime);
static int Ext2SaveOrphanInode(PEXT2_IRP_CONTEXT ctx, PEXT2_VCB vcb, struct inode *inode)
{
    (void)ctx; (void)vcb;
    if (++saves == fail_save) return FALSE;
    if (inode->i_ino >= 13) return FALSE;
    stored[inode->i_ino] = *inode;
    return TRUE;
}
static int Ext2SaveInode(PEXT2_IRP_CONTEXT ctx, PEXT2_VCB vcb, struct inode *inode)
{
    if (!Ext2ReconcileOrphanInode(vcb, inode, stored[inode->i_ino].i_dtime)) return FALSE;
    return Ext2SaveOrphanInode(ctx, vcb, inode);
}
static int Ext2SaveSuper(PEXT2_IRP_CONTEXT ctx, PEXT2_VCB vcb)
{
    (void)ctx; (void)vcb;
    if (++saves == fail_save) return FALSE;
    return TRUE;
}
static int Ext2LoadInodeRaw(PEXT2_VCB vcb, struct inode *inode)
{
    return Ext2OrphanLoadInode(vcb, inode->i_ino, inode);
}
static void Ext2InvalidateInodeCache(PEXT2_VCB vcb, ULONG ino) { (void)vcb; (void)ino; }
static int Ext2OrphanLoadInode(PEXT2_VCB vcb, ULONG ino, struct inode *inode)
{
    (void)vcb;
    if (ino >= 13 || stored[ino].i_ino != ino) return FALSE;
    *inode = stored[ino];
    return TRUE;
}

#include "orphan_chain_under_test.inc"

static int run_sequence(int intermediate_save)
{
    EXT2_VCB vcb = {0};
    struct ext3_super_block super = {0};
    struct inode a = {0}, b = {0};
    handle_t handle = {0};
    IRP_CONTEXT ctx = {&handle};
    memset(stored, 0, sizeof(stored));
    fail_save = saves = 0;
    vcb.SuperBlock = &super;
    vcb.McbList.Flink = vcb.McbList.Blink = &vcb.McbList;
    vcb.sb.sbi.s_journal = &handle;
    a.i_ino = 11; a.i_sb = &vcb.sb;
    b.i_ino = 12; b.i_sb = &vcb.sb;
    if (Ext2OrphanAdd(&ctx, &vcb, &a) ||
        Ext2OrphanAdd(&ctx, &vcb, &b) ||
        Ext2OrphanDel(&ctx, &vcb, &a)) {
        fputs("FAIL: orphan setup failed\n", stderr);
        return -1;
    }
    if (intermediate_save && !Ext2SaveInode(&ctx, &vcb, &b)) return -1;
    if (Ext2OrphanDel(&ctx, &vcb, &b)) {
        fputs("FAIL: orphan removal failed\n", stderr);
        return -1;
    }
    if (super.s_last_orphan != 0) {
        fprintf(stderr, "FAIL: removed inode %lu returned to orphan head (intermediate_save=%d)\n",
                super.s_last_orphan, intermediate_save);
        return 1;
    }
    return 0;
}

static int run_faults(void)
{
    int failure, head;
    for (head = 0; head != 2; ++head) for (failure = 1; failure != 3; ++failure) {
        EXT2_VCB vcb = {0};
        struct ext3_super_block super = {0};
        struct inode a = {11, 0, 0, 1, &vcb.sb}, b = {12, 0, 0, 1, &vcb.sb};
        EXT2_MCB live = {0};
        handle_t handle = {0}; IRP_CONTEXT ctx = {&handle};
        memset(stored, 0, sizeof(stored)); fail_save = saves = 0;
        vcb.SuperBlock = &super; vcb.sb.sbi.s_journal = &handle;
        vcb.McbList.Flink = vcb.McbList.Blink = &live.Link;
        live.Link.Flink = live.Link.Blink = &vcb.McbList;
        if (Ext2OrphanAdd(&ctx, &vcb, &a) || Ext2OrphanAdd(&ctx, &vcb, &b)) return 1;
        live.Inode = b;
        saves = 0; fail_save = failure;
        if (Ext2OrphanDel(&ctx, &vcb, head ? &b : &a) != STATUS_IO_DEVICE_ERROR ||
            handle.h_err != -EIO || super.s_last_orphan != 12 ||
            live.Inode.i_dtime != 11 || !live.Inode.i_orphan) {
            fputs("FAIL: failed splice published state or failed to poison transaction\n", stderr);
            return 1;
        }
    }
    for (failure = 1; failure != 3; ++failure) {
        EXT2_VCB vcb = {0}; struct ext3_super_block super = {0};
        struct inode a = {11, 12345, 0, 0, &vcb.sb};
        handle_t handle = {0}; IRP_CONTEXT ctx = {&handle};
        memset(stored, 0, sizeof(stored)); saves = 0; fail_save = failure;
        vcb.SuperBlock = &super; vcb.sb.sbi.s_journal = &handle;
        vcb.McbList.Flink = vcb.McbList.Blink = &vcb.McbList;
        if (Ext2OrphanAdd(&ctx, &vcb, &a) != STATUS_IO_DEVICE_ERROR ||
            handle.h_err != -EIO || super.s_last_orphan != 0 ||
            a.i_dtime != 12345 || a.i_orphan) return 1;
    }
    return 0;
}

static int run_copies(void)
{
    EXT2_VCB vcb = {0}; struct ext3_super_block super = {0};
    struct inode a = {11, 0, 0, 1, &vcb.sb}, b = {12, 0, 0, 1, &vcb.sb}, stale;
    EXT2_MCB live = {0}; handle_t handle = {0}; IRP_CONTEXT ctx = {&handle};
    memset(stored, 0, sizeof(stored)); fail_save = saves = 0;
    vcb.SuperBlock = &super; vcb.sb.sbi.s_journal = &handle;
    vcb.McbList.Flink = vcb.McbList.Blink = &live.Link;
    live.Link.Flink = live.Link.Blink = &vcb.McbList;
    if (Ext2OrphanAdd(&ctx, &vcb, &a) || Ext2OrphanAdd(&ctx, &vcb, &b)) return 1;
    live.Inode = b; stale = b; stale.i_orphan = 0;
    if (Ext2OrphanAdd(&ctx, &vcb, &stale) || super.s_last_orphan != 12 ||
        stale.i_dtime != 11 || !stale.i_orphan) return 1;
    if (Ext2OrphanDel(&ctx, &vcb, &a) || live.Inode.i_dtime != 0) return 1;
    stale.i_dtime = 11; stale.i_orphan = 0;
    stale.i_nlink = 0;
    if (!Ext2SaveInode(&ctx, &vcb, &stale) || stored[12].i_dtime != 0) return 1;
    if (Ext2OrphanDel(&ctx, &vcb, &b) || super.s_last_orphan != 0) return 1;
    stale.i_dtime = 11; stale.i_orphan = 0;
    if (!Ext2SaveInode(&ctx, &vcb, &stale) || stored[12].i_dtime != 0) return 1;
    if (Ext2OrphanAdd(NULL, &vcb, &a) != STATUS_INVALID_PARAMETER) return 1;
    /* A deletion timestamp must survive ordinary saves of a stale copy. */
    stored[12].i_dtime = 123456;
    stale.i_dtime = 999999;
    if (!Ext2SaveInode(&ctx, &vcb, &stale) || stored[12].i_dtime != 123456) return 1;
    super.s_last_orphan = 12; stored[12].i_dtime = 12;
    if (Ext2OrphanDel(&ctx, &vcb, &b) != STATUS_FILE_CORRUPT_ERROR || handle.h_err != -EIO)
        return 1;
    return 0;
}

int main(int argc, char **argv)
{
    int a = run_sequence(0), b = run_sequence(1);
    if (a < 0 || b < 0) return 1;
    if (argc == 2 && strcmp(argv[1], "--expect-known-bug") == 0) {
        if (a == 1 && b == 1) {
            puts("PASS: reproduced known orphan-chain bug in both sequences");
            return 0;
        }
        fputs("Known-bug reproduction changed; run the regression normally.\n", stderr);
        return 1;
    }
    if (a || b || run_faults() || run_copies()) return 1;
    puts("PASS: orphan removals, stale copies, live predecessor, missing handle and splice faults");
    return 0;
}
