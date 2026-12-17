<# Run from an MSVC developer command prompt. #>
$ErrorActionPreference = 'Stop'
if (-not (Get-Command cl.exe -ErrorAction SilentlyContinue)) {
    throw 'cl.exe not found. Run from an MSVC developer command prompt.'
}
$repo = Split-Path -Parent $PSScriptRoot
$header = [System.IO.File]::ReadAllText((Join-Path $repo 'Ext4Fsd\include\ext2fs.h'))
$source = [System.IO.File]::ReadAllText((Join-Path $repo 'Ext4Fsd\ext3\generic.c'))
$geometry = [regex]::Match($header, '(?ms)^static inline ULONG\r?\nExt2GroupBlockCount\(.*?^\}')
$freeEx = [regex]::Match($source, '(?ms)^NTSTATUS\r?\nExt2FreeBlockEx\(.*?^\}')
$free = [regex]::Match($source, '(?ms)^NTSTATUS\r?\nExt2FreeBlock\(.*?^\}')
if (-not $geometry.Success -or -not $freeEx.Success -or -not $free.Success) { throw 'Could not extract functions under test.' }
$dir = Join-Path ([System.IO.Path]::GetTempPath()) ('ext2-free-block-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $dir | Out-Null
try {
    Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'free_block_integration_test.c') -Destination $dir
    [System.IO.File]::WriteAllText((Join-Path $dir 'group_geometry_under_test.inc'), $geometry.Value, [System.Text.UTF8Encoding]::new($false))
    [System.IO.File]::WriteAllText((Join-Path $dir 'free_block_under_test.inc'), ($freeEx.Value + "`r`n`r`n" + $free.Value), [System.Text.UTF8Encoding]::new($false))
    Push-Location $dir
    try {
        & cl.exe /nologo /utf-8 /TC /W3 free_block_integration_test.c /Fe:free_block_integration_test.exe
        if ($LASTEXITCODE -ne 0) { throw 'Free-block simulation compilation failed.' }
        & .\free_block_integration_test.exe
        if ($LASTEXITCODE -ne 0) { throw 'Free-block simulation failed.' }
    } finally { Pop-Location }
} finally {
    Remove-Item -LiteralPath $dir -Recurse -Force
}
