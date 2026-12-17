$ErrorActionPreference = 'Stop'
if (-not (Get-Command cl.exe -ErrorAction SilentlyContinue)) {
    throw 'cl.exe not found. Run from an MSVC developer command prompt.'
}
$repo = Split-Path -Parent $PSScriptRoot
$source = [IO.File]::ReadAllText((Join-Path $repo 'Ext4Fsd\ext3\recover.c'))
$functions = foreach ($name in @('Ext2JournalStart', 'Ext2JournalStop', 'Ext2JournalNestedStart')) {
    $match = [regex]::Match($source, ('(?ms)^NTSTATUS\r?\n' + $name + '\(.*?^\}'))
    if (-not $match.Success) { throw "Could not extract $name." }
    $match.Value
}
$tempRoot = [IO.Path]::GetTempPath()
if (-not (Test-Path -LiteralPath $tempRoot -PathType Container)) {
    throw 'Temporary directory does not exist.'
}
$dir = Join-Path $tempRoot ('ext2fsd-journal-request-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $dir | Out-Null
try {
    Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'journal_request_regression_test.c') -Destination $dir
    [IO.File]::WriteAllText((Join-Path $dir 'journal_request_under_test.inc'),
                            ($functions -join "`r`n`r`n"), [Text.UTF8Encoding]::new($false))
    Push-Location $dir
    try {
        & cl.exe /nologo /utf-8 /TC /W4 /WX journal_request_regression_test.c /Fe:journal_request_regression_test.exe
        if ($LASTEXITCODE -ne 0) { throw 'Journal request regression compilation failed.' }
        & .\journal_request_regression_test.exe
        if ($LASTEXITCODE -ne 0) { throw 'Journal request regression failed.' }
    } finally { Pop-Location }
} finally {
    Remove-Item -LiteralPath $dir -Recurse -Force
}
