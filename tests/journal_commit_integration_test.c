/* Host simulation: execute the real commit writer and recovery tag counter.
 * Fake storage/checksums are intentional; this is not a durability test. */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <errno.h>

typedef uint8_t __u8;
typedef uint16_t __u16, __be16;
typedef uint32_t __u32, __be32;
typedef uint64_t __u64, __be64, sector_t;
typedef int BOOLEAN;
typedef struct { int unused; } EXT2_VCB, *PEXT2_VCB;
typedef struct { long long QuadPart; } LARGE_INTEGER;
typedef struct { __be32 h_magic, h_blocktype, h_sequence; } journal_header_t;
typedef struct { __be32 t_blocknr; __be16 t_checksum, t_flags; __be32 t_blocknr_high; } journal_block_tag_t;
typedef struct { __be32 t_blocknr, t_flags, t_blocknr_high, t_checksum; } journal_block_tag3_t;
typedef struct { journal_header_t r_header; __be32 r_count; } jbd2_journal_revoke_header_t;
struct jbd2_journal_block_tail { __be32 t_checksum; };
struct commit_header {
    __be32 h_magic, h_blocktype, h_sequence;
    unsigned char h_chksum_type, h_chksum_size, h_padding[2];
    __be32 h_chksum[8];
    __be64 h_commit_sec;
    __be32 h_commit_nsec;
};
typedef struct { unsigned char s_uuid[16]; } journal_superblock_t;
typedef struct {
    int j_blocksize, csum, csum3, bit64, j_checkpoint_mutex, j_state_lock;
    int j_active_handles, j_flags;
    unsigned long j_head, j_first, j_last, j_free, j_tail, j_tail_sequence;
    __u32 j_transaction_sequence, j_csum_seed;
    journal_superblock_t *j_superblock;
} journal_t;
struct buffer_head {
    char *b_data;
    sector_t b_blocknr;
    long long b_generation, b_committed_generation, b_mutation_generation, b_revoke_generation;
    struct buffer_head *b_journal_home;
};
struct block_device { PEXT2_VCB bd_priv; };
struct super_block { int s_blocksize; struct block_device *s_bdev; };
#define MAX_HANDLE_BUFFERS 32
#define MAX_HANDLE_REVOKES 256
#define MAX_DESC_BLOCKS 16
struct ext4_handle {
    journal_t *journal;
    struct super_block *sb;
    int nbuffers, nrevoked;
    struct buffer_head *buffers[MAX_HANDLE_BUFFERS];
    sector_t revoked[MAX_HANDLE_REVOKES];
    long long revoke_generation[MAX_HANDLE_REVOKES];
    struct buffer_head *revoke_home[MAX_HANDLE_REVOKES];
};

#define TRUE 1
#define FALSE 0
#define JBD2_MAGIC_NUMBER 0xc03b3998u
#define JBD2_DESCRIPTOR_BLOCK 1
#define JBD2_COMMIT_BLOCK 2
#define JBD2_REVOKE_BLOCK 5
#define JBD2_FLAG_ESCAPE 1
#define JBD2_FLAG_SAME_UUID 2
#define JBD2_FLAG_LAST_TAG 8
#define JBD2_CRC32C_CHKSUM 4
#define JBD2_CRC32_CHKSUM_SIZE 4
#define JBD2_FLUSHED 1
#define GFP_NOFS 0
#define WRITE 1
#define NT_SUCCESS(x) ((x) == 0)
#define RtlZeroMemory(p,n) memset((p), 0, (n))
#define jbd2_has_feature_csum3(j) ((j)->csum3)
#define jbd2_has_feature_csum2(j) ((j)->csum && !(j)->csum3)
#define jbd2_has_feature_64bit(j) ((j)->bit64)
#define jbd2_journal_has_csum_v2or3(j) ((j)->csum)
#define is_journal_aborted(j) 0
#define mutex_lock(x) ((void)(x))
#define mutex_unlock(x) ((void)(x))
#define write_lock(x) ((void)(x))
#define write_unlock(x) ((void)(x))
#define set_buffer_dirty(x) ((void)(x))
#define clear_buffer_dirty(x) ((void)(x))
#define mark_buffer_dirty(x) ((void)(x))
#define set_buffer_uptodate(x) ((void)(x))
#define try_lock_buffer(x) ((void)(x), 1)
#define unlock_buffer(x) ((void)(x))
#define EFSCORRUPTED 117
#define get_bh(x) ((void)(x))
#define put_bh(x) ((void)(x))
#define brelse(x) ((void)(x))
#define kmalloc(n, f) malloc(n)
#define kfree(p) free(p)

