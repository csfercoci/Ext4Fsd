# Testing

## Unit tests (host)

From an MSVC developer command prompt, run:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File tests\run_host_tests.ps1
powershell -NoProfile -ExecutionPolicy Bypass -File tests\run_group_geometry_test.ps1
```

This compiles extracted buffer and journal-mount/orphan functions with host
stubs and checks selected failure paths. The historical
`tests/build_test.bat` is not present in this branch.
The geometry test checks the actual group-length helper against a per-block
oracle, including 1 KiB filesystem offsets and 64-bit boundaries. It does not
exercise the full allocator or a real block bitmap.

## Simulated host integration tests

From an MSVC developer command prompt, run:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File tests\run_buffer_integration.ps1
powershell -NoProfile -ExecutionPolicy Bypass -File tests\run_journal_tag_test.ps1
powershell -NoProfile -ExecutionPolicy Bypass -File tests\run_journal_commit_integration.ps1
powershell -NoProfile -ExecutionPolicy Bypass -File tests\run_free_block_integration.ps1
powershell -NoProfile -ExecutionPolicy Bypass -File tests\run_orphan_chain_regression.ps1
powershell -NoProfile -ExecutionPolicy Bypass -File tests\run_orphan_replay_tests.ps1
powershell -NoProfile -ExecutionPolicy Bypass -File tests\run_journal_lifecycle_regression.ps1
powershell -NoProfile -ExecutionPolicy Bypass -File tests\run_journal_request_regression.ps1
powershell -NoProfile -ExecutionPolicy Bypass -File tests\run_flush_regression.ps1
powershell -NoProfile -ExecutionPolicy Bypass -File tests\run_volume_flush_guard.ps1
powershell -NoProfile -ExecutionPolicy Bypass -File tests\run_overwrite_ea_guard_test.ps1
powershell -NoProfile -ExecutionPolicy Bypass -File tests\run_indirect_truncate_guard_test.ps1
 powershell -NoProfile -ExecutionPolicy Bypass -File tests\run_indirect_zero_guard_test.ps1
 powershell -NoProfile -ExecutionPolicy Bypass -File tests\run_symlink_truncate_guard.ps1
+powershell -NoProfile -ExecutionPolicy Bypass -File tests\run_abort_status_test.ps1
powershell -NoProfile -ExecutionPolicy Bypass -File tests\run_xattr_inode_regression.ps1
powershell -NoProfile -ExecutionPolicy Bypass -File tests\run_xattr_parser_test.ps1
powershell -NoProfile -ExecutionPolicy Bypass -File tests\run_xattr_cow_test.ps1
powershell -NoProfile -ExecutionPolicy Bypass -File tests\run_crc32c_regression.ps1
powershell -NoProfile -ExecutionPolicy Bypass -File tests\metadata_bypass_test.ps1
```

The buffer simulation exercises sequences of reads, writes and zeroing on a
mock cache. The block-free simulation checks selected invalid ranges and a
valid cross-group free against in-memory bitmaps. The journal simulations use
the actual commit writer and tag counter with in-memory storage, checking
Linux-format tags, multiple descriptors, revoke-only transactions, escape flags
and superblock publication ordering. The orphan-chain regression covers the
previously reproduced out-of-order removals, stale inode copies and selected
injected failures; the orphan-replay harness tests in-memory mount replay and
additional injected failures. The CRC32C test checks the extracted production
algorithm against a known vector and an independent bitwise implementation,
forcing the table path and also testing SSE4.2 on supported processors;
other tests mock locks, checksums and I/O as applicable.
These tests do **not** establish Linux interoperability, concurrent kernel I/O,
journal rollback, crash consistency or durability. Real ext volumes, fault
injection, power-loss recovery and Linux cross-mount tests remain necessary.

## I/O integration smoke test

After building, rebooting and installing the driver **in the VM**, mount an
expendable ext volume (for example `E:`) and run:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File tests\io_integration.ps1 -Root E:\
```

The test accepts a volume root such as `E:\`; it refuses the Windows system
volume and drive aliases. It writes and reads files of
1, 4097, 262144 and 1048576 bytes, then renames, truncates and deletes them.
It uses a uniquely named test directory and cleans up only that directory.
It does not install the driver, simulate allocation failures, exercise power
loss recovery, persistence across remount, or unload safety. Use Driver
Verifier and storage fault injection for failure paths.

## VM testing

VMware Workstation VM at `C:\dev\XfsFsd\vm\Win11-XfsFsd-Test\Win11-XfsFsd-Test.vmx` (encrypted, `PASS_TPM` env var for `-vp`).

### vmrun access

```
$vm='C:\dev\XfsFsd\vm\Win11-XfsFsd-Test\Win11-XfsFsd-Test.vmx'
$vp=$env:PASS_TPM
vmrun -T ws -vp $vp start $vm gui
vmrun -T ws -vp $vp -gu csfercoci -gp cristian CopyFileFromHostToGuest $vm hostpath guestpath
vmrun -T ws -vp $vp -gu csfercoci -gp cristian runProgramInGuest $vm program args
vmrun -T ws -vp $vp reset $vm hard
```

Guest credentials: `csfercoci` / `cristian`. Auto-login configured via `vm_set_autologin.ps1`.

### Test scripts (repo root)

- `vm_ext4_install_test.ps1` — install driver + basic IO test
- `vm_ext4_persist_test.ps1` — write phase / verify phase (pass `write` or `verify`)
- `vm_persist_write.ps1` — simpler persist write

### Safe VM test via scheduled task

Filesystem drivers run as SYSTEM. `vmrun` executes as the guest user, which may lack privileges. Use scheduled tasks to run test scripts as SYSTEM:

```powershell
# Copy script to guest
vmrun -T ws -vp $vp -gu csfercoci -gp cristian CopyFileFromHostToGuest $vm 'C:\Temp\script.ps1' 'C:\Temp\script.ps1'

# Create + run scheduled task as SYSTEM
vmrun -T ws -vp $vp -gu csfercoci -gp cristian runProgramInGuest $vm 'C:\Windows\System32\schtasks.exe' '/Create' '/TN' 'TestTask' '/SC' 'ONCE' '/ST' '23:59' '/RU' 'SYSTEM' '/RL' 'HIGHEST' '/F' '/TR' 'powershell.exe -NoProfile -ExecutionPolicy Bypass -File C:\Temp\script.ps1'
vmrun -T ws -vp $vp -gu csfercoci -gp cristian runProgramInGuest $vm 'C:\Windows\System32\schtasks.exe' '/Run' '/TN' 'TestTask'

# Wait, then copy log back
Start-Sleep -Seconds 60
vmrun -T ws -vp $vp -gu csfercoci -gp cristian CopyFileFromGuestToHost $vm 'C:\Temp\log.txt' 'C:\Temp\log_from_guest.txt'
```

### Important: reboot before installing new builds

Runtime unload is disabled pending a complete volume-lifetime implementation.
**Reboot the VM before installing a new driver build.** After reboot, the
service is STOPPED and `C:\Windows\System32\drivers\Ext2Fsd.sys` is unlocked.

If you try to `Copy-Item` a new `.sys` over a running driver, the copy will silently fail (file locked). The service will continue running the old image.
