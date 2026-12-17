/* Host test of the extracted abort-status probes after journal detach. */
#include <stdio.h>

#define IN
#define TRUE 1
#define FALSE 0
#define STATUS_SUCCESS 0
#define STATUS_DELETE_PENDING (-1)
#define STATUS_UNEXPECTED_IO_ERROR (-2)
#define EIO 5
#define NT_SUCCESS(s) ((s) >= 0)

typedef int NTSTATUS, BOOLEAN;
typedef long LONG;
typedef struct { int dummy; } EX_RUNDOWN_REF, *PEX_RUNDOWN_REF;

struct journal { int j_state_lock, j_errno, aborted; };
typedef struct journal journal_t;
struct super_block { struct { struct journal *s_journal; } sbi; };
typedef struct {
    struct super_block sb;
    volatile LONG JournalCommitError;
    volatile LONG JournalFatalError;
    EX_RUNDOWN_REF JournalRundown;
} VCB, *PEXT2_VCB;

static LONG InterlockedCompareExchange(volatile LONG *dst, LONG exch, LONG comp)
{
    LONG prev = *dst;
    if (prev == comp)
        *dst = exch;
    return prev;
}

static int acquire_ok = 1;
static BOOLEAN ExAcquireRundownProtection(PEX_RUNDOWN_REF r) { (void)r; return (BOOLEAN)acquire_ok; }
static void ExReleaseRundownProtection(PEX_RUNDOWN_REF r) { (void)r; }
static int is_journal_aborted(struct journal *j) { return j->aborted; }
static void read_lock(void *l) { (void)l; }
static void read_unlock(void *l) { (void)l; }
static NTSTATUS Ext2WinntError(int e) { return e == -EIO ? STATUS_UNEXPECTED_IO_ERROR : STATUS_SUCCESS; }
#define EXT4_SB(sb) (&(sb)->sbi)

#include "abort_status_under_test.inc"

#define CHECK(e) do { if (!(e)) { \
    fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #e); return 1; } } while (0)

int main(void)
{
    struct journal live = {0};
    VCB vcb = {0};
    struct journal *journal_ptr = &live;

    acquire_ok = 0;
    CHECK(Ext2JournalAbortStatus(&vcb) == STATUS_DELETE_PENDING);
    CHECK(Ext2JournalAborted(&vcb) == TRUE);
    acquire_ok = 1;

    /* No journal, no recorded error: clean detached volume. */
    CHECK(Ext2JournalAbortStatus(&vcb) == STATUS_SUCCESS);
    CHECK(Ext2JournalAborted(&vcb) == FALSE);

    /* No journal but a teardown/commit error recorded: must surface. */
    vcb.JournalCommitError = -EIO;
    CHECK(!NT_SUCCESS(Ext2JournalAbortStatus(&vcb)));
    CHECK(Ext2JournalAborted(&vcb) == TRUE);

    /* Live journal wins when present. */
    vcb.sb.sbi.s_journal = journal_ptr;
    CHECK(Ext2JournalAbortStatus(&vcb) == STATUS_SUCCESS);
    CHECK(Ext2JournalAborted(&vcb) == FALSE);
    live.aborted = 1;
    live.j_errno = 0;
    CHECK(!NT_SUCCESS(Ext2JournalAbortStatus(&vcb)));
    CHECK(Ext2JournalAborted(&vcb) == TRUE);

    puts("PASS: detached-journal abort status surfaces the recorded commit error");
    return 0;
}
