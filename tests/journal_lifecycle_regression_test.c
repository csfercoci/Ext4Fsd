/* Extracted production pending-free and admission helpers, no kernel I/O. */
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <errno.h>
typedef uint64_t sector_t;
typedef long long LONG64, LONGLONG;
typedef int BOOLEAN, KIRQL, KEVENT;
typedef unsigned long ULONG;
typedef void VOID;
typedef struct { long Count; } EX_RUNDOWN_REF, *PEX_RUNDOWN_REF;
typedef union { long long QuadPart; } LARGE_INTEGER;
typedef struct { int h_err; } handle_t;
struct block_device;
typedef struct journal {
    int j_pending_free_lock, j_admission_closed, aborted, j_closing;
    int j_checkpoint_mutex, j_cohort_changed, j_active_handles, j_handle_users;
    void *j_force_waiters;
    void *j_pending_frees;
    void *j_active_handle_list;
    struct block_device *j_fs_dev;
    LONG64 j_handle_cohort, j_closed_cohort, j_durable_cohort;
} journal_t;
struct super_block { journal_t *s_journal; struct block_device *s_bdev; };
typedef struct { struct super_block sb; struct { journal_t *s_journal; } sbi; void *PendingJournalHandle; int JournalCommitActive; EX_RUNDOWN_REF JournalRundown; } VCB, *PEXT2_VCB;
struct block_device { VCB *bd_priv; };
struct buffer_head { struct block_device *b_bdev; int refs; };
typedef struct { handle_t *Handle; } IRP_CONTEXT, *PEXT2_IRP_CONTEXT;
struct ext4_handle { handle_t h; journal_t *journal; LONG64 cohort;
                     struct ext4_handle *NextActive; void *owner; };
#define TRUE 1
#define FALSE 0
#define GFP_NOFS 0
#define EXT4_SB(sb) (sb)
#define KERN_ERR 3
#define printk(...) ((void)0)
#define KernelMode 0
#ifndef max
#define max(a,b) ((a) > (b) ? (a) : (b))
#endif
#ifndef min
#define min(a,b) ((a) < (b) ? (a) : (b))
#endif
#define is_journal_aborted(j) ((j)->aborted)
#define KeAcquireSpinLock(lock,irql) ((void)(lock), *(irql)=0)
#define KeReleaseSpinLock(lock,irql) ((void)(lock), (void)(irql))
#define get_bh(bh) (++(bh)->refs)
#define put_bh(bh) (--(bh)->refs)
#define kfree(p) free(p)
#define KeSetEvent(event,increment,wait) (*(event) = 1, (void)(increment), (void)(wait))
#define mutex_lock(lock) ((void)(lock))
#define mutex_unlock(lock) ((void)(lock))
#define ASSERT(expr) do { if (!(expr)) abort(); } while (0)
/* Must match the poll interval used by Ext2JournalRundownBounded. */
#define EXT2_JOURNAL_RUNDOWN_POLL_MS 50
/* Non-negative values model admitted users, -1 models closed admission. */
static int ExAcquireRundownProtection(PEX_RUNDOWN_REF r) { if (r->Count < 0) return 0; ++r->Count; return 1; }
static void ExReleaseRundownProtection(PEX_RUNDOWN_REF r) { if (r->Count <= 0) abort(); --r->Count; }
static journal_t *wait_journal;
static int wait_observed_users;
/* Model: the unbounded wait retires two notified users, otherwise it only
 * completes an already-drained rundown. */
