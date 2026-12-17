<# Run from an MSVC developer command prompt. #>
$ErrorActionPreference = 'Stop'
if (-not (Get-Command cl.exe -ErrorAction SilentlyContinue)) {
    throw 'cl.exe not found. Run from an MSVC developer command prompt.'
}
$repo = Split-Path -Parent $PSScriptRoot
$source = [System.IO.File]::ReadAllText((Join-Path $repo 'Ext4Fsd\include\ext2fs.h'))
$match = [regex]::Match($source, '(?ms)^static inline ULONG\r?\nExt2GroupBlockCount\(.*?^\}')
if (-not $match.Success) { throw 'Could not extract Ext2GroupBlockCount.' }
$dir = Join-Path ([System.IO.Path]::GetTempPath()) ('ext2-group-geometry-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $dir | Out-Null
try {
    Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'group_geometry_test.c') -Destination $dir
    [System.IO.File]::WriteAllText((Join-Path $dir 'group_geometry_under_test.inc'),
        $match.Value, [System.Text.UTF8Encoding]::new($false))
    Push-Location $dir
    try {
        & cl.exe /nologo /utf-8 /TC /W3 group_geometry_test.c /Fe:group_geometry_test.exe
        if ($LASTEXITCODE -ne 0) { throw 'Group geometry test compilation failed.' }
        & .\group_geometry_test.exe
        if ($LASTEXITCODE -ne 0) { throw 'Group geometry test failed.' }
    } finally { Pop-Location }
} finally {
    Remove-Item -LiteralPath $dir -Recurse -Force
}
