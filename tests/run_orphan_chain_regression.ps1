<# Run from an MSVC developer command prompt. The normal regression fails until
   the runtime orphan-chain bug is fixed; -ExpectKnownBug proves reproduction. #>
param([switch]$ExpectKnownBug)
$ErrorActionPreference = 'Stop'
if (-not (Get-Command cl.exe -ErrorAction SilentlyContinue)) {
    throw 'cl.exe not found. Run from an MSVC developer command prompt.'
}
$repo = Split-Path -Parent $PSScriptRoot
$source = [System.IO.File]::ReadAllText((Join-Path $repo 'Ext4Fsd\ext3\recover.c'))
$generic = [System.IO.File]::ReadAllText((Join-Path $repo 'Ext4Fsd\ext3\generic.c'))
$functions = foreach ($name in @('Ext2GetOrphanState', 'Ext2ReconcileOrphanInode',
        'Ext2PublishOrphanState', 'Ext2OrphanAddLocked', 'Ext2OrphanDelLocked',
        'Ext2OrphanAdd', 'Ext2OrphanDel')) {
    $text = if ($name -in @('Ext2GetOrphanState', 'Ext2ReconcileOrphanInode')) { $generic } else { $source }
    $match = [regex]::Match($text, ('(?ms)^(?:static )?(?:NTSTATUS|BOOLEAN|VOID)\r?\n' + $name + '\(.*?^\}'))
    if (-not $match.Success) { throw "Could not extract $name from recover.c." }
    $match.Value
}
$dir = Join-Path ([System.IO.Path]::GetTempPath()) ('ext2-orphan-chain-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $dir | Out-Null
try {
    Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'orphan_chain_regression_test.c') -Destination $dir
    [System.IO.File]::WriteAllText((Join-Path $dir 'orphan_chain_under_test.inc'),
        ($functions -join "`r`n`r`n"), [System.Text.UTF8Encoding]::new($false))
    Push-Location $dir
    try {
        & cl.exe /nologo /utf-8 /TC /W3 orphan_chain_regression_test.c /Fe:orphan_chain_regression_test.exe
        if ($LASTEXITCODE -ne 0) { throw 'Orphan regression compilation failed.' }
        if ($ExpectKnownBug) { & .\orphan_chain_regression_test.exe --expect-known-bug }
        else { & .\orphan_chain_regression_test.exe }
        if ($LASTEXITCODE -ne 0) { throw 'Orphan chain regression failed.' }
    } finally { Pop-Location }
} finally {
    Remove-Item -LiteralPath $dir -Recurse -Force
}
