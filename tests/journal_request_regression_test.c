/* Host simulation for extracted transaction ownership wrappers. */
#include <stdint.h>
#include <stdio.h>
#include <errno.h>

#define IN
#define OUT
#define TRUE 1
#define FALSE 0
#define ASSERT(x) ((void)0)
#define UNREFERENCED_PARAMETER(x) ((void)(x))
#define DEBUG(level, args) ((void)0)
#define NT_SUCCESS(s) ((s) >= 0)
#define STATUS_SUCCESS 0
#define STATUS_CANT_WAIT (-1)
#define STATUS_UNEXPECTED_IO_ERROR (-2)
#define STATUS_INSUFFICIENT_RESOURCES (-3)
#define STATUS_DISK_FULL (-4)
#define STATUS_INVALID_PARAMETER (-5)
#define STATUS_UNSUCCESSFUL (-6)
#define IS_ERR(p) ((intptr_t)(p) < 0)
#define PTR_ERR(p) ((intptr_t)(p))
#define EXT4_SB(sb) (sb)

typedef int NTSTATUS, BOOLEAN, *PBOOLEAN;
typedef unsigned long ULONG;
typedef struct { int value; } handle_t;
typedef struct { handle_t *Handle; } IRP_CONTEXT, *PEXT2_IRP_CONTEXT;
struct super_block { void *s_journal; };
typedef struct { struct super_block sb; } VCB, *PEXT2_VCB;

static handle_t test_handle;
static int start_error, stop_error, starts, stops;
static handle_t *ext4_journal_start_sb(PEXT2_IRP_CONTEXT context,
                                       struct super_block *sb, int type, int blocks)
{
    (void)context; (void)sb; (void)type; (void)blocks;
    ++starts;
    return start_error ? (handle_t *)(intptr_t)-start_error : &test_handle;
}
static int ext4_journal_stop(PEXT2_IRP_CONTEXT context, handle_t *handle)
{
    (void)context;
    if (handle != &test_handle) return -EINVAL;
    ++stops;
    return stop_error;
}

#include "journal_request_under_test.inc"

#define CHECK(expr) do { if (!(expr)) { \
    fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #expr); return 1; \
} } while (0)

int main(void)
{
    VCB volume = {{&test_handle}};
    VCB legacy = {{NULL}};
    IRP_CONTEXT context = {NULL};
    BOOLEAN owned = TRUE;

    start_error = EAGAIN;
    CHECK(Ext2JournalNestedStart(&context, &volume, 32, &owned) == STATUS_CANT_WAIT);
    CHECK(!owned && !context.Handle && starts == 1);
    start_error = EIO;
    CHECK(Ext2JournalNestedStart(&context, &volume, 32, &owned) == STATUS_UNEXPECTED_IO_ERROR);
    CHECK(!owned && !context.Handle);
    start_error = 0;
    CHECK(Ext2JournalNestedStart(&context, &legacy, 32, &owned) == STATUS_SUCCESS);
    CHECK(!owned && !context.Handle && starts == 2);
    CHECK(Ext2JournalNestedStart(NULL, &volume, 32, &owned) == STATUS_INVALID_PARAMETER);
    CHECK(!owned);
    CHECK(Ext2JournalNestedStart(&context, &volume, 32, &owned) == STATUS_SUCCESS);
    CHECK(owned && context.Handle == &test_handle && starts == 3);
    CHECK(Ext2JournalNestedStart(&context, &volume, 32, &owned) == STATUS_SUCCESS);
    CHECK(!owned && context.Handle == &test_handle && starts == 3);
    stop_error = -ENOSPC;
    CHECK(Ext2JournalStop(&context, &volume) == STATUS_DISK_FULL);
    CHECK(!context.Handle && stops == 1);
    CHECK(Ext2JournalStop(&context, &volume) == STATUS_SUCCESS && stops == 1);
    puts("PASS: transaction admission, nesting, ownership and stop errors");
    return 0;
}
