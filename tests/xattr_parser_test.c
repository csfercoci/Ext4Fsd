/* Host test of the extracted on-disk entry validator, not a kernel test. */
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#define __u8 uint8_t
#define __u32 uint32_t
#define __le16 uint16_t
#define __le32 uint32_t
#define le16_to_cpu(x) (x)
#define le32_to_cpu(x) (x)
#define EIO 5
#define EXT4_XATTR_ROUND 3
struct ext4_xattr_entry {
    __u8 e_name_len, e_name_index;
    __le16 e_value_offs;
    __le32 e_value_block, e_value_size, e_hash;
};
#define EXT4_XATTR_LEN(n) (((n) + 3 + sizeof(struct ext4_xattr_entry)) & ~3)
#define EXT4_XATTR_SIZE(n) (((n) + 3) & ~3)
#define EXT4_XATTR_IS_LAST_ENTRY(e) (*(__le32 *)(e) == 0)
#include "xattr_parser_under_test.inc"

static int validate(unsigned char *buf, size_t size, size_t first, int expected)
{
    int result = ext4_xattr_validate_entries(buf, size, first);
    if ((result == 0) != expected) {
        fprintf(stderr, "unexpected parser result %d\n", result);
        return 0;
    }
    return 1;
}

int main(void)
{
    union { uint32_t align; unsigned char bytes[128]; } image;
    unsigned char *b = image.bytes;
    struct ext4_xattr_entry *a = (struct ext4_xattr_entry *)(b + 32);
    struct ext4_xattr_entry *c = (struct ext4_xattr_entry *)(b + 52);
    memset(b, 0, 128);
    a->e_name_len = 1; a->e_name_index = 1;
    a->e_value_offs = 120; a->e_value_size = 8;
    if (!validate(b, 128, 32, 1)) return 1;
    if (!validate(b, 48, 32, 0)) return 1;
    a->e_value_block = 7;
    if (!validate(b, 128, 32, 0)) return 1;
    a->e_value_block = 0; a->e_value_offs = 40;
    if (!validate(b, 128, 32, 0)) return 1;
    a->e_value_offs = 126;
    if (!validate(b, 128, 32, 0)) return 1;
    a->e_value_offs = 120; a->e_value_size = UINT32_MAX;
    if (!validate(b, 128, 32, 0)) return 1;
    a->e_value_size = 8;
    c->e_name_len = 1; c->e_name_index = 1;
    c->e_value_offs = 116; c->e_value_size = 8;
    if (!validate(b, 128, 32, 1)) return 1;
    c->e_value_offs = 120;
    if (!validate(b, 128, 32, 1)) return 1;
    c->e_value_offs = 112;
    if (!validate(b, 128, 32, 1)) return 1;
    puts("PASS: bounded xattr entry validation");
    return 0;
}
