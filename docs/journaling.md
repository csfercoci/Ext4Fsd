# JBD2 / Journaling — Detailed Reference

> **Safety status:** This document contains historical behavior descriptions.
> The current worktree has unresolved volume-flush durability, journal/VCB
> teardown rundown, force-commit lock ordering and large-truncate limitations.
> In particular, do not treat the Cache Manager contexts below as proven safe.
> Host simulations do not validate kernel crash recovery or lock scheduling.
>
> `Ext2FlushVcb` currently fails with `STATUS_NOT_SUPPORTED` unless an earlier
> journal error is present. Consequently volume flush, lock, dismount,
> query-remove and read-only transitions that require it may fail. This is a
> temporary containment measure, not a durable flush implementation. Several
> cleanup and teardown callers still need a complete per-VCB rundown protocol.
> Journaled file flushes that hold the file `MainResource` also fail with
> `STATUS_NOT_SUPPORTED` to avoid a force-commit lock inversion.
> Runtime changes to global or mounted-volume read-only policy are rejected
> until write admission and durable flush are coordinated. Initial mount policy
> remains separately applied before journal recovery.
> Indirect allocated truncation, indirect delete/overwrite, all xattr updates,
> and create/open requests with an EA buffer are also restricted. The current
> indirect orphan replay guard can prevent mounting a volume needing recovery.
>
> Partial rundown protection exists (`Vcb->JournalRundown` is held by handle
> starts, force-commit waiters, abort-status checks, pending-free masking and
> temporary metadata staging). Teardown stops kjournald and attempts to close
> admission and drain these users before destroying the journal. If rundown
> times out or detects a self-wait, the VCB, stream and journal are retained
> rather than freeing storage which a late user may still access. This is
> containment, not a complete VCB/Cache Manager lifetime protocol: worker
> joins and checkpoint mutex acquisition can block before the bounded poll,
> and a race before `ExWaitForRundownProtectionRelease` may also block it.
> Clean teardown currently cannot reliably persist the NEEDS_RECOVERY clear
> after rundown is complete. Do not infer that recovery or teardown is safe
> without runtime validation. `bh_submit_read` fails when the buffer is locked
> or not uptodate.

## kjournald (async commit)

- `ext4/ext4_jbd2.c`: `Ext2KjournaldThread`, `Ext2StartKjournald`, `Ext2StopKjournald`, `Ext2JournalForceCommit`
- Thread per VCB, started after `Ext2RecoverJournal` in mount path, stopped in `Ext2DestroyVcb`
- Wakes on:
  - **Batch timer** — `EXT2_BATCH_DELAY_MS = 5000` after the first `ext4_journal_stop` that creates/extends the pending handle. Burst stops within the window merge into one pending handle → one commit.
  - **Force-commit** — `Ext2JournalForceCommit` cancels the batch timer and signals `KjournaldWake` immediately (fsync / FlushFileBuffers).
  - **Safety-net timeout** — `EXT2_COMMIT_INTERVAL_SECONDS = 10` on the kjournald wait.
- Commit path: `ext4_journal_stop` merges the handle into a VCB-level pending FIFO (`PendingJournalHandle` / `PendingJournalTail`) under `j_checkpoint_mutex`. Handles are batched (deduplicated buffers, merged revokes). Overflow (tail full) queues a new FIFO entry and wakes kjournald immediately.
- Pending handle limits: `MAX_HANDLE_BUFFERS=256` / `MAX_HANDLE_REVOKES=256`.
  Oversized overlapping cohorts fail rather than being split atomically.
  Metadata blocks, including journaled non-regular file contents, require
  revokes; freeing more than 256 metadata blocks in one transaction can still
  abort the journal. Indirect truncation remains guarded.
