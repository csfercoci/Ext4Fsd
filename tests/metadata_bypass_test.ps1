$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent $PSScriptRoot
$extent = [IO.File]::ReadAllText((Join-Path $repo 'Ext4Fsd/ext4/extents.c'))
$tree = [IO.File]::ReadAllText((Join-Path $repo 'Ext4Fsd/ext4/ext4_extents.c'))
$indirect = [IO.File]::ReadAllText((Join-Path $repo 'Ext4Fsd/ext3/indirect.c'))
$xattr = [IO.File]::ReadAllText((Join-Path $repo 'Ext4Fsd/ext4/ext4_xattr.c'))
$bh = [IO.File]::ReadAllText((Join-Path $repo 'Ext4Fsd/ext4/ext4_bh.c'))
$ea = [IO.File]::ReadAllText((Join-Path $repo 'Ext4Fsd/EA.c'))
$create = [IO.File]::ReadAllText((Join-Path $repo 'Ext4Fsd/create.c'))

function Require($condition, $message) {
    if (-not $condition) { throw $message }
}
Require (-not ($extent -match 'ext4_ext_(get_blocks|tree_init)\(\s*IrpContext,\s*NULL')) 'Extent wrapper dropped owning handle.'
Require (-not ($indirect -match 'CcPinRead|CcSetDirtyPinnedData|CcUnpinData')) 'Indirect metadata uses cache aliases.'
Require ($indirect -match '(?s)ULONG MetaBlock = BlockArray\[SizeArray - i - 1\];.*?Ext2TruncateBlock(?:Internal)?\(.*?Ext2RemoveMcbMetaExts\(Vcb, Mcb, MetaBlock, 1\)') 'Indirect metadata cache must remove the original block after freeing it.'
Require (-not ($xattr -match 'extents_mark_buffer_dirty\(')) 'Xattr metadata bypasses journal registration.'
$remove = [regex]::Match($tree, '(?ms)^int ext4_ext_remove_space\(.*?^\}').Value
Require ($remove -match 'handle_t \*handle') 'Truncate must accept caller handle.'
Require (-not ($remove -match 'ext4_journal_stop|handle_t \*handle = NULL')) 'Truncate owns or drops caller transaction.'
Require ($xattr -match 'ext2_journal_dirty_metadata\(xattr_ref->IrpContext,') 'Xattr dirty does not carry owner.'
Require ($ea -match 'Status = Ext2JournalStart\(IrpContext, Vcb,') 'EA lacks checked transaction start.'
Require ($ea -match 'NTSTATUS StopStatus = Ext2JournalStop\(IrpContext, Vcb\)') 'EA stop failure is ignored.'
Require (-not ($create -match 'ext4_ext_tree_init\(IrpContext,\s*NULL')) 'Create dropped extent-root owning handle.'
Require ($create -match 'err = ext4_ext_tree_init\(IrpContext,\s*\(handle_t \*\)IrpContext->Handle') 'Create must check extent-root initialization.'

if (-not (Get-Command cl.exe -ErrorAction SilentlyContinue)) {
    throw 'Static metadata checks passed; runtime extraction tests require cl.exe in an MSVC developer shell.'
}
$truncate = [regex]::Match($tree, '(?ms)^int ext4_ext_truncate\(.*?^\}').Value
$dirty = [regex]::Match($indirect, '(?ms)^static NTSTATUS\r?\nExt2IndirectDirty\(.*?^\}').Value
$bread = [regex]::Match($bh, '(?ms)^struct buffer_head \*\r?\nextents_bread\(.*?^\}').Value
Require ($truncate -and $dirty -and $bread) 'Could not extract metadata functions.'
$harness = @'
#include <assert.h>
#include <stdio.h>
#include <stddef.h>
typedef int NTSTATUS;
typedef unsigned long sector_t;
typedef struct handle { int h_err; } handle_t;
typedef struct context { handle_t *Handle; } *PEXT2_IRP_CONTEXT;
struct inode { int unused; };
struct super_block { int unused; };
struct buffer_head { int unused; };
static void *expected_icb;
static handle_t *expected_handle;
static struct buffer_head *expected_bh;
static int remove_error, inode_error, inode_calls, dirty_error;
static int read_error, release_calls, allocation_error;
static struct buffer_head live_bh;
static int ext4_ext_remove_space(void *icb, handle_t *handle, struct inode *inode, unsigned long start) {
    assert(icb == expected_icb && handle == expected_handle && inode && start == 7);
    return remove_error;
}
static int ext4_mark_inode_dirty(void *icb, handle_t *handle, struct inode *inode) {
    assert(icb == expected_icb && handle == expected_handle && inode);
    inode_calls++;
    return inode_error;
}
static int ext2_journal_dirty_metadata(void *icb, struct buffer_head *bh) {
    assert(icb == expected_icb && bh == expected_bh);
    return dirty_error;
}
static NTSTATUS Ext2WinntError(int error) { return error ? error - 1000 : 0; }
static struct buffer_head *sb_getblk(struct super_block *sb, sector_t block) {
    assert(sb && block == 9);
    return allocation_error ? NULL : &live_bh;
}
static int bh_submit_read(struct buffer_head *bh) { assert(bh == &live_bh); return read_error; }
static void brelse(struct buffer_head *bh) { assert(bh == &live_bh); release_calls++; }
'@
$main = @'
int main(void) {
    handle_t handle = {0};
    struct context context = { &handle };
    struct inode inode = {0};
    struct super_block sb = {0};
    expected_icb = &context;
    expected_handle = &handle;
    expected_bh = &live_bh;
    assert(ext4_ext_truncate(&context, &handle, &inode, 7) == 0 && inode_calls == 1);
    remove_error = -5;
    assert(ext4_ext_truncate(&context, &handle, &inode, 7) == -5 && inode_calls == 1);
    remove_error = 0; inode_error = -12;
    assert(ext4_ext_truncate(&context, &handle, &inode, 7) == -12 && inode_calls == 2);
    assert(Ext2IndirectDirty(&context, &live_bh) == 0);
    dirty_error = -12;
    assert(Ext2IndirectDirty(&context, &live_bh) == -1012);
    assert(extents_bread(&sb, 9) == &live_bh && release_calls == 0);
    read_error = -5;
    assert(extents_bread(&sb, 9) == NULL && release_calls == 1);
    allocation_error = 1;
    assert(extents_bread(&sb, 9) == NULL && release_calls == 1);
    puts("metadata bypass contracts + 8 extracted-function cases passed");
    return 0;
}
'@
$tempRoot = [IO.Path]::GetTempPath()
Require (Test-Path -LiteralPath $tempRoot -PathType Container) 'Approved temporary root does not exist.'
$dir = Join-Path $tempRoot ('metadata-tests-' + [guid]::NewGuid().ToString('N'))
[IO.Directory]::CreateDirectory($dir) | Out-Null
try {
    $source = Join-Path $dir 'metadata_test.c'
    $exe = Join-Path $dir 'metadata_test.exe'
    [IO.File]::WriteAllText($source, ($harness + "`n" + $truncate + "`n" + $dirty + "`n" + $bread + "`n" + $main))
    & cl.exe /nologo /TC /W4 $source "/Fe:$exe" "/Fo:$dir/metadata_test.obj"
    if ($LASTEXITCODE -ne 0) { throw 'Metadata extraction compilation failed.' }
    & $exe
    if ($LASTEXITCODE -ne 0) { throw 'Metadata extraction test failed.' }
} finally {
    [IO.Directory]::Delete($dir, $true)
}
