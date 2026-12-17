/* Host test of the real Ext2FlushVcb barrier: force-commit, staging wait,
 * stage remaining, CcFlushCache, device flush.  Kernel scheduling is mocked. */
#include <stdio.h>

#define IN
#define NT_SUCCESS(s) ((s) >= 0)
#define STATUS_SUCCESS 0
#define STATUS_NOT_SUPPORTED (-2)
#define STATUS_DEVICE_BUSY (-3)
#define STATUS_IO_DEVICE_ERROR (-4)
#define STATUS_UNSUCCESSFUL (-5)
#define KernelMode 0
#define FALSE 0
#define TRUE 1
#define EXT4_SB(sb) (&(sb)->sbi)
#define InterlockedCompareExchange(p, exch, comp) (*(p))
#define CcFlushCache(sec, off, len, iosb) (iosb)->Status = cc_status

typedef int NTSTATUS, BOOLEAN;
typedef unsigned long ULONG;
typedef long long LONGLONG;
typedef struct { LONGLONG QuadPart; } LARGE_INTEGER;
typedef struct { NTSTATUS Status; } IO_STATUS_BLOCK;
typedef struct { void *s_journal; } MOCK_SBI;
typedef struct { MOCK_SBI sbi; } MOCK_SB;
typedef struct { volatile int bd_staging; void *bd_priv; } MOCK_BD;
typedef struct { int dummy; } MOCK_SECTION;

typedef struct {
    NTSTATUS abort_status;
    MOCK_SB sb;
    MOCK_BD bd;
    MOCK_SECTION SectionObject;
} EXT2_VCB, *PEXT2_VCB;

static int commit_calls, stage_calls, device_calls, delay_calls;
static NTSTATUS commit_status, device_status, cc_status;
static int stage_err;

static NTSTATUS Ext2JournalAbortStatus(PEXT2_VCB v) { return v->abort_status; }
static NTSTATUS Ext2JournalForceCommit(PEXT2_VCB v) { (void)v; ++commit_calls; return commit_status; }
static int ext2_flush_dirty_buffers(MOCK_BD *bd) { (void)bd; ++stage_calls; return stage_err; }
static NTSTATUS Ext2WinntError(int e) { return e ? STATUS_IO_DEVICE_ERROR : STATUS_SUCCESS; }
static NTSTATUS Ext2DiskFlushBuffers(PEXT2_VCB v) { (void)v; ++device_calls; return device_status; }
static void KeDelayExecutionThread(int a, int b, LARGE_INTEGER *t) { (void)a; (void)b; (void)t; ++delay_calls; }

#include "volume_flush_guard_under_test.inc"

#define CHECK(e) do { if (!(e)) { \
    fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #e); return 1; } } while (0)

static void reset(void)
{
    commit_calls = stage_calls = device_calls = delay_calls = 0;
    commit_status = device_status = cc_status = STATUS_SUCCESS;
    stage_err = 0;
}

int main(void)
{
    EXT2_VCB v;

    /* Abort status propagates before anything else. */
    reset(); v.abort_status = STATUS_IO_DEVICE_ERROR;
    CHECK(Ext2FlushVcb(&v) == STATUS_IO_DEVICE_ERROR);
    CHECK(!commit_calls && !stage_calls && !device_calls);

    /* No journal: skip force-commit, stage + flush + device. */
    reset(); v.abort_status = 0; v.sb.sbi.s_journal = 0; v.bd.bd_staging = 0;
    CHECK(Ext2FlushVcb(&v) == STATUS_SUCCESS);
    CHECK(!commit_calls && stage_calls == 1 && device_calls == 1 && !delay_calls);

    /* Journaled: force-commit then full barrier. */
    reset(); v.sb.sbi.s_journal = &v;
    CHECK(Ext2FlushVcb(&v) == STATUS_SUCCESS);
    CHECK(commit_calls == 1 && stage_calls == 1 && device_calls == 1);

    /* Force-commit failure stops the barrier. */
    reset(); commit_status = STATUS_UNSUCCESSFUL;
    CHECK(Ext2FlushVcb(&v) == STATUS_UNSUCCESSFUL);
    CHECK(commit_calls == 1 && !stage_calls && !device_calls);

    /* Staging busy: wait then proceed. */
    reset(); v.bd.bd_staging = 1;
    CHECK(Ext2FlushVcb(&v) == STATUS_DEVICE_BUSY);
    CHECK(delay_calls > 0 && !stage_calls && !device_calls);

    /* Staging error surfaces. */
    reset(); v.bd.bd_staging = 0; stage_err = -5;
    CHECK(Ext2FlushVcb(&v) == STATUS_IO_DEVICE_ERROR);
    CHECK(stage_calls == 1 && !device_calls);

    /* CcFlushCache error surfaces. */
    reset(); stage_err = 0; cc_status = STATUS_IO_DEVICE_ERROR;
    CHECK(Ext2FlushVcb(&v) == STATUS_IO_DEVICE_ERROR);
    CHECK(stage_calls == 1 && !device_calls);

    /* Device flush error surfaces. */
    reset(); cc_status = STATUS_SUCCESS; device_status = STATUS_IO_DEVICE_ERROR;
    CHECK(Ext2FlushVcb(&v) == STATUS_IO_DEVICE_ERROR);
    CHECK(stage_calls == 1 && device_calls == 1);

    puts("PASS: volume flush barrier force-commit, staging wait, stage, cache and device");
    return 0;
}