static __be16 cpu_to_be16(uint16_t x) { return (uint16_t)((x << 8) | (x >> 8)); }
static __be32 cpu_to_be32(uint32_t x) {
    return ((x & 255u) << 24) | ((x & 65280u) << 8) |
           ((x >> 8) & 65280u) | (x >> 24);
}
static __be64 cpu_to_be64(uint64_t x) {
    return ((uint64_t)cpu_to_be32((uint32_t)x) << 32) | cpu_to_be32((uint32_t)(x >> 32));
}
#define be16_to_cpu(x) cpu_to_be16(x)
#define be32_to_cpu(x) cpu_to_be32(x)
static __u32 jbd2_chksum(journal_t *j, __u32 seed, const void *buf, size_t len) {
    const unsigned char *p = buf; (void)j;
    while (len--) seed = seed * 33u + *p++;
    return seed;
}
static long long InterlockedCompareExchange64(long long *p, long long a, long long b) {
    long long old = *p; if (old == b) *p = a; return old;
}
static void InterlockedExchange64(long long *p, long long v) { *p = v; }
static void KeQuerySystemTimePrecise(LARGE_INTEGER *t) { t->QuadPart = 116444736000000000LL; }
static int Ext2DiskFlushBuffers(PEXT2_VCB v) { (void)v; return 0; }
static int tail_calls, submitted_count, publish_before_submit, fail_first_tail;
static int ordering_case, home_writes;
static int jbd2_journal_update_sb_log_tail(journal_t *j, unsigned long a, unsigned long b, int c) {
    (void)j; (void)c;
    tail_calls++;
    if (tail_calls == 1) {
        publish_before_submit = submitted_count == 0 && a == 42 && b == 1;
        if (fail_first_tail) return -EIO;
    }
    return 0;
}
static void jbd2_journal_abort(journal_t *j, int e) { (void)j; (void)e; }
static int jbd2_journal_bmap(journal_t *j, unsigned long b, unsigned long long *p) {
    (void)j; *p = b; return 0;
}

#define BS 128
#define DISK_BLOCKS 1024
static char cache_data[DISK_BLOCKS][BS], disk[DISK_BLOCKS][BS];
static char checkpoint_data[DISK_BLOCKS][BS];
static struct buffer_head cache[DISK_BLOCKS];
static struct buffer_head *sb_getblk_zero(struct super_block *s, sector_t b) {
    (void)s; if (b >= DISK_BLOCKS) return NULL; return &cache[b];
}
static int submit_bh(int op, struct buffer_head *b) {
    (void)op; submitted_count++; memcpy(disk[b->b_blocknr], b->b_data, BS); return 0;
}
static int journal_wait_for_writes(struct buffer_head **b, int n) { (void)b; (void)n; return 0; }
static int sync_dirty_buffer(struct buffer_head *b) {
    home_writes++;
    if (b->b_blocknr < DISK_BLOCKS)
        memcpy(checkpoint_data[b->b_blocknr], b->b_data, BS);
    return 0;
}

#include "journal_commit_under_test.inc"

static int fail(const char *msg, int mode, int bit64, int n) {
    fprintf(stderr, "FAIL: %s (csum=%d 64bit=%d buffers=%d)\n", msg, mode, bit64, n);
    return 1;
}

