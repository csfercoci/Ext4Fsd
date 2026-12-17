<# Extract and test the actual xattr table validator in a temporary directory. #>
$ErrorActionPreference = 'Stop'
if (-not (Get-Command cl.exe -ErrorAction SilentlyContinue)) { throw 'cl.exe not found.' }
$repo = Split-Path -Parent $PSScriptRoot
$source = [System.IO.File]::ReadAllText((Join-Path $repo 'Ext4Fsd\ext4\ext4_xattr.c'))
$match = [regex]::Match($source, '(?ms)^static int ext4_xattr_validate_entries\(.*?^\}')
if (-not $match.Success) { throw 'Could not extract xattr validator.' }
$dir = Join-Path ([System.IO.Path]::GetTempPath()) ('ext4-xattr-parser-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $dir | Out-Null
try {
    Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'xattr_parser_test.c') -Destination $dir
    [System.IO.File]::WriteAllText((Join-Path $dir 'xattr_parser_under_test.inc'), $match.Value, [System.Text.UTF8Encoding]::new($false))
    Push-Location $dir
    try {
        & cl.exe /nologo /TC /W4 xattr_parser_test.c /Fe:xattr_parser_test.exe
        if ($LASTEXITCODE -ne 0) { throw 'Parser test compilation failed.' }
        & .\xattr_parser_test.exe
        if ($LASTEXITCODE -ne 0) { throw 'Parser test failed.' }
    } finally { Pop-Location }
} finally { Remove-Item -LiteralPath $dir -Recurse -Force }
