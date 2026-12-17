/* Host harness for the actual Ext2SaveBuffer body extracted by run_host_tests.ps1. */
#include <stdio.h>
#include <string.h>

#define IN
#define TRUE 1
#define FALSE 0
#define BLOCK_BITS 2
#define BLOCK_SIZE (1u << BLOCK_BITS)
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

static struct buffer_head buffers[2];
static int dirty_calls;
static int fail_at;
static int fail_get;
static int fail_read;

static struct buffer_head *sb_getblk(super_block *sb, sector_t block)
{
    (void)sb;
    return !fail_get && block < 2 ? &buffers[(unsigned int)block] : NULL;
}
static struct buffer_head *sb_getblk_zero(super_block *sb, sector_t block)
{
    return sb_getblk(sb, block);
}
static int buffer_uptodate(struct buffer_head *bh) { (void)bh; return !fail_read; }
static int bh_submit_read(struct buffer_head *bh) { (void)bh; return fail_read ? -1 : 0; }
static void fini_bh(struct buffer_head **bh) { *bh = NULL; }
static NTSTATUS Ext2DirtyMetadata(PEXT2_IRP_CONTEXT ctx, PEXT2_VCB vcb,
                                  struct buffer_head *bh)
{
    (void)ctx; (void)vcb; (void)bh;
    ++dirty_calls;
    return dirty_calls == fail_at ? -1 : STATUS_SUCCESS;
}

#include "save_buffer_under_test.inc"

static int run_case(int failure, int expected_calls, BOOLEAN expected, int zero)
{
    EXT2_VCB vcb = {0};
    unsigned char input[8] = { 1, 2, 3, 4, 5, 6, 7, 8 };
    BOOLEAN result;
    memset(buffers, 0xa5, sizeof(buffers));
    dirty_calls = 0;
    fail_at = failure;
    result = zero ? Ext2ZeroBuffer(NULL, &vcb, 0, sizeof(input)) :
                    Ext2SaveBuffer(NULL, &vcb, 0, sizeof(input), input);
    if (result != expected || dirty_calls != expected_calls) {
        fprintf(stderr, "FAIL: zero=%d fail_at=%d result=%u calls=%d\n",
                zero, failure, (unsigned int)result, dirty_calls);
        return 1;
    }
    if (result && zero) {
        unsigned int i;
        for (i = 0; i < sizeof(buffers); i++) {
            if (((unsigned char *)buffers)[i] != 0)
                return 1;
        }
    }
    return 0;
}

int main(void)
{
    EXT2_VCB vcb = {0};
    unsigned char output[8];
    int zero;
    for (zero = 0; zero < 2; zero++) {
        if (run_case(1, 1, FALSE, zero) || run_case(2, 2, FALSE, zero) ||
            run_case(0, 2, TRUE, zero))
            return 1;
    }
    fail_get = 1;
    if (Ext2LoadBuffer(NULL, &vcb, 0, sizeof(output), output))
        return 1;
    fail_get = 0;
    fail_read = 1;
    if (Ext2LoadBuffer(NULL, &vcb, 0, sizeof(output), output))
        return 1;
    fail_read = 0;
    if (!Ext2LoadBuffer(NULL, &vcb, 0, sizeof(output), output))
        return 1;
    puts("PASS: buffer save/zero metadata failures and load I/O failures");
    return 0;
}