- Double-stop guard: if the same `eh` is already on the pending FIFO, stop is a no-op (avoids double-free).
- Abort semantics: `__ext4_journal_start_sb` refuses new handles on an aborted journal (`-EIO` → `Ext2JournalStart` maps to `STATUS_UNEXPECTED_IO_ERROR`). A fatal commit failure (`-EIO`, `-EINVAL` tag geometry, `-ENOSPC` txn does not fit, or an aborted journal) drops the handle, calls `jbd2_journal_abort`, and `Ext2JournalAbortVolume` sets `VCB_READ_ONLY` via `InterlockedOr` (write dispatch / create / fast IO gate on `IsVcbReadOnly`) — no unbounded FIFO growth, no retry spam, buffers still reach disk non-atomically (fsck territory, like Linux after abort). Only `-ENOMEM` (getblk) requeues; `CcFlushCache` failure on the ordered-data flush also requeues (never emit the commit record first). `Ext2JournalStop` maps `-EIO`/`-ENOSPC`/`-EINVAL`/`-ENOMEM` to NTSTATUS. `Ext2JournalAbortStatus(Vcb)` is the fsync-truth helper: the volume/bulk flush RO gates and `Ext2JournalForceCommit` return the recorded abort error instead of `STATUS_SUCCESS`, so `FlushFileBuffers` never claims durability on an aborted journal. `Ext2JournalAborted(Vcb)` gates the flush-before-purge sites (cleanup last-close, `Ext2PurgeFile`, no-buffering open): dirty file data is still flushed on an aborted volume before the purge discards it — data blocks do not need the journal (Linux keeps data writeback after `errors=remount-ro`); mount-time read-only volumes keep skipping (no dirty cache can exist there).
- kjournald after abort: drains and drops every remaining queued handle (fast-fail path in `Ext2CommitPendingJournalHandle`) instead of re-arming the batch timer.
- `Ext2JournalFlushPending` is teardown-only and runs after kjournald has exited; on a failed commit it discards the remaining FIFO (`Ext2DiscardPendingJournalHandles`: release pinned bh refs + free handles) so nothing journal-related outlives the VCB. Its error is preserved so teardown keeps `NEEDS_RECOVERY` set.
- Force-commit: `Ext2JournalForceCommit(Vcb)` increments `JournalForceWaiters`; the `EXT2_FSYNC_BATCH_MS` (15ms) delay runs only when waiters > 1 so solo fsync is not taxed. Then snapshots `JournalCommittedSeq`, wakes kjournald, waits on `KjournaldDone` until the sequence advances and the pending FIFO is empty (up to ~30s). Returns `JournalCommitError` via `Ext2WinntError`, or `STATUS_IO_TIMEOUT`. Called from `Ext2FlushFile` (per-file) and once at end of `Ext2FlushFiles` (bulk). Must **not** commit inline under caller locks (ABBA with `FcbLock` / `MainResource`).
- `Ext2FlushFiles` flushes each file **without** per-file force-commit, then one `Ext2JournalForceCommit` for the batch; clears ordered ranges / `FCB_FILE_MODIFIED` only after that barrier succeeds.
- Shared helper `Ext2FlushFcbOrderedData` (used by fsync and kjournald ordered flush): ranged flush when ranges exist, else full-file; restores ranges on failure. Does not clear `FCB_FILE_MODIFIED`.
- No `Ext2JournalFlushPending` in `Ext2FlushVcb` — kjournald owns all deferred commit.

## SyncReaper (periodic metadata flush)

- `memory.c`: `Ext2SyncReaperThread` — wakes every `EXT2_SYNC_INTERVAL_SECONDS = 30` (safety net)
- Walks mounted VCBs, non-blocking acquire on `Vcb->MainResource`, calls `Ext2FlushVcb` (bh writeback + range flush, NO `CcFlushCache`)
- Does NOT commit journal — kjournald handles that

## DASD volume read path