static int run_case(int mode, int bit64, int n, int revokes, int inject_tail_failure) {
    journal_superblock_t js;
    journal_t j;
    EXT2_VCB vcb;
    struct block_device bd;
    struct super_block sb;
    struct ext4_handle h;
    struct buffer_head home[MAX_HANDLE_REVOKES], image[MAX_HANDLE_BUFFERS];
    char home_data[MAX_HANDLE_BUFFERS][BS];
    int k, pos, seen = 0, desc = 0;
    memset(&j, 0, sizeof(j)); memset(&h, 0, sizeof(h));
    tail_calls = submitted_count = publish_before_submit = 0;
    home_writes = 0;
    fail_first_tail = inject_tail_failure;
    memset(disk, 0xcc, sizeof(disk)); memset(cache_data, 0xa5, sizeof(cache_data));
    memset(cache, 0, sizeof(cache)); memset(home, 0, sizeof(home)); memset(image, 0, sizeof(image));
    for (k = 0; k < DISK_BLOCKS; k++) { cache[k].b_data = cache_data[k]; cache[k].b_blocknr = k; }
    for (k = 0; k < 16; k++) js.s_uuid[k] = (unsigned char)(0x40 + k);
    j.j_blocksize = BS; j.csum = mode != 0; j.csum3 = mode == 3; j.bit64 = bit64;
    j.j_first = 1; j.j_last = 1000; j.j_head = j.j_tail = 1; j.j_free = 999;
    j.j_transaction_sequence = 42; j.j_csum_seed = 19; j.j_superblock = &js;
    bd.bd_priv = &vcb; sb.s_bdev = &bd; sb.s_blocksize = BS;
    h.sb = &sb; h.journal = &j; h.nbuffers = n; h.nrevoked = revokes;
    for (k = 0; k < n; k++) {
        memset(home_data[k], k + 1, BS);
        if (k == 0) {
            __be32 magic = cpu_to_be32(JBD2_MAGIC_NUMBER);
            memcpy(home_data[k], &magic, sizeof(magic));
        }
        image[k].b_data = home_data[k];
        image[k].b_blocknr = (bit64 ? UINT64_C(0x100000000) : 0) + (sector_t)(200 + k);
        image[k].b_generation = 1; image[k].b_journal_home = &home[k]; h.buffers[k] = &image[k];
    }
    for (k = 0; k < revokes; k++) {
        h.revoked[k] = (sector_t)(500 + k);
        h.revoke_home[k] = &home[k];
        h.revoke_generation[k] = home[k].b_mutation_generation = 2;
    }
    if (ordering_case) {
        h.revoked[0] = image[0].b_blocknr;
        home[0].b_revoke_generation = 2;
        if (ordering_case == 2)
            image[0].b_generation = home[0].b_mutation_generation = 3;
    }
    k = journal_commit_sync(&h);
    if (ordering_case == 1 && (h.nbuffers != 0 || h.nrevoked != 1 || home_writes != 0))
        return fail("later revoke did not discard snapshot/checkpoint", mode, bit64, n);
    if (ordering_case == 2 && (h.nbuffers != 1 || h.nrevoked != 0 || home_writes != 1))
        return fail("later dirty metadata did not cancel stale revoke", mode, bit64, n);
    n = h.nbuffers; revokes = h.nrevoked;
    if (inject_tail_failure) {
        if (k != -EIO || !publish_before_submit || submitted_count != 0)
            return fail("superblock failure submitted journal I/O", mode, bit64, n);
        return 0;
    }
    if (k) return fail("commit returned error", mode, bit64, n);
    if (!publish_before_submit || tail_calls != 2)
        return fail("journal start not published before I/O", mode, bit64, n);
    pos = 1;
    while (seen < n) {
        struct buffer_head bh; char *p; int count, i;
        journal_header_t *hdr = (journal_header_t *)disk[pos];
        if (be32_to_cpu(hdr->h_magic) != JBD2_MAGIC_NUMBER ||
            be32_to_cpu(hdr->h_blocktype) != JBD2_DESCRIPTOR_BLOCK)
            return fail("expected descriptor", mode, bit64, n);
        bh.b_data = disk[pos]; count = count_tags(&j, &bh);
        if (count < 1 || count > n - seen) return fail("recovery tag count", mode, bit64, n);
        p = disk[pos] + sizeof(journal_header_t);
        for (i = 0; i < count; i++) {
            unsigned flags, block, high = 0;
            if (j.csum3) {
                journal_block_tag3_t *t = (journal_block_tag3_t *)p;
                flags = be32_to_cpu(t->t_flags); block = be32_to_cpu(t->t_blocknr);
                high = be32_to_cpu(t->t_blocknr_high);
            } else {
                journal_block_tag_t *t = (journal_block_tag_t *)p;
                flags = cpu_to_be16(t->t_flags); block = be32_to_cpu(t->t_blocknr);
                if (bit64) high = be32_to_cpu(t->t_blocknr_high);
            }
            if (block != (unsigned)(200 + seen + i) ||
                high != (unsigned)bit64 ||
                !!(flags & JBD2_FLAG_ESCAPE) != (seen + i == 0) ||
                !!(flags & JBD2_FLAG_SAME_UUID) != (i != 0) ||
                !!(flags & JBD2_FLAG_LAST_TAG) != (i == count - 1))
                return fail("tag block or flags", mode, bit64, n);
            p += journal_tag_bytes(&j);
            if (i == 0) {
                if (memcmp(p, js.s_uuid, 16)) return fail("UUID", mode, bit64, n);
                p += 16;
            }
            if (seen + i == 0) {
                static const char zero[4] = { 0, 0, 0, 0 };
                if (memcmp(disk[pos + 1 + i], zero, 4) ||
                    memcmp(disk[pos + 1 + i] + 4, home_data[0] + 4, BS - 4))
                    return fail("escaped journal data", mode, bit64, n);
            } else if (memcmp(disk[pos + 1 + i], home_data[seen + i], BS)) {
                return fail("journal data", mode, bit64, n);
            }
        }
        seen += count; pos += 1 + count; desc++;
    }
    if (n >= 20 && desc < 2) return fail("multi-descriptor coverage", mode, bit64, n);
    if (revokes) {
        int remaining = revokes, index = 0;
        int entry_size = bit64 ? 8 : 4;
        int per_block = (BS - (int)sizeof(jbd2_journal_revoke_header_t) -
                         (j.csum ? (int)sizeof(struct jbd2_journal_block_tail) : 0)) / entry_size;
        while (remaining) {
            jbd2_journal_revoke_header_t *r = (jbd2_journal_revoke_header_t *)disk[pos++];
            int count = remaining < per_block ? remaining : per_block;
            int i;
            char *p = (char *)r + sizeof(*r);
            if (be32_to_cpu(r->r_header.h_blocktype) != JBD2_REVOKE_BLOCK ||
                be32_to_cpu(r->r_count) != sizeof(*r) + (unsigned)count * entry_size)
                return fail("revoke block geometry", mode, bit64, n);
            for (i = 0; i < count; i++) {
                __u64 value;
                if (bit64) {
                    __be64 raw;
                    memcpy(&raw, p, sizeof(raw));
                    value = cpu_to_be64(raw);
                } else {
                    __be32 raw;
                    memcpy(&raw, p, sizeof(raw));
                    value = be32_to_cpu(raw);
                }
                if (value != (ordering_case && index == 0
                              ? (bit64 ? UINT64_C(0x100000000) : 0) + 200
                              : (sector_t)(500 + index)))
                    return fail("revoke entry ordering", mode, bit64, n);
                p += entry_size;
                index++;
            }
            remaining -= count;
        }
    }
    if (be32_to_cpu(((journal_header_t *)disk[pos])->h_blocktype) != JBD2_COMMIT_BLOCK)
        return fail("commit position", mode, bit64, n);
    if (((struct commit_header *)disk[pos])->h_chksum_type != 0 ||
        ((struct commit_header *)disk[pos])->h_chksum_size != 0)
        return fail("Linux commit checksum fields", mode, bit64, n);
    return 0;
}

