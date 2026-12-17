$ErrorActionPreference = 'Stop'
if (-not (Get-Command cl.exe -ErrorAction SilentlyContinue)) {
    throw 'cl.exe not found. Run from an MSVC developer command prompt.'
}
$repo = Split-Path -Parent $PSScriptRoot
$source = [System.IO.File]::ReadAllText((Join-Path $repo 'Ext4Fsd\ext3\generic.c'))
$match = [regex]::Match($source, '(?ms)^NTSTATUS\r?\nExt2FlushVcb\s*\(.*?^\}')
if (-not $match.Success) { throw 'Could not extract Ext2FlushVcb.' }
$root = [System.IO.Path]::GetTempPath()
if (-not (Test-Path -LiteralPath $root -PathType Container)) { throw 'TEMP root does not exist.' }
$dir = Join-Path $root ('ext2-volume-guard-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $dir | Out-Null
try {
    Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'volume_flush_guard_test.c') -Destination $dir
    [System.IO.File]::WriteAllText((Join-Path $dir 'volume_flush_guard_under_test.inc'),
        $match.Value, [System.Text.UTF8Encoding]::new($false))
    Push-Location $dir
    try {
        & cl.exe /nologo /TC /W4 /WX volume_flush_guard_test.c /Fe:volume_flush_guard_test.exe
        if ($LASTEXITCODE -ne 0) { throw 'Volume flush guard compilation failed.' }
        & .\volume_flush_guard_test.exe
        if ($LASTEXITCODE -ne 0) { throw 'Volume flush guard test failed.' }
    } finally { Pop-Location }
} finally {
    Remove-Item -LiteralPath $dir -Recurse -Force
}
