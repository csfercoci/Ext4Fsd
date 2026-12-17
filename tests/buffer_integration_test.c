/* Simulated buffer-cache integration test of the extracted driver functions.
 * This is not a journal, device, filesystem, or crash-recovery emulator. */
#include <stdio.h>
#include <string.h>

#define IN
#define TRUE 1
#define FALSE 0
#define BLOCK_BITS 2
#define BLOCK_SIZE (1u << BLOCK_BITS)
#define BLOCK_COUNT 4u
#define CAPACITY (BLOCK_COUNT * BLOCK_SIZE)
#define STATUS_SUCCESS 0
#define NT_SUCCESS(s) ((s) >= 0)
#define DEBUG(level, args) ((void)0)
#define DbgBreak() ((void)0)
#define RtlCopyMemory(dst, src, n) memcpy((dst), (src), (n))
#define RtlZeroMemory(dst, n) memset((dst), 0, (n))

typedef unsigned char BOOLEAN;
typedef unsigned char *PUCHAR;
typedef unsigned long ULONG;
typedef long long LONGLONG;
typedef unsigned long long sector_t;
typedef long NTSTATUS;
typedef void *PVOID;
typedef void *PEXT2_IRP_CONTEXT;
typedef struct { int unused; } super_block;
typedef struct { super_block sb; } EXT2_VCB, *PEXT2_VCB;
struct buffer_head { unsigned char b_data[BLOCK_SIZE]; };

static struct buffer_head cache[BLOCK_COUNT];
static int get_calls, dirty_calls, fail_get_at, fail_dirty_at;

static struct buffer_head *sb_getblk(super_block *sb, sector_t block)
{
    (void)sb;
    ++get_calls;
    if (get_calls == fail_get_at || block >= BLOCK_COUNT)
        return NULL;
    return &cache[(unsigned int)block];
}
static struct buffer_head *sb_getblk_zero(super_block *sb, sector_t block)
{
    /* get_block_bh() returns an existing cache entry unchanged, even when
     * its zero argument is set. All these blocks are already cached. */
    return sb_getblk(sb, block);
}
static int buffer_uptodate(struct buffer_head *bh) { (void)bh; return 1; }
static int bh_submit_read(struct buffer_head *bh) { (void)bh; return 0; }
static void fini_bh(struct buffer_head **bh) { *bh = NULL; }
static NTSTATUS Ext2DirtyMetadata(PEXT2_IRP_CONTEXT ctx, PEXT2_VCB vcb,
                                  struct buffer_head *bh)
{
    (void)ctx; (void)vcb; (void)bh;
    ++dirty_calls;
    return dirty_calls == fail_dirty_at ? -1 : STATUS_SUCCESS;
}

#include "buffer_integration_under_test.inc"

static void reset_faults(void)
{
    get_calls = dirty_calls = fail_get_at = fail_dirty_at = 0;
}

static int check_cache(EXT2_VCB *vcb, const unsigned char *expected,
                       unsigned int off, unsigned int len, const char *phase)
{
    unsigned char actual[CAPACITY];
    memset(actual, 0, sizeof(actual));
    if (!Ext2LoadBuffer(NULL, vcb, 0, CAPACITY, actual) ||
        memcmp(actual, expected, CAPACITY) != 0) {
        fprintf(stderr, "FAIL: %s offset=%u length=%u\n", phase, off, len);
        return 1;
    }
    return 0;
}

int main(void)
{
    EXT2_VCB vcb = {0};
    unsigned char expected[CAPACITY], input[CAPACITY];
    unsigned int off, len, i;

    for (i = 0; i < CAPACITY; ++i)
        input[i] = (unsigned char)(0x80u + i);

    /* All aligned, unaligned, partial and multi-block ranges.  Every write
     * is read back, then the same range is zeroed and read back again. */
    for (off = 0; off <= CAPACITY; ++off) {
        for (len = 0; len <= CAPACITY - off; ++len) {
            for (i = 0; i < CAPACITY; ++i)
                expected[i] = (unsigned char)(i + 1u);
            memcpy(cache, expected, CAPACITY);
            reset_faults();
            if (!Ext2SaveBuffer(NULL, &vcb, off, len, input)) {
                fprintf(stderr, "FAIL: save offset=%u length=%u\n", off, len);
                return 1;
            }
            memcpy(expected + off, input, len);
            if (check_cache(&vcb, expected, off, len, "save/read"))
                return 1;
            reset_faults();
            if (!Ext2ZeroBuffer(NULL, &vcb, off, len)) {
                fprintf(stderr, "FAIL: zero offset=%u length=%u\n", off, len);
                return 1;
            }
            memset(expected + off, 0, len);
            if (check_cache(&vcb, expected, off, len, "zero/read"))
                return 1;
        }
    }

    /* Earlier blocks can already be modified on failure; only check that
     * the failure propagates and no subsequent blocks are touched. */
    memset(cache, 0x55, sizeof(cache));
    reset_faults();
    fail_dirty_at = 2;
    if (Ext2SaveBuffer(NULL, &vcb, 0, CAPACITY, input) || dirty_calls != 2 ||
        cache[2].b_data[0] != 0x55 || cache[3].b_data[0] != 0x55) {
        fputs("FAIL: multi-block dirty failure propagation\n", stderr);
        return 1;
    }
    memset(cache, 0x55, sizeof(cache));
    reset_faults();
    fail_get_at = 2;
    if (Ext2ZeroBuffer(NULL, &vcb, 0, CAPACITY) || get_calls != 2 ||
        cache[1].b_data[0] != 0x55 || cache[2].b_data[0] != 0x55) {
        fputs("FAIL: multi-block allocation failure propagation\n", stderr);
        return 1;
    }
    puts("PASS: simulated buffer write/read/zero sequences and injected failures");
    return 0;
}