- `read.c`: `Ext2FlushVolume` REMOVED from direct/DASD volume read. `fsutil`/Explorer trigger DASD reads during probing; synchronously flushing the entire volume while holding `MainResource` exclusive deadlocks the caller. Only sets `CCB_VOLUME_DASD_PURGE` flag.

## CcFlushCache locations

- Existing call sites include the following. Their lock ordering and volume
  lifetime are not yet proven safe; this list is not a barrier guarantee:
  - `shutdown.c` — after `Ext2FlushVolume` at shutdown
  - `fsctl.c` — after `Ext2FlushVolume` at FSCTL_LOCK_VOLUME
  - `fsctl.c` — after `Ext2FlushVolume` at dismount
  - `create.c` — after `Ext2FlushVolume` at close/dismount
  - `pnp.c` — after `Ext2FlushVolume` at PnP query-remove
  - `devctl.c` — after `Ext2FlushVolume` at read-only transition
- NOT in `Ext2FlushVcb` (would deadlock when called from SyncReaper under `MainResource`)
- NOT in DASD read path (would deadlock when called from `fsutil`/Explorer under `MainResource`)

## Journal commit barriers

- `journal_commit_sync` uses 3× `Ext2DiskFlushBuffers(Vcb)` (`IRP_MJ_FLUSH_BUFFERS` to the target device):
  1. After descriptor+data+revoke writes (before commit block) — PREFLUSH equivalent
  2. After commit block (before home writes) — FUA equivalent
  3. After home writes (before on-disk log tail advance / reclaim)
- Commit scratch arrays (desc/data/revoke phys maps, wbufs, home_bufs ~6.5KB) are pool-allocated (`struct journal_commit_ctx`, `GFP_NOFS`) — never on the kernel stack. Allocation failure returns `-ENOMEM`, which requeues the handle like any transient getblk failure.
- Commit-block timestamps are Unix-epoch (`KeQuerySystemTime` 1601-epoch minus 11644473600s), matching what Linux jbd2 writes and recovery expects.
- `__wait_on_buffer` flushes the buffer's volume-stream range via `CcFlushCache` and surfaces failure through `Write_EIO`.
- `submit_bh` consumes one bh reference; every journal-block submit takes an extra `get_bh` so `journal_wait_for_writes` can `brelse` without underflow.
- Journal commit result: `Vcb->JournalCommitError` (0 or negative errno); sequence still bumps on failure so ForceCommit waiters wake.

## data=ordered + dirty ranges

- Before metadata commit, kjournald flushes modified file data (`Ext2FlushDirtyData` → `Ext2FlushFcbOrderedData`) so data hits disk before the metadata that points at it.
- `Ext2FlushDirtyData` walks `FcbList` in stack batches of 64 under `FcbLock` shared (one reference per FCB, flushes with the lock released; the last FCB of a full batch doubles as the resume cursor across iterations). No pool allocation — the commit path has no alloc-failure mode and never flushes under the lock. The walk is bounded by a tail-marker snapshot taken on the first lock hold (new FCBs insert at the TAIL; without the bound, sustained create/write churn makes the cursor chase the tail forever — livelock). FCBs created after the snapshot are flushed by the next cycle.
- Per-FCB ordered dirty ranges (`OrderedDirtyRanges[]` / `Ext2MarkOrderedDirtyRange`) track which byte ranges need flush; avoids full-cache flushes on every commit.
- `FCB_FILE_MODIFIED` must be set **before** `Ext2JournalStop` on expand paths so a concurrent commit does not skip the file. Clear the flag only after a successful force-commit (or cleanup/purge), never after data flush alone.

## Wrapping pattern for metadata-mutating top-level ops

