<# Extracts the real Ext2JournalAbortStatus / Ext2JournalAborted probes. #>
$ErrorActionPreference = 'Stop'
if (-not (Get-Command cl.exe -ErrorAction SilentlyContinue)) { throw 'Run from an MSVC developer prompt.' }
$repo = Split-Path -Parent $PSScriptRoot
$source = [System.IO.File]::ReadAllText((Join-Path $repo 'Ext4Fsd\ext4\ext4_jbd2.c'))
$parts = @()
foreach ($entry in @(@('Ext2JournalAbortStatus', 'NTSTATUS'), @('Ext2JournalAborted', 'BOOLEAN'))) {
    $match = [regex]::Match($source, ('(?ms)^' + $entry[1] + '\r?\n' + $entry[0] + '\s*\(.*?^\}'))
    if (-not $match.Success) { throw "Cannot extract $($entry[0])" }
    $parts += $match.Value
}
$dir = Join-Path ([System.IO.Path]::GetTempPath()) ('ext4-abort-status-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $dir | Out-Null
try {
    Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'abort_status_test.c') -Destination $dir
    [System.IO.File]::WriteAllText((Join-Path $dir 'abort_status_under_test.inc'), ($parts -join "`r`n`r`n"), [System.Text.UTF8Encoding]::new($false))
    Push-Location $dir
    try {
        & cl.exe /nologo /TC /W4 /WX abort_status_test.c /Fe:abort_status_test.exe
        if ($LASTEXITCODE -ne 0) { throw 'Abort status test compile failed.' }
        & .\abort_status_test.exe
        if ($LASTEXITCODE -ne 0) { throw 'Abort status test failed.' }
    } finally { Pop-Location }
} finally { Remove-Item -LiteralPath $dir -Recurse -Force }