static int run_cross_cohort_case(void)
{
    journal_superblock_t js = {0};
    journal_t j = {0};
    EXT2_VCB vcb;
    struct block_device bd = {&vcb};
    struct super_block sb = {BS, &bd};
    struct ext4_handle a = {0}, b = {0};
    struct buffer_head home_x = {0}, home_parent = {0};
    struct buffer_head x = {0}, parent = {0};
    char x_data[BS], parent_data[BS] = {0};
    int i, pos;
    memset(x_data, 0x5a, sizeof(x_data));
    parent_data[0] = 100; /* A's parent references initialized metadata X. */
    memset(disk, 0xcc, sizeof(disk));
    memset(checkpoint_data, 0xcc, sizeof(checkpoint_data));
    memset(cache, 0, sizeof(cache));
    for (i = 0; i < DISK_BLOCKS; i++) {
        cache[i].b_data = cache_data[i]; cache[i].b_blocknr = i;
    }
    j.j_blocksize = BS; j.j_superblock = &js;
    j.j_first = j.j_head = j.j_tail = 1; j.j_last = 120;
    j.j_free = 119; j.j_transaction_sequence = 42;
    a.journal = b.journal = &j; a.sb = b.sb = &sb;
    x.b_data = x_data; x.b_blocknr = 100;
    x.b_generation = 1; x.b_journal_home = &home_x;
    parent.b_data = parent_data; parent.b_blocknr = 101;
    parent.b_generation = 1; parent.b_journal_home = &home_parent;
    a.nbuffers = 2; a.buffers[0] = &x; a.buffers[1] = &parent;
    /* B is a distinct later queued transaction, not merged into A. */
    b.nrevoked = 1; b.revoked[0] = 100;
    b.revoke_home[0] = &home_x; b.revoke_generation[0] = 2;
    home_x.b_mutation_generation = home_x.b_revoke_generation = 2;
    tail_calls = submitted_count = home_writes = fail_first_tail = 0;
    if (journal_commit_sync(&a) || a.nbuffers != 2 || home_writes != 2 ||
        memcmp(disk[2], x_data, BS) || memcmp(disk[3], parent_data, BS) ||
        memcmp(checkpoint_data[100], x_data, BS) || checkpoint_data[101][0] != 100 ||
        home_x.b_committed_generation != 1)
        return fail("later FIFO revoke suppressed earlier X log/home", 0, 0, 2);
    /* Crash here has A's parent AND initialized X. Only now commit B. */
    pos = (int)j.j_head;
    if (journal_commit_sync(&b) || b.nrevoked != 1 || home_writes != 2 ||
        be32_to_cpu(((journal_header_t *)disk[pos])->h_blocktype) != JBD2_REVOKE_BLOCK ||
        home_x.b_committed_generation != 2 ||
        memcmp(checkpoint_data[100], x_data, BS))
        return fail("later FIFO B revoke ordering/checkpoint", 0, 0, 0);
    return 0;
}

int main(void) {
    int mode, bit64, n;
    for (mode = 0; mode <= 3; mode += (mode == 0 ? 2 : 1))
        for (bit64 = 0; bit64 <= 1; bit64++)
            for (n = 0; n <= 24; n++)
                if (run_case(mode, bit64, n, 2, 0)) return 1;
    if (run_case(3, 1, 24, 0, 0)) return 1;
    if (run_case(3, 1, 0, MAX_HANDLE_REVOKES, 0)) return 1;
    if (run_case(3, 1, 2, 2, 1)) return 1;
    ordering_case = 1;
    if (run_case(3, 1, 1, 1, 0)) return 1;
    ordering_case = 2;
    if (run_case(3, 1, 1, 1, 0)) return 1;
    if (run_cross_cohort_case()) return 1;
    puts("PASS: production writer tags, same-cohort revoke ordering and cross-cohort X log/home before later free");
    return 0;
}
