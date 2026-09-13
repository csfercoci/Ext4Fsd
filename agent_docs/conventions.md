# Conventions & gotchas

## Code conventions
- MSVC only. C23 features OK for tests, kernel keeps to C99-ish.
- Hungarian + `IN/OUT` annotations; `__try/__finally` for cleanup.
- `kfree` and `kmem_cache_destroy` macros are NULL-safe.

## Header pack / include order
- `__attribute__((packed))` is a no-op (`types.h`). On-disk layout uses `pshpack1.h` or `#pragma pack(push, 1)`.
- **Never** include `jbd2.h` / `module.h` / `journal-head.h` / `fs.h` under pack(1). Those define `journal_s` / `mutex` / `FAST_MUTEX`. `jbd2/*.c` includes `jbd2.h` unpacked; packing in `ext4.h` shifted `j_checkpoint_mutex` 0x180→0x17C and `ExReleaseFastMutex` AVd (bugcheck 1000007E).
- Order: in-memory headers first, then `pshpack1` for on-disk structs in that file, then `poppack`. `ext4_xattr.h` / `ext4_ext.h` pack only their disk structs.

## Endianness / type gotchas
- Superblock fields are `__le32` — wrap with `cpu_to_le32` / `le32_to_cpu` (e.g. `s_last_orphan`).
- `Vcb->SuperBlock` → `PEXT2_SUPER_BLOCK` (`struct ext3_super_block`). Driver also exposes `&Vcb->sb` (Linux `super_block`); use `EXT4_SB(&Vcb->sb)->s_journal` to test for journal.
- In-memory `inode->i_dtime` is a native `__u32`; on disk it's `__le32`. Driver code treats it as native (`Ext2SaveInode` does the swap).

## Tooling noise to ignore
- The Edit/Read tool LSP wires through clangd (`.clangd`) which lacks a real `compile_commands.json`. **Editing `ext2fs.h`, `linux/*.h`, `memory.c`, `fileinfo.c` etc. produces dozens of bogus "file not found" / "unknown type" diagnostics.** Treat only `msbuild` errors as truth. Don't waste time chasing LSP errors.
- `.gitignore` is minimal (`.vs/ Debug/ Release/ *.vcxproj.user Ext2Fsd-setup.exe */cab/`). Root accumulates `*.log`, `t.obj`, `test_std.obj`, `UpgradeLog.htm`, `devenv_*.log` — do NOT add these to commits.
