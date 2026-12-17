/* Extracted address encoding and free helper; allocator and kernel are mocked. */
#include <stdint.h>
#include <stdio.h>

typedef uint16_t __u16;
typedef uint32_t __u32;
typedef uint64_t __u64;
typedef uint64_t ext4_fsblk_t;
typedef uint32_t ULONG;
typedef int NTSTATUS;
typedef void *PEXT2_IRP_CONTEXT;
#define MAXULONG UINT32_MAX
#define EIO 5
#define NT_SUCCESS(status) ((status) >= 0)

struct super_block { void *s_priv; unsigned int s_blocksize; };
struct inode { uint64_t i_file_acl, i_blocks; struct super_block *i_sb; };
struct raw_inode {
    uint32_t i_file_acl_lo;
    struct { struct { uint16_t l_i_file_acl_high; } linux2; } osd2;
};
static int calls, free_status;
static ULONG freed_block;
static NTSTATUS Ext2FreeBlock(PEXT2_IRP_CONTEXT ctx, void *fs, ULONG block, int count)
{ (void)ctx; (void)fs; (void)count; ++calls; freed_block = block; return free_status; }
static int Ext2LinuxError(NTSTATUS status) { return status; }
#include "xattr_block_address_under_test.inc"

int main(void)
{
    struct super_block sb = {NULL, 4096};
    struct inode inode = {UINT64_C(0x000100000123), 8, &sb};
    struct raw_inode raw = {0, {{0xffff}}};
    encode(&raw, &inode);
    if (raw.i_file_acl_lo != 0x123 || raw.osd2.linux2.l_i_file_acl_high != 1)
        return 1;
    inode.i_file_acl = 0;
    encode(&raw, &inode);
    if (raw.i_file_acl_lo || raw.osd2.linux2.l_i_file_acl_high)
        return 1;
    if (ext4_free_blocks(NULL, &inode, UINT64_C(0x100000001), 1, 0) != -EIO || calls || inode.i_blocks != 8)
        return 1;
    if (ext4_free_blocks(NULL, &inode, MAXULONG, 2, 0) != -EIO || calls || inode.i_blocks != 8)
        return 1;
    free_status = -7;
    if (ext4_free_blocks(NULL, &inode, 123, 1, 0) != -7 || calls != 1 || inode.i_blocks != 8)
        return 1;
    free_status = 0;
    if (ext4_free_blocks(NULL, &inode, 123, 1, 0) || calls != 2 || freed_block != 123 || inode.i_blocks)
        return 1;
    puts("PASS: xattr block address replacement and bounded free");
    return 0;
}
