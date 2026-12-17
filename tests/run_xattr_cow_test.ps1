<# Host simulation of the extracted external-xattr copy-on-write writer. #>
$ErrorActionPreference = 'Stop'
if (-not (Get-Command cl.exe -ErrorAction SilentlyContinue)) {
    throw 'cl.exe not found. Run from an MSVC developer command prompt.'
}
$repo = Split-Path -Parent $PSScriptRoot
$xattr = [System.IO.File]::ReadAllText((Join-Path $repo 'Ext4Fsd\ext4\ext4_xattr.c'))
$validate = [regex]::Match($xattr, '(?ms)^static int ext4_xattr_validate_entries\(.*?^\}')
$check = [regex]::Match($xattr, '(?ms)^static int ext4_xattr_check_block\(.*?^\}')
$setHeader = [regex]::Match($xattr, '(?ms)^static void ext4_xattr_set_block_header\(.*?^\}')
$setInodeEntry = [regex]::Match($xattr, '(?ms)^static void\s+ext4_xattr_set_inode_entry\(.*?^\}')
$setBlockEntry = [regex]::Match($xattr, '(?ms)^static void ext4_xattr_set_block_entry\(.*?^\}')
$hash = [regex]::Match($xattr, '(?ms)^static void ext4_xattr_compute_hash\(.*?^\}')
$rehash = [regex]::Match($xattr, '(?ms)^static void ext4_xattr_rehash\(.*?^\}')
$lock = [regex]::Match($xattr, '(?ms)^static struct mutex \*\s+ext4_xattr_block_lock\(.*?^\}')
$unlock = [regex]::Match($xattr, '(?ms)^static void ext4_xattr_block_unlock\(.*?^\}')
$writer = [regex]::Match($xattr, '(?ms)^static int ext4_xattr_write_to_disk\(.*?^\}')
$put = [regex]::Match($xattr, '(?ms)^int ext4_fs_put_xattr_ref\(.*?^\}')
$csumSource = [System.IO.File]::ReadAllText((Join-Path $repo 'Ext4Fsd\ext4\ext4_csum.c'))
$blockCsum = [regex]::Match($csumSource, '(?ms)^static __le32 ext4_xattr_block_csum\(.*?^\}')
$blockVerify = [regex]::Match($csumSource, '(?ms)^int ext4_xattr_block_csum_verify\(.*?^\}')
$blockSet = [regex]::Match($csumSource, '(?ms)^void ext4_xattr_block_csum_set\(.*?^\}')
foreach ($m in @($validate, $check, $setHeader, $setInodeEntry, $setBlockEntry,
                 $hash, $rehash, $lock, $unlock, $writer, $put, $blockCsum, $blockVerify, $blockSet)) {
    if (-not $m.Success) { throw 'Could not extract xattr COW dependency.' }
}
if ($writer.Value -match 'refs \? -EOPNOTSUPP') {
    throw 'Shared block rejection still present; copy-on-write expected.'
}
if ($writer.Value -notmatch 'block_refs - 1') {
    throw 'Shared block refcount decrement missing from writer.'
}
if ($writer.Value.IndexOf('ext4_xattr_check_block') -lt 0 -or
    $writer.Value.IndexOf('ext4_xattr_check_block') -gt $writer.Value.IndexOf('memset(ibody_header')) {
    throw 'External block validation must precede inode mutation.'
}
if ($writer.Value.IndexOf('ext4_new_meta_blocks') -lt 0 -or
    $writer.Value.IndexOf('ext4_new_meta_blocks') -gt $writer.Value.IndexOf('i_file_acl = new_block')) {
    throw 'COW allocation must precede the inode block pointer update.'
}
$tempRoot = [System.IO.Path]::GetTempPath()
$dir = Join-Path $tempRoot ('ext2fsd-xattr-cow-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $dir | Out-Null
try {
    Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'xattr_cow_test.c') -Destination $dir
    [System.IO.File]::WriteAllText((Join-Path $dir 'xattr_cow_under_test.inc'),
        ($blockCsum.Value + "`n" + $blockVerify.Value + "`n" + $blockSet.Value + "`n" +
         $validate.Value + "`n" + $check.Value + "`n" +
         $setHeader.Value + "`n" + $setInodeEntry.Value + "`n" + $setBlockEntry.Value + "`n" +
         $hash.Value + "`n" + $rehash.Value + "`n" +
         $lock.Value + "`n" + $unlock.Value + "`n" +
         $writer.Value + "`n" + $put.Value), [System.Text.UTF8Encoding]::new($false))
    Push-Location $dir
    try {
        & cl.exe /nologo /utf-8 /TC /W4 xattr_cow_test.c /Fe:xattr_cow_test.exe
        if ($LASTEXITCODE -ne 0) { throw 'Xattr COW test compilation failed.' }
        & .\xattr_cow_test.exe
        if ($LASTEXITCODE -ne 0) { throw 'Xattr COW test failed.' }
    } finally { Pop-Location }
} finally {
    Remove-Item -LiteralPath $dir -Recurse -Force
}
