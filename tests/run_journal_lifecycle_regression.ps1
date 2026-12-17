$ErrorActionPreference = 'Stop'
if (-not (Get-Command cl.exe -ErrorAction SilentlyContinue)) { throw 'Run from an MSVC developer prompt.' }
$repo = Split-Path -Parent $PSScriptRoot
$source = [System.IO.File]::ReadAllText((Join-Path $repo 'Ext4Fsd\ext4\ext4_jbd2.c'))
$parts = @()
$parts += [regex]::Match($source, '(?ms)^struct ext2_pending_free \{.*?^\};').Value
$parts += [regex]::Match($source, '(?ms)^struct ext4_force_waiter \{.*?^\};').Value
foreach ($name in @('ext2_journal_pending_free', 'ext2_journal_mask_pending_frees', 'ext2_journal_release_pending_frees', 'ext4_notify_cohort_locked', 'ext2_journal_close_admission', 'Ext2JournalRundown', 'Ext2JournalRundownBounded', 'ext4_handle_user_release', 'ext4_close_admission_locked', 'ext4_target_durable_locked', 'Ext2FinishPendingJournalHandle')) {
    $match = [regex]::Match($source, ('(?ms)^(?:static )?(?:int|void|VOID|LONG64|BOOLEAN)\s+' + $name + '\(.*?^\}'))
    if (-not $match.Success) { throw "Cannot extract $name" }
    $parts += $match.Value
}
$parent = [System.IO.Path]::GetTempPath()
if (-not (Test-Path -LiteralPath $parent -PathType Container)) { throw 'Temp parent unavailable.' }
$dir = Join-Path $parent ('ext4fsd-journal-lifecycle-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $dir | Out-Null
try {
    Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'journal_lifecycle_regression_test.c') -Destination $dir
    [System.IO.File]::WriteAllText((Join-Path $dir 'journal_lifecycle_under_test.inc'), ($parts -join "`r`n`r`n"))
    Push-Location $dir
    try {
        & cl.exe /nologo /TC /W4 /WX journal_lifecycle_regression_test.c /Fe:journal_lifecycle_regression_test.exe
        if ($LASTEXITCODE -ne 0) { throw 'Lifecycle test compile failed.' }
        & .\journal_lifecycle_regression_test.exe
        if ($LASTEXITCODE -ne 0) { throw 'Lifecycle test failed.' }
    } finally { Pop-Location }
} finally { Remove-Item -LiteralPath $dir -Recurse -Force }
