<# Run from an MSVC developer command prompt. #>
$ErrorActionPreference = 'Stop'
if (-not (Get-Command cl.exe -ErrorAction SilentlyContinue)) {
    throw 'cl.exe not found. Run from an MSVC developer command prompt.'
}

$repo = Split-Path -Parent $PSScriptRoot
$source = [System.IO.File]::ReadAllText((Join-Path $repo 'Ext4Fsd\ext3\generic.c'))
$bufferFunctions = foreach ($name in @('Ext2LoadBuffer', 'Ext2ZeroBuffer', 'Ext2SaveBuffer')) {
    $match = [regex]::Match($source, ('(?ms)^BOOLEAN\r?\n' + $name + '\(.*?^\}'))
    if (-not $match.Success) { throw "Could not extract $name from generic.c." }
    $match.Value
}
$recover = [System.IO.File]::ReadAllText((Join-Path $repo 'Ext4Fsd\ext3\recover.c'))
$loadJournal = [regex]::Match($recover, '(?ms)^PEXT2_MCB\r?\nExt2LoadInternalJournal\(.*?^\}')
$recoverJournal = [regex]::Match($recover, '(?ms)^INT\r?\nExt2RecoverJournal\(.*?^\}')
if (-not $loadJournal.Success -or -not $recoverJournal.Success) {
    throw 'Could not extract journal recovery functions from recover.c.'
}
$orphanFunctions = foreach ($name in @('Ext2OrphanAddLocked', 'Ext2OrphanDelLocked', 'Ext2OrphanAdd', 'Ext2OrphanDel')) {
    $match = [regex]::Match($recover, ('(?ms)^(?:static )?NTSTATUS\r?\n' + $name + '\(.*?^\}'))
    if (-not $match.Success) { throw "Could not extract $name from recover.c." }
    $match.Value
}

$tempRoot = [System.IO.Path]::GetTempPath()
if (-not (Test-Path -LiteralPath $tempRoot -PathType Container)) {
    throw 'Temporary directory does not exist.'
}
$dir = Join-Path $tempRoot ('ext2fsd-host-tests-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $dir | Out-Null
try {
    Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'save_buffer_test.c') -Destination $dir
    [System.IO.File]::WriteAllText((Join-Path $dir 'save_buffer_under_test.inc'), ($bufferFunctions -join "`r`n`r`n"),
                                  [System.Text.UTF8Encoding]::new($false))
    Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'journal_load_test.c') -Destination $dir
    [System.IO.File]::WriteAllText((Join-Path $dir 'journal_load_under_test.inc'),
                                   ($loadJournal.Value + "`r`n`r`n" + $recoverJournal.Value + "`r`n`r`n" + ($orphanFunctions -join "`r`n`r`n")),
                                  [System.Text.UTF8Encoding]::new($false))
    Push-Location $dir
    try {
        & cl.exe /nologo /utf-8 /TC /W3 save_buffer_test.c /Fe:save_buffer_test.exe
        if ($LASTEXITCODE -ne 0) { throw 'Host test compilation failed.' }
        & .\save_buffer_test.exe
        if ($LASTEXITCODE -ne 0) { throw 'Host test failed.' }
        & cl.exe /nologo /utf-8 /TC /W3 journal_load_test.c /Fe:journal_load_test.exe
        if ($LASTEXITCODE -ne 0) { throw 'Journal host test compilation failed.' }
        & .\journal_load_test.exe
        if ($LASTEXITCODE -ne 0) { throw 'Journal host test failed.' }
    } finally { Pop-Location }
} finally {
    Remove-Item -LiteralPath $dir -Recurse -Force
}
