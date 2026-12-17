$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent $PSScriptRoot
$src = [IO.File]::ReadAllText((Join-Path $repo 'Ext4Fsd/ext3/indirect.c'))
$patterns = @(
    '(?ms)^BOOLEAN\r?\nExt2IsBlockEmpty\(.*?^\}',
    '(?ms)^static NTSTATUS\r?\nExt2TruncateBlockInternal\(.*?^\}',
    '(?ms)^NTSTATUS\r?\nExt2TruncateBlock\(.*?^\}'
)
$bodies = foreach ($pattern in $patterns) {
    $matches = [regex]::Matches($src, $pattern)
    if ($matches.Count -ne 1) { throw 'Could not uniquely extract indirect function.' }
    $matches[0].Value
}
$root = [IO.Path]::GetTempPath()
if (-not (Test-Path -LiteralPath $root -PathType Container)) { throw 'Temporary directory not found.' }
$dir = Join-Path $root ('ext2-indirect-' + [guid]::NewGuid().ToString('N'))
[IO.Directory]::CreateDirectory($dir) | Out-Null
try {
    Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'indirect_truncate_guard_test.c') -Destination $dir
    [IO.File]::WriteAllText((Join-Path $dir 'indirect_under_test.inc'), ($bodies -join "`n`n"))
    if (-not (Get-Command cl.exe -ErrorAction SilentlyContinue)) {
        throw 'cl.exe not found. Run from an MSVC developer command prompt.'
    }
    Push-Location $dir
    try {
        & cl.exe /nologo /TC /W4 /WX indirect_truncate_guard_test.c /Fe:indirect_test.exe
        if ($LASTEXITCODE -ne 0) { throw 'Indirect truncate guard test compilation failed.' }
        & .\indirect_test.exe
        if ($LASTEXITCODE -ne 0) { throw 'Indirect truncate guard test failed.' }
    } finally { Pop-Location }
} finally {
    for ($attempt = 1; $attempt -le 5; $attempt++) {
        try {
            [IO.Directory]::Delete($dir, $true)
            break
        } catch {
            if ($attempt -eq 5) { Write-Warning "Could not remove temporary directory '$dir': $_" }
            else { Start-Sleep -Milliseconds 300 }
        }
    }
}
