/* Production xattr block checksum code, with a host CRC32C implementation.
 * Buffer locks and kernel I/O are mocked; no concurrency is exercised. */
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

typedef uint8_t __u8;
typedef uint32_t __u32;
typedef uint32_t __le32;
typedef uint64_t __le64;
typedef uint64_t sector_t;
struct ext4_xattr_header {
    uint32_t magic, refs, blocks, hash, h_checksum, reserved[3];
};
struct ext4_sb_info { uint32_t s_csum_seed; };
struct super_block { struct ext4_sb_info info; int csum; size_t blocksize; };
struct inode { struct super_block *i_sb; };
struct buffer_head { void *b_data; sector_t b_blocknr; };
#define cpu_to_le32(x) (x)
#define cpu_to_le64(x) (x)
#define EXT4_SB(sb) (&(sb)->info)
#define EXT4_BLOCK_SIZE(sb) ((sb)->blocksize)
#define EXT4_XATTR_BHDR(bh) ((struct ext4_xattr_header *)(bh)->b_data)
#define ext4_has_feature_metadata_csum(sb) ((sb)->csum)
#define lock_buffer(bh) ((void)(bh))
#define unlock_buffer(bh) ((void)(bh))
#define buffer_lock_owned(bh) (0)
#define try_lock_buffer(bh) (1)

static uint32_t crc32c_bitwise(uint32_t crc, const unsigned char *p, size_t n)
{
    while (n--) {
        int i;
        crc ^= *p++;
        for (i = 0; i < 8; ++i)
            crc = (crc >> 1) ^ (0x82f63b78u & (0u - (crc & 1u)));
    }
    return crc;
}
static uint32_t ext4_chksum(struct ext4_sb_info *sbi, uint32_t crc,
                             const unsigned char *p, size_t n)
{ (void)sbi; return crc32c_bitwise(crc, p, n); }
#include "xattr_checksum_under_test.inc"

int main(void)
{
    union { uint32_t align; unsigned char bytes[1024]; } image;
    unsigned char input[8 + 1024];
    struct super_block sb = {{0x81a2b3c4u}, 1, 1024};
    struct inode inode = {&sb};
    struct buffer_head bh = {image.bytes, 0x1122334455667788ULL};
    struct ext4_xattr_header *h = (struct ext4_xattr_header *)image.bytes;
    uint32_t first, expected;
    size_t i;

    if (crc32c_bitwise(0xffffffffu, (const unsigned char *)"123456789", 9) != 0x1cf96d7cu)
        return 1;
    for (i = 0; i < sizeof(image.bytes); ++i)
        image.bytes[i] = (unsigned char)(i * 37u + 11u);
    h->magic = 0xea020000u; h->refs = 2; h->blocks = 1;
    h->h_checksum = 0xdeadbeefu;
    for (i = 0; i < 8; ++i)
        input[i] = (unsigned char)(bh.b_blocknr >> (8 * i));
    memcpy(input + 8, image.bytes, sizeof(image.bytes));
    memset(input + 8 + offsetof(struct ext4_xattr_header, h_checksum), 0, 4);
    expected = crc32c_bitwise(sb.info.s_csum_seed, input, sizeof(input));
    ext4_xattr_block_csum_set(&inode, &bh);
    first = h->h_checksum;
    if (first != expected || !ext4_xattr_block_csum_verify(&inode, &bh))
        return 1;
    ++bh.b_blocknr;
    if (ext4_xattr_block_csum_verify(&inode, &bh)) return 1;
    ext4_xattr_block_csum_set(&inode, &bh);
    if (h->h_checksum == first || !ext4_xattr_block_csum_verify(&inode, &bh)) return 1;
    --h->refs;
    if (ext4_xattr_block_csum_verify(&inode, &bh)) return 1;
    ext4_xattr_block_csum_set(&inode, &bh);
    if (!ext4_xattr_block_csum_verify(&inode, &bh)) return 1;
    sb.csum = 0;
    h->h_checksum = 42;
    ext4_xattr_block_csum_set(&inode, &bh);
    if (h->h_checksum != 42 || !ext4_xattr_block_csum_verify(&inode, &bh)) return 1;
    puts("PASS: external xattr CRC32C, physical block, and refcount");
    return 0;
}