static void ExWaitForRundownProtectionRelease(PEX_RUNDOWN_REF r)
{
    if (wait_journal && wait_journal->j_closing && r->Count == 2) {
        wait_observed_users = 2;
        r->Count = 0;
    }
    if (r->Count != 0) abort();
    r->Count = -1;
}
static void *PsGetCurrentThread(void) { return (void *)0x77; }
static int delay_calls;
static void (*delay_hook)(void);
static void KeDelayExecutionThread(int mode, int alertable, LARGE_INTEGER *interval)
{
    (void)mode; (void)alertable; (void)interval;
    ++delay_calls;
    if (delay_hook) delay_hook();
}
static int allocation_fail;
static void *kmalloc(size_t n, int flags) { (void)flags; return allocation_fail ? NULL : malloc(n); }
static struct ext4_handle *to_eh(handle_t *h) { return (struct ext4_handle *)h; }
static void set_bit(int bit, unsigned long *p) { p[bit / 32] |= 1UL << (bit % 32); }
/* Drain hook state for the successful bounded-rundown scenario. */
static VCB *hook_vcb;
static journal_t *hook_journal;
static int observed_closed_under_refs;
static void drain_hook(void)
{
    if (!hook_journal->j_admission_closed || !hook_journal->j_closing) abort();
    if (hook_vcb->JournalRundown.Count == 2) {
        observed_closed_under_refs = 1;
        ExReleaseRundownProtection(&hook_vcb->JournalRundown);
        ExReleaseRundownProtection(&hook_vcb->JournalRundown);
    }
}
#include "journal_lifecycle_under_test.inc"
#define CHECK(c) do { if (!(c)) { fprintf(stderr,"FAIL line %d: %s\n",__LINE__,#c); return 1; } } while (0)
int main(void)
{
    journal_t j = {0};
    VCB v = {0};
    struct block_device bd = {&v};
    struct buffer_head bitmap = {&bd, 0};
    struct ext4_handle h = {{0}, &j, 4};
    IRP_CONTEXT icb = {&h.h};
    unsigned long bits[2] = {0};
    LONG64 target;
    struct ext4_force_waiter a = {0}, b = {0};
    struct ext4_handle h_other = {{0}, &j, 5, NULL, (void *)0x99};
    struct ext4_handle h_self  = {{0}, &j, 6, NULL, NULL};
    BOOLEAN rc;
    v.sb.s_journal = &j;
    v.sbi.s_journal = &j;
    v.sb.s_bdev = &bd;
    j.j_fs_dev = &bd;
    h_self.owner = PsGetCurrentThread();
    CHECK(ext2_journal_pending_free(NULL, &bitmap, 10, 4) == -EINVAL);
    allocation_fail = 1;
    CHECK(ext2_journal_pending_free(&icb, &bitmap, 10, 4) == -ENOMEM);
    CHECK(h.h.h_err == -ENOMEM && bitmap.refs == 0);
    allocation_fail = 0; h.h.h_err = 0;
    CHECK(ext2_journal_pending_free(&icb, &bitmap, 10, 4) == 0);
    CHECK(bitmap.refs == 1);
    ext2_journal_mask_pending_frees(&v.sb, 8, 8, bits);
    CHECK(bits[0] == 0x3c);
    CHECK(v.JournalRundown.Count == 0);
    v.JournalRundown.Count = -1;
    bits[0] = 0;
    ext2_journal_mask_pending_frees(&v.sb, 8, 8, bits);
    CHECK(bits[0] == 0xff && v.JournalRundown.Count == -1);
    CHECK(ext2_journal_pending_free(NULL, &bitmap, 10, 4) == -EIO);
    v.JournalRundown.Count = 0;
    ext2_journal_release_pending_frees(&j, 3, 0);
    CHECK(bitmap.refs == 1 && j.j_pending_frees != NULL);
    /* Abort never invokes successful completion; even newer cohort frees
     * cannot release an older transaction before its durable completion. */
    j.aborted = 1;
    CHECK(ext2_journal_pending_free(&icb, &bitmap, 20, 2) == -EIO);
    CHECK(bitmap.refs == 1);
    ext2_journal_release_pending_frees(&j, 0, 1);
    CHECK(bitmap.refs == 0 && j.j_pending_frees == NULL);
    j.aborted = 0;
    CHECK(ext2_journal_pending_free(&icb, &bitmap, 10, 4) == 0);
    ext2_journal_release_pending_frees(&j, 4, 0);
    CHECK(bitmap.refs == 0 && j.j_pending_frees == NULL);
    /* Teardown after abort releases each remaining pin exactly once. */
    CHECK(ext2_journal_pending_free(&icb, &bitmap, 10, 4) == 0);
    CHECK(ext2_journal_pending_free(&icb, &bitmap, 20, 2) == 0);
    CHECK(bitmap.refs == 2);
    j.aborted = 1;
    ext2_journal_release_pending_frees(&j, 0, 1);
    ext2_journal_release_pending_frees(&j, 0, 1);
    CHECK(bitmap.refs == 0 && j.j_pending_frees == NULL);
    j.aborted = 0;
    j.j_handle_cohort = 7;
    target = ext4_close_admission_locked(&j);
    CHECK(target == 7 && j.j_admission_closed);
    j.j_durable_cohort = 6;
    CHECK(!ext4_target_durable_locked(&j, target));
    j.j_durable_cohort = 7; j.j_handle_cohort = 9;
    CHECK(ext4_target_durable_locked(&j, target));
    /* Cohort 8 was empty behind dirty cohort 7; settling the last commit
     * advances through 8 and broadcasts to both independent waiters. */
    j.j_handle_cohort = 8; j.j_durable_cohort = 6;
    j.j_admission_closed = 1; v.JournalCommitActive = 1;
    a.next = &b; j.j_force_waiters = &a;
    Ext2FinishPendingJournalHandle(&v, &j);
    CHECK(j.j_durable_cohort == 8 && !j.j_admission_closed);
    CHECK(a.event && b.event);
    /* Closing is permanent, and an active stop-side cleanup remains a user. */
    a.event = b.event = 0;
    j.j_handle_users = 1;
    ext2_journal_close_admission(&j);
    CHECK(j.j_closing && j.j_admission_closed && a.event && b.event);
    v.JournalCommitActive = 1;
    Ext2FinishPendingJournalHandle(&v, &j);
    CHECK(j.j_admission_closed && j.j_handle_users == 1);
    v.JournalRundown.Count = 1;
    ext4_handle_user_release(&j);
    CHECK(j.j_handle_users == 0 && j.j_cohort_changed && v.JournalRundown.Count == 0);
    /* Aborted completion cannot falsely advance a durable watermark. */
    j.aborted = 1; j.j_durable_cohort = 3; v.JournalCommitActive = 1;
    Ext2FinishPendingJournalHandle(&v, &j);
    CHECK(j.j_durable_cohort == 3 && j.j_admission_closed);
    /* Simulated close races with a handle and force waiter admitted earlier. */
    j.j_closing = 0; j.j_admission_closed = 0; a.event = b.event = 0;
    v.JournalRundown.Count = 2; wait_journal = &j;
    Ext2JournalRundown(&v);
    CHECK(wait_observed_users == 2 && a.event && b.event);
    CHECK(v.JournalRundown.Count == -1 && !ExAcquireRundownProtection(&v.JournalRundown));

    /* --- Bounded teardown rundown (Ext2JournalRundownBounded) --- */

    /* Timeout: two admitted users never retire.  The wait is bounded, the
     * rundown is NOT completed (acquisition still works for late probes),
     * admission stays closed, and nothing teardown-owned is released -
     * the caller must leak the journal and preserve the error. */
    j.aborted = 0;
    j.j_closing = 0; j.j_admission_closed = 0; a.event = b.event = 0;
    wait_journal = NULL; wait_observed_users = 0; delay_calls = 0; delay_hook = NULL;
    v.JournalRundown.Count = 2;
    j.j_active_handle_list = NULL;
    CHECK(ext2_journal_pending_free(&icb, &bitmap, 10, 4) == 0);
    rc = Ext2JournalRundownBounded(&v, 1);
    CHECK(rc == FALSE);
    CHECK(delay_calls == 1000 / EXT2_JOURNAL_RUNDOWN_POLL_MS);
    CHECK(v.JournalRundown.Count == 2);
    CHECK(ExAcquireRundownProtection(&v.JournalRundown));
    ExReleaseRundownProtection(&v.JournalRundown);
    CHECK(v.JournalRundown.Count == 2);
    CHECK(j.j_closing && j.j_admission_closed);
    /* Leak path invariants: pending frees and their pins are retained
     * (release must not run on a journal that is not destroyed). */
    CHECK(bitmap.refs == 1 && j.j_pending_frees != NULL);
    ext2_journal_release_pending_frees(&j, 0, 1);
    CHECK(bitmap.refs == 0 && j.j_pending_frees == NULL);

    /* Self-wait guard: a teardown thread owning an admitted handle fails
     * fast without any polling. */
    j.j_closing = 0; j.j_admission_closed = 0;
    v.JournalRundown.Count = 0; delay_calls = 0;
    j.j_active_handle_list = &h_other;
    h_other.NextActive = &h_self;
    h_self.NextActive = NULL;
    rc = Ext2JournalRundownBounded(&v, 1);
    CHECK(rc == FALSE && delay_calls == 0);
    CHECK(j.j_closing && j.j_admission_closed);
    j.j_active_handle_list = NULL;

    /* Success: admission closes before the wait starts (verified inside
     * the drain hook while references are still held), notified users
     * retire during the bounded poll, the rundown completes permanently,
     * and only then may teardown release pending frees and destroy. */
    j.j_closing = 0; j.j_admission_closed = 0; a.event = b.event = 0;
    wait_journal = &j; wait_observed_users = 0; delay_calls = 0;
    observed_closed_under_refs = 0;
    hook_vcb = &v; hook_journal = &j;
    v.JournalRundown.Count = 2;
    CHECK(ext2_journal_pending_free(&icb, &bitmap, 10, 4) == 0);
    delay_hook = drain_hook;
    rc = Ext2JournalRundownBounded(&v, 1);
    delay_hook = NULL;
    CHECK(rc == TRUE && delay_calls == 1);
    CHECK(observed_closed_under_refs);
    CHECK(a.event && b.event);
    CHECK(v.JournalRundown.Count == -1);
    CHECK(!ExAcquireRundownProtection(&v.JournalRundown));
    /* Ext2TearDownJournal order after a successful rundown: release every
     * pending-free entry and its bitmap pin before destroying. */
    CHECK(bitmap.refs == 1 && j.j_pending_frees != NULL);
    ext2_journal_release_pending_frees(&j, 0, 1);
    CHECK(bitmap.refs == 0 && j.j_pending_frees == NULL);
    puts("PASS: pending-free pins, empty-cohort watermark, waiter broadcast, "
         "closing predicates and bounded teardown rundown");
    return 0;
}
