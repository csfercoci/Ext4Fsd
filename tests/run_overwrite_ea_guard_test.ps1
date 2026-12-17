$ErrorActionPreference = 'Stop'
if (-not (Get-Command cl.exe -ErrorAction SilentlyContinue)) {
    throw 'cl.exe not found. Run from an MSVC developer command prompt.'
}
$repo = Split-Path -Parent $PSScriptRoot
$source = [IO.File]::ReadAllText((Join-Path $repo 'Ext4Fsd/create.c'))
$matches = [regex]::Matches($source, '(?ms)^NTSTATUS\r?\nExt2SupersedeOrOverWriteFile\(.*?^\}')
if ($matches.Count -ne 1) { throw 'Could not uniquely extract overwrite function.' }
$root = [IO.Path]::GetTempPath()
if (-not (Test-Path -LiteralPath $root -PathType Container)) { throw 'Temporary directory not found.' }
$dir = Join-Path $root ('ext2-overwrite-ea-' + [guid]::NewGuid().ToString('N'))
[IO.Directory]::CreateDirectory($dir) | Out-Null
try {
    Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'overwrite_ea_guard_test.c') -Destination $dir
    [IO.File]::WriteAllText((Join-Path $dir 'overwrite_ea_under_test.inc'), $matches[0].Value)
    Push-Location $dir
    try {
        & cl.exe /nologo /TC /W4 /WX overwrite_ea_guard_test.c /Fe:overwrite_ea_guard_test.exe
        if ($LASTEXITCODE -ne 0) { throw 'Overwrite EA guard test compilation failed.' }
        & .\overwrite_ea_guard_test.exe
        if ($LASTEXITCODE -ne 0) { throw 'Overwrite EA guard test failed.' }
    } finally { Pop-Location }
} finally {
    [IO.Directory]::Delete($dir, $true)
}
