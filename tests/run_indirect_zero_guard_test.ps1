$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent $PSScriptRoot
$indirect = [System.IO.File]::ReadAllText((Join-Path $repo 'Ext4Fsd\ext3\indirect.c'))
$fileinfo = [System.IO.File]::ReadAllText((Join-Path $repo 'Ext4Fsd\fileinfo.c'))
$patterns = @(
    @{ source = $indirect; pattern = '(?ms)^NTSTATUS\r?\nExt2TruncateIndirectFast\(.*?^\}' },
    @{ source = $fileinfo; pattern = '(?ms)^NTSTATUS\r?\nExt2TruncateFile\(.*?^\}' }
)
$bodies = foreach ($entry in $patterns) {
    $matches = [regex]::Matches($entry.source, $entry.pattern)
    if ($matches.Count -ne 1) { throw "Function extraction failed: $($entry.pattern)" }
    $matches[0].Value
}
if (-not (Get-Command cl.exe -ErrorAction SilentlyContinue)) {
    throw 'cl.exe not found. Run from an MSVC developer command prompt.'
}
$dir = Join-Path ([System.IO.Path]::GetTempPath()) ('ext2-indirect-guard-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $dir | Out-Null
try {
    Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'indirect_zero_guard_test.c') -Destination $dir
    [System.IO.File]::WriteAllText((Join-Path $dir 'indirect_zero_guard_under_test.inc'), ($bodies -join "`r`n`r`n"))
    Push-Location $dir
    try {
        & cl.exe /nologo /TC /W3 indirect_zero_guard_test.c /Fe:indirect_zero_guard_test.exe
        if ($LASTEXITCODE -ne 0) { throw 'Indirect zero truncate guard test compilation failed.' }
        & .\indirect_zero_guard_test.exe
        if ($LASTEXITCODE -ne 0) { throw 'Indirect zero truncate guard test failed.' }
    } finally { Pop-Location }
} finally { Remove-Item -LiteralPath $dir -Recurse -Force }
