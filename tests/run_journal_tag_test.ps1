<# Run from an MSVC developer command prompt. #>
$ErrorActionPreference = 'Stop'
if (-not (Get-Command cl.exe -ErrorAction SilentlyContinue)) {
    throw 'cl.exe not found. Run from an MSVC developer command prompt.'
}
$repo = Split-Path -Parent $PSScriptRoot
$source = [System.IO.File]::ReadAllText((Join-Path $repo 'Ext4Fsd\jbd2\recovery.c'))
$journal = [System.IO.File]::ReadAllText((Join-Path $repo 'Ext4Fsd\jbd2\journal.c'))
$tagBytes = [regex]::Match($journal, '(?ms)^size_t journal_tag_bytes\(.*?^\}')
if (-not $tagBytes.Success) { throw 'Could not extract journal_tag_bytes.' }
$match = [regex]::Match($source, '(?ms)^static int count_tags\(.*?^\}')
if (-not $match.Success) { throw 'Could not extract count_tags from recovery.c.' }
$tempRoot = [System.IO.Path]::GetTempPath()
if (-not (Test-Path -LiteralPath $tempRoot -PathType Container)) {
    $tempRoot = [System.IO.Path]::GetTempPath()
}
$dir = Join-Path $tempRoot ('ext2fsd-journal-tags-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $dir | Out-Null
try {
    Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'journal_tag_test.c') -Destination $dir
    [System.IO.File]::WriteAllText((Join-Path $dir 'journal_tag_under_test.inc'),
        ($tagBytes.Value + "`r`n`r`n" + $match.Value), [System.Text.UTF8Encoding]::new($false))
    Push-Location $dir
    try {
        & cl.exe /nologo /utf-8 /TC /W3 journal_tag_test.c /Fe:journal_tag_test.exe
        if ($LASTEXITCODE -ne 0) { throw 'Journal tag test compilation failed.' }
        & .\journal_tag_test.exe
        if ($LASTEXITCODE -ne 0) { throw 'Journal tag test failed.' }
    } finally { Pop-Location }
} finally {
    Remove-Item -LiteralPath $dir -Recurse -Force
}
