$ErrorActionPreference = 'Stop'
if (-not (Get-Command cl.exe -ErrorAction SilentlyContinue)) {
    throw 'cl.exe not found. Run from an MSVC developer command prompt.'
}
$repo = Split-Path -Parent $PSScriptRoot
$source = [IO.File]::ReadAllText((Join-Path $repo 'Ext4Fsd\fsctl.c'))
$write = [regex]::Match($source, '(?ms)^NTSTATUS\r?\nExt2WriteSymlink\s*\(.*?^\}')
$set = [regex]::Match($source, '(?ms)^NTSTATUS\r?\nExt2SetReparsePoint\s*\(.*?^\}')
if (-not $write.Success -or -not $set.Success -or
    $set.Value -notmatch '(?s)Status = Ext2TruncateFile\(IrpContext, Vcb, Mcb, &zero\);\s*\}\s*if \(!NT_SUCCESS\(Status\)\)\s*__leave;') {
    throw 'Symlink writer extraction or reparse truncate failure guard failed.'
}
$tempRoot = [IO.Path]::GetTempPath()
if (-not (Test-Path -LiteralPath $tempRoot -PathType Container)) { throw 'Temporary directory does not exist.' }
$dir = Join-Path $tempRoot ('ext2-symlink-guard-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $dir | Out-Null
try {
    Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'symlink_truncate_guard_test.c') -Destination $dir
    [IO.File]::WriteAllText((Join-Path $dir 'symlink_truncate_under_test.inc'), $write.Value,
                            [Text.UTF8Encoding]::new($false))
    Push-Location $dir
    try {
        & cl.exe /nologo /TC /W4 /WX symlink_truncate_guard_test.c /Fe:symlink_truncate_guard_test.exe
        if ($LASTEXITCODE -ne 0) { throw 'Symlink guard test compilation failed.' }
        & .\symlink_truncate_guard_test.exe
        if ($LASTEXITCODE -ne 0) { throw 'Symlink guard test failed.' }
    } finally { Pop-Location }
} finally { Remove-Item -LiteralPath $dir -Recurse -Force }
