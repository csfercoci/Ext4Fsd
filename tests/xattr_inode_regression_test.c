/* Host simulation of the extracted Ext2SaveInodeXattr function. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define IN
#define TRUE 1
#define FALSE 0
#define NonPagedPool 0
#define EXT2_INODE_MAGIC 0
#define EXT2_GOOD_OLD_INODE_SIZE 128
#define VCB_FLOPPY_DISK 1
#define DL_INF 0
#define DL_ERR 0
#define DEBUG(level, args) ((void)0)
#define le16_to_cpu(x) (x)
#define le32_to_cpu(x) (x)
#define IsFlagOn(value, flag) ((value) & (flag))
#define RtlCopyMemory memcpy

typedef int BOOLEAN;
typedef uint32_t ULONG;
typedef int64_t LONGLONG;
typedef struct { int h_err; } handle_t;
typedef struct { void *Handle; } IRP_CONTEXT, *PEXT2_IRP_CONTEXT;
typedef struct { unsigned char bytes[256]; } EXT2_INODE, *PEXT2_INODE;
struct ext4_inode {
    unsigned char before_generation[100];
    uint32_t i_generation;
    unsigned char before_extra[24];
    uint16_t i_extra_isize;
    unsigned char rest[126];
};
struct ext4_inode_info { int unused; };
struct inode { ULONG i_ino, i_mode, i_size, i_extra_isize, i_generation; };
typedef struct { int s_gd_lock; } SBI;
typedef struct { ULONG InodeSize, Flags; SBI sbi; } VCB, *PEXT2_VCB;

static unsigned char disk_image[256];
static int locked, saved, fail_load, fail_save, invalidations;
static uint32_t checksum_seed;
static int Ext2GetInodeLba(PEXT2_VCB v, ULONG ino, LONGLONG *offset)
{ (void)v; (void)ino; *offset = 0; return TRUE; }
static void *Ext2AllocatePool(int type, size_t size, int tag)
{ (void)type; (void)tag; return malloc(size); }
static void Ext2FreePool(void *p, int tag) { (void)tag; free(p); }
static void ExAcquireResourceExclusiveLite(int *lock, int wait)
{ (void)lock; (void)wait; locked = 1; }
static void ExReleaseResourceLite(int *lock) { (void)lock; locked = 0; }
static int Ext2LoadBuffer(void *ctx, PEXT2_VCB v, LONGLONG off, ULONG size, void *p)
{ (void)ctx; (void)v; (void)off; if (!locked || fail_load) return FALSE; memcpy(p, disk_image, size); return TRUE; }
static void ext4_inode_csum_set(struct inode *inode, struct ext4_inode *raw,
                                struct ext4_inode_info *unused)
{
    unsigned char *p = (unsigned char *)raw;
    uint32_t hash = inode->i_generation;
    int i;
    (void)unused;
    checksum_seed = hash;
    p[4] = p[5] = 0;
    for (i = 0; i < 256; ++i) hash = hash * 33u + p[i];
    p[4] = (unsigned char)hash;
    p[5] = (unsigned char)(hash >> 8);
}
static void Ext2InvalidateInodeCache(PEXT2_VCB v, ULONG ino)
{ (void)v; (void)ino; ++invalidations; }
static int Ext2SaveBuffer(PEXT2_IRP_CONTEXT ctx, PEXT2_VCB v, LONGLONG off,
                          ULONG size, void *p)
{ (void)ctx; (void)v; (void)off; if (!locked || fail_save) return FALSE; memcpy(disk_image, p, size); ++saved; return TRUE; }
static void Ext2StartFloppyFlushDpc(PEXT2_VCB v, void *a, void *b)
{ (void)v; (void)a; (void)b; }
#define EIO 5
#include "xattr_inode_under_test.inc"

int main(void)
{
    VCB v = {256, 0, {0}};
    struct inode inode = {7, 0, 0, 32, 111};
    EXT2_INODE snapshot;
    unsigned char expected[256], check[256];
    handle_t handle = {0};
    IRP_CONTEXT ctx = {&handle};
    struct ext4_inode *raw = (struct ext4_inode *)disk_image;
    struct ext4_inode_info unused = {0};
    struct inode checksum_inode = inode;

    memset(disk_image, 0x53, sizeof(disk_image));
    raw->i_extra_isize = 32;
    raw->i_generation = 987;
    memset(&snapshot, 0xa7, sizeof(snapshot));
    memcpy(expected, disk_image, sizeof(expected));
    memcpy(expected + 160, snapshot.bytes + 160, 96);
    checksum_inode.i_generation = 987;
    ext4_inode_csum_set(&checksum_inode, (struct ext4_inode *)expected, &unused);
    checksum_seed = 0;
    if (!Ext2SaveInodeXattr(&ctx, &v, &inode, &snapshot) || locked ||
        saved != 1 || invalidations != 2 || checksum_seed != 987 ||
        memcmp(disk_image, expected, sizeof(expected))) {
        fputs("FAIL: latest full inode image or checksum seed lost\n", stderr);
        return 1;
    }
    memcpy(check, disk_image, sizeof(check));
    raw->i_extra_isize = 24;
    memcpy(check, disk_image, sizeof(check));
    if (Ext2SaveInodeXattr(&ctx, &v, &inode, &snapshot) ||
        memcmp(disk_image, check, sizeof(check)) || handle.h_err != -EIO || locked) {
        fputs("FAIL: incompatible extra-isize did not fail safely\n", stderr);
        return 1;
    }
    handle.h_err = 0;
    raw->i_extra_isize = 32;
    memcpy(check, disk_image, sizeof(check));
    fail_load = 1;
    if (Ext2SaveInodeXattr(&ctx, &v, &inode, &snapshot) ||
        memcmp(disk_image, check, sizeof(check)) || handle.h_err != -EIO || locked) {
        fputs("FAIL: read failure not propagated\n", stderr);
        return 1;
    }
    puts("PASS: latest inode fields, inline EA checksum image, and failure paths");
    return 0;
}
