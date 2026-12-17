<# Host simulation uses the actual extracted save function, not a kernel or disk. #>
$ErrorActionPreference = 'Stop'
if (-not (Get-Command cl.exe -ErrorAction SilentlyContinue)) {
    throw 'cl.exe not found. Run from an MSVC developer command prompt.'
}
$repo = Split-Path -Parent $PSScriptRoot
$source = [System.IO.File]::ReadAllText((Join-Path $repo 'Ext4Fsd\ext3\generic.c'))
$match = [regex]::Match($source, '(?ms)^BOOLEAN\r?\nExt2SaveInodeXattr\(.*?^\}')
if (-not $match.Success) { throw 'Could not extract Ext2SaveInodeXattr.' }
$aclEncode = [regex]::Match($source, '(?m)^\s*dst->i_file_acl_lo = \(__u32\)src->i_file_acl;\r?\n\s*dst->osd2\.linux2\.l_i_file_acl_high[^\r\n]*;')
if (-not $aclEncode.Success) { throw 'Could not extract inode xattr block encoding.' }
$xattr = [System.IO.File]::ReadAllText((Join-Path $repo 'Ext4Fsd\ext4\ext4_xattr.c'))
$freeBlock = [regex]::Match($xattr, '(?ms)^static int ext4_free_blocks\(.*?^\}')
if (-not $freeBlock.Success) { throw 'Could not extract xattr block free helper.' }
$writer = [regex]::Match($xattr, '(?ms)^static int ext4_xattr_write_to_disk\(.*?^\}')
$fetch = [regex]::Match($xattr, '(?ms)^static int ext4_xattr_fetch\(.*?^\}')
$check = [regex]::Match($xattr, '(?ms)^static int ext4_xattr_check_block\(.*?^\}')
$put = [regex]::Match($xattr, '(?ms)^int ext4_fs_put_xattr_ref\(.*?^\}')
$compare = [regex]::Match($xattr, '(?ms)^static int ext4_xattr_item_cmp\(.*?^\}')
$setter = [regex]::Match($xattr, '(?ms)^int ext4_fs_set_xattr\(.*?^\}')
if (-not $compare.Success -or -not $setter.Success) { throw 'Could not extract xattr comparator and setter.' }
$csumSource = [System.IO.File]::ReadAllText((Join-Path $repo 'Ext4Fsd\ext4\ext4_csum.c'))
$blockCsum = [regex]::Match($csumSource, '(?ms)^static __le32 ext4_xattr_block_csum\(.*?^\}')
$blockVerify = [regex]::Match($csumSource, '(?ms)^int ext4_xattr_block_csum_verify\(.*?^\}')
$blockSet = [regex]::Match($csumSource, '(?ms)^void ext4_xattr_block_csum_set\(.*?^\}')
if (-not $blockCsum.Success -or -not $blockVerify.Success -or -not $blockSet.Success) {
    throw 'Could not extract external xattr checksum functions.'
}
if (-not $fetch.Success -or -not $put.Success -or -not $check.Success) {
    throw 'Could not extract xattr functions.'
}
if (-not $writer.Success -or $writer.Value -match 'refs \? -EOPNOTSUPP') {
    throw 'Shared block rejection still present; copy-on-write expected.'
}
if ($writer.Value -notmatch 'block_refs - 1') {
    throw 'Shared block refcount decrement missing from writer.'
}
if ($writer.Value.IndexOf('ext4_xattr_check_block') -lt 0 -or
    $writer.Value.IndexOf('ext4_xattr_check_block') -gt $writer.Value.IndexOf('memset(ibody_header')) {
    throw 'External block validation must precede inode mutation.'
}
$tempRoot = [System.IO.Path]::GetTempPath()
$dir = Join-Path $tempRoot ('ext2fsd-xattr-regression-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $dir | Out-Null
try {
    Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'xattr_inode_regression_test.c') -Destination $dir
    Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'xattr_write_regression_test.c') -Destination $dir
    Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'xattr_checksum_test.c') -Destination $dir
    Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'xattr_block_address_test.c') -Destination $dir
    Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'xattr_empty_test.c') -Destination $dir
    [System.IO.File]::WriteAllText((Join-Path $dir 'xattr_inode_under_test.inc'), $match.Value,
        [System.Text.UTF8Encoding]::new($false))
    [System.IO.File]::WriteAllText((Join-Path $dir 'xattr_write_under_test.inc'),
        ($check.Value + "`n" + $fetch.Value + "`n" + $writer.Value + "`n" + $put.Value), [System.Text.UTF8Encoding]::new($false))
    [System.IO.File]::WriteAllText((Join-Path $dir 'xattr_checksum_under_test.inc'),
        ($blockCsum.Value + "`n" + $blockVerify.Value + "`n" + $blockSet.Value), [System.Text.UTF8Encoding]::new($false))
    [System.IO.File]::WriteAllText((Join-Path $dir 'xattr_block_address_under_test.inc'),
        ("static void encode(struct raw_inode *dst, struct inode *src) {`n" + $aclEncode.Value + "`n}`n" + $freeBlock.Value), [System.Text.UTF8Encoding]::new($false))
    [System.IO.File]::WriteAllText((Join-Path $dir 'xattr_empty_under_test.inc'),
        ($compare.Value + "`n" + $setter.Value), [System.Text.UTF8Encoding]::new($false))
    Push-Location $dir
    try {
        & cl.exe /nologo /utf-8 /TC /W4 xattr_inode_regression_test.c /Fe:xattr_inode_regression_test.exe
        if ($LASTEXITCODE -ne 0) { throw 'Xattr regression test compilation failed.' }
        & .\xattr_inode_regression_test.exe
        if ($LASTEXITCODE -ne 0) { throw 'Xattr regression test failed.' }
        & cl.exe /nologo /utf-8 /TC /W4 xattr_write_regression_test.c /Fe:xattr_write_regression_test.exe
        if ($LASTEXITCODE -ne 0) { throw 'Xattr writer test compilation failed.' }
        & .\xattr_write_regression_test.exe
        if ($LASTEXITCODE -ne 0) { throw 'Xattr writer test failed.' }
        & cl.exe /nologo /utf-8 /TC /W4 xattr_checksum_test.c /Fe:xattr_checksum_test.exe
        if ($LASTEXITCODE -ne 0) { throw 'Xattr checksum test compilation failed.' }
        & .\xattr_checksum_test.exe
        if ($LASTEXITCODE -ne 0) { throw 'Xattr checksum test failed.' }
        & cl.exe /nologo /utf-8 /TC /W4 xattr_block_address_test.c /Fe:xattr_block_address_test.exe
        if ($LASTEXITCODE -ne 0) { throw 'Xattr address test compilation failed.' }
        & .\xattr_block_address_test.exe
        if ($LASTEXITCODE -ne 0) { throw 'Xattr address test failed.' }
        & cl.exe /nologo /utf-8 /TC /W4 xattr_empty_test.c /Fe:xattr_empty_test.exe
        if ($LASTEXITCODE -ne 0) { throw 'Xattr empty value test compilation failed.' }
        & .\xattr_empty_test.exe
        if ($LASTEXITCODE -ne 0) { throw 'Xattr empty value test failed.' }
    } finally { Pop-Location }
} finally {
    Remove-Item -LiteralPath $dir -Recurse -Force
}