```c
BOOLEAN OwnsTxn = Ext2JournalNestedStart(IrpContext, Vcb, /*blocks*/32);
__try { ... metadata ops ... } __finally { ... }
if (OwnsTxn) Ext2JournalStop(IrpContext, Vcb);
```
- `IrpContext->Handle` carries the active JBD2 `handle_t *`. NULL → fallback to direct `mark_buffer_dirty` (legacy/no-journal/ext2 path).
- `NestedStart` returns FALSE if a handle already exists → caller must NOT Stop.
- `Ext2DirtyMetadata(IrpContext, Vcb, bh)` is the chokepoint inside `Ext2Save{Group,Inode,Block,Buffer}` etc. — routes through journal when `Handle != NULL`.
- Per-handle limits: `MAX_HANDLE_BUFFERS=256`, `MAX_HANDLE_REVOKES=256`. Watch dmesg for `"Ext4Fsd: handle buffer overflow"` / `"handle revoke overflow"`.
- Block frees emit revoke records via `Ext2JournalRevokeBlock` (called in `Ext2FreeBlock`).
- Orphan list: `Ext2OrphanAdd/Del` on delete (`nlink==0`) and on standalone truncate when `nlink>0` and size shrinks (`Ext2TruncateFile`). Mount-time `Ext2ProcessOrphanList` handles both types. NEXT_ORPHAN aliases `i_dtime`. Runtime operations now synchronize inode saves and update live MCB copies; the previously reproduced out-of-order removal passes a host regression (`tests/run_orphan_chain_regression.ps1`). Lock ordering, transaction failures and crash consistency still require kernel and fault-injection validation; do not rely on simulated tests alone for valuable data.
- Failed delete truncate keeps the inode on the orphan list (does not FreeInode).
- Descriptor packing: tags per descriptor capped by `(blocksize - header - csum-tail - first-tag UUID) / journal_tag_bytes` (`csum-tail` only for csum v2/v3; the first tag of every descriptor includes a 16-byte UUID, including csum3). Multi-descriptor commits use interleaved `[desc][data...]` layout for recovery. Dirty csum3 journals previously written in this driver's nonstandard format may not be recoverable by the corrected reader.
- Journal checksums (csum v2/v3): `journal_commit_sync` writes `journal_block_tag3_t` on csum3, crc32c tag checksums (`uuid+seq+block`), descriptor/revoke tail checksums, and commit-block checksum. `jbd2_journal_has_csum_v2or3` follows the on-disk feature bits (not `j_chksum_driver`, which is never allocated). Recovery already verifies these.
- `JBD2_FLAG_ESCAPE`: if a journaled metadata copy starts with `JBD2_MAGIC_NUMBER`, the copy is zeroed at that word and the tag is marked ESCAPE so recovery does not treat it as a descriptor.
- Fatal `journal_commit_sync` failure (`-EIO`, `-EINVAL`, `-ENOSPC`, aborted) drops the pending handle and aborts the volume read-only; only `-ENOMEM` (getblk) requeues. After a durable commit record, **never** roll back `j_head`/`j_free`/`tid` — abort the journal instead so the recovery log cannot be overwritten.
- Bitmap alloc/free: undo in-core bit flips if `Ext2DirtyMetadata` fails before free-count publish.

Top-level wrapped ops: `Ext2CreateFile` (64), `Ext2DeleteFile` (32), `Ext2TruncateFile` (32), `Ext2SetFileInformation` (32), `Ext2WriteFile` expand path (32), `Ext2WriteSymlink/TruncateSymlink/SetReparsePoint/DeleteReparsePoint` (32). Inner `Ext2CreateInode` budget 16 (nested).

`Ext2SaveSuper` is left unwrapped (idempotent shutdown/volinfo paths).

## JBD2 port gaps (still stubs)

- `jbd2_journal_cancel_revoke` — stub (`-ENOENT`); real path in `revoke.c` is `#if 0`
- `__jbd2_journal_remove_checkpoint` — stub; `checkpoint.c` not ported
- `__jbd2_log_wait_for_space` — stub (no wait when journal is full)
- `jbd2_log_wait_commit` — no-op (this architecture commits synchronously inside `journal_commit_sync`)
