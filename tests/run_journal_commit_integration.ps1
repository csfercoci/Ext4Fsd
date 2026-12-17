<# Run from an MSVC developer command prompt; extracts production C bodies. #>
$ErrorActionPreference = 'Stop'
if (-not (Get-Command cl.exe -ErrorAction SilentlyContinue)) {
    throw 'cl.exe not found. Run from an MSVC developer command prompt.'
}
$repo = Split-Path -Parent $PSScriptRoot
$writer = [System.IO.File]::ReadAllText((Join-Path $repo 'Ext4Fsd\ext4\ext4_jbd2.c'))
$reader = [System.IO.File]::ReadAllText((Join-Path $repo 'Ext4Fsd\jbd2\recovery.c'))
$journal = [System.IO.File]::ReadAllText((Join-Path $repo 'Ext4Fsd\jbd2\journal.c'))
$tagBytes = [regex]::Match($journal, '(?ms)^size_t journal_tag_bytes\(.*?^\}')
if (-not $tagBytes.Success) { throw 'Could not extract journal_tag_bytes.' }
$functions = foreach ($name in @('journal_write_block_tag', 'journal_descriptor_block_csum_set', 'journal_commit_block_csum_set', 'journal_snapshot_superseded', 'journal_commit_sync')) {
    $match = [regex]::Match($writer, ('(?ms)^static (?:void|int)\s+' + $name + '\(.*?^\}'))
    if (-not $match.Success) { throw "Could not extract $name." }
    $match.Value
}
$counter = [regex]::Match($reader, '(?ms)^static int count_tags\(.*?^\}')
if (-not $counter.Success) { throw 'Could not extract count_tags.' }
$context = [regex]::Match($writer, '(?ms)^struct journal_commit_ctx \{.*?^\};')
if (-not $context.Success) { throw 'Could not extract journal_commit_ctx.' }
$tempRoot = [System.IO.Path]::GetTempPath()
if (-not (Test-Path -LiteralPath $tempRoot -PathType Container)) { $tempRoot = [System.IO.Path]::GetTempPath() }
$dir = Join-Path $tempRoot ('ext2fsd-journal-commit-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $dir | Out-Null
try {
    Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'journal_commit_integration_test.c') -Destination $dir
    [System.IO.File]::WriteAllText((Join-Path $dir 'journal_commit_under_test.inc'),
        ((@($tagBytes.Value, $context.Value) + $functions + $counter.Value) -join "`r`n`r`n"), [System.Text.UTF8Encoding]::new($false))
    Push-Location $dir
    try {
        & cl.exe /nologo /utf-8 /TC /W3 journal_commit_integration_test.c /Fe:journal_commit_integration_test.exe
        if ($LASTEXITCODE -ne 0) { throw 'Journal commit simulation compilation failed.' }
        & .\journal_commit_integration_test.exe
        if ($LASTEXITCODE -ne 0) { throw 'Journal commit simulation failed.' }
    } finally { Pop-Location }
} finally { Remove-Item -LiteralPath $dir -Recurse -Force }
