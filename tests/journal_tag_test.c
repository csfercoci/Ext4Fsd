/* Test the actual recovery tag counter against Linux-format descriptors. */
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <stdlib.h>

typedef uint16_t __be16;
typedef uint16_t __u16;
typedef uint32_t __be32;
typedef uint32_t __u32;
typedef struct { __be32 magic, type, sequence; } journal_header_t;
typedef struct { __be32 block; __be16 checksum, t_flags; __be32 high; } journal_block_tag_t;
typedef struct { __be32 block, t_flags, high, checksum; } journal_block_tag3_t;
struct jbd2_journal_block_tail { __be32 checksum; };
typedef struct { int j_blocksize, csum3, bit64; } journal_t;
struct buffer_head { char *b_data; };
#define JBD2_FLAG_SAME_UUID 2u
#define JBD2_FLAG_LAST_TAG 8u
static __be16 cpu_to_be16(uint16_t x) { return (uint16_t)((x << 8) | (x >> 8)); }
static __be32 cpu_to_be32(uint32_t x)
{
    return ((x & 0x000000ffu) << 24) | ((x & 0x0000ff00u) << 8) |
           ((x & 0x00ff0000u) >> 8) | ((x & 0xff000000u) >> 24);
}
#define EFSCORRUPTED 117
#define be16_to_cpu(x) cpu_to_be16(x)
#define be32_to_cpu(x) cpu_to_be32(x)
static int jbd2_has_feature_csum3(journal_t *j) { return j->csum3; }
static int jbd2_has_feature_csum2(journal_t *j) { return !j->csum3; }
static int jbd2_has_feature_64bit(journal_t *j) { return j->bit64; }
static int jbd2_journal_has_csum_v2or3(journal_t *j) { (void)j; return 1; }

#include "journal_tag_under_test.inc"

int main(void)
{
    char data[128];
    struct buffer_head bh = { data };
    journal_t journal = { sizeof(data), 0, 0 };
    int v3, bit64;
    for (v3 = 0; v3 <= 1; ++v3) {
      for (bit64 = 0; bit64 <= 1; ++bit64) {
        int size, n;
        journal.csum3 = v3;
        journal.bit64 = bit64;
        size = (int)journal_tag_bytes(&journal);
        if (size != (v3 ? 16 : (bit64 ? 14 : 10))) {
            fprintf(stderr, "FAIL: Linux tag size csum%d 64bit=%d was %d\n", v3 ? 3 : 2, bit64, size);
            return 1;
        }
        /* Linux appends the journal UUID after the first tag, including for
         * csum3. Other tags set SAME_UUID; LAST_TAG terminates the block. */
        memset(data, 0x55, sizeof(data));
        if (v3) {
            journal_block_tag3_t *a = (journal_block_tag3_t *)(data + sizeof(journal_header_t));
            journal_block_tag3_t *b = (journal_block_tag3_t *)((char *)a + size + 16);
            memset(a, 0, size);
            memset(b, 0, size);
            b->t_flags = cpu_to_be32(JBD2_FLAG_SAME_UUID | JBD2_FLAG_LAST_TAG);
        } else {
            journal_block_tag_t *a = (journal_block_tag_t *)(data + sizeof(journal_header_t));
            journal_block_tag_t *b = (journal_block_tag_t *)((char *)a + size + 16);
            memset(a, 0, size);
            memset(b, 0, size);
            b->t_flags = cpu_to_be16(JBD2_FLAG_SAME_UUID | JBD2_FLAG_LAST_TAG);
        }
        n = count_tags(&journal, &bh);
        if (n != 2) {
            fprintf(stderr, "FAIL: Linux csum%d descriptor contains 2 tags, counted %d\n", v3 ? 3 : 2, n);
            return 1;
        }
      }
    }
    puts("PASS: Linux csum2/csum3 descriptors with UUID and two tags");
    return 0;
}
