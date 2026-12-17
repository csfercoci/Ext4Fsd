<# Host harness runner for Ext2ProcessOrphanList (orphan replay).

   Extracts the real Ext2ProcessOrphanList body from Ext4Fsd\ext3\recover.c
   together with the real helpers it calls (Ext2OrphanDel,
   Ext2OrphanDelLocked, Ext2OrphanLoadInode, Ext2PublishOrphanState from
   recover.c, Ext2GetOrphanState from Ext4Fsd\ext3\generic.c), compiles
   them (together with tests\orphan_replay_test.c and its stubs) with MSVC
   via vcvars64.bat, and runs the resulting in-memory scenario tests.
   No kernel, no filesystem image, no real disk I/O is involved.

   Standalone: does not modify production sources or tests\run_host_tests.ps1. #>
$ErrorActionPreference = 'Stop'

$repo = Split-Path -Parent $PSScriptRoot
$recoverPath = Join-Path $repo 'Ext4Fsd\ext3\recover.c'
$genericPath = Join-Path $repo 'Ext4Fsd\ext3\generic.c'
$recover = [System.IO.File]::ReadAllText($recoverPath)
$generic = [System.IO.File]::ReadAllText($genericPath)

# Ordered (pattern, source, name) extraction of the real bodies.  Order
# matters: callees must be declared before callers in the .inc file.
# Return-type prefixes are tolerated with/without "static" because the
# production file is actively being edited by other sessions.
$extractions = @(
    @{ pattern = '(?ms)^(?:static BOOLEAN|BOOLEAN)\r?\nExt2GetOrphanState\(.*?^\}';         text = $generic; name = 'Ext2GetOrphanState (generic.c)' },
    @{ pattern = '(?ms)^(?:static VOID|VOID)\r?\nExt2PublishOrphanState\(.*?^\}';           text = $recover; name = 'Ext2PublishOrphanState (recover.c)' },
    @{ pattern = '(?ms)^(?:static BOOLEAN|BOOLEAN)\r?\nExt2OrphanLoadInode\(.*?^\}';        text = $recover; name = 'Ext2OrphanLoadInode (recover.c)' },
    @{ pattern = '(?ms)^(?:static NTSTATUS|NTSTATUS)\r?\nExt2OrphanDelLocked\(.*?^\}';      text = $recover; name = 'Ext2OrphanDelLocked (recover.c)' },
    @{ pattern = '(?ms)^(?:static NTSTATUS|NTSTATUS)\r?\nExt2OrphanDel\(.*?^\}';            text = $recover; name = 'Ext2OrphanDel (recover.c)' },
    @{ pattern = '(?ms)^(?:static NTSTATUS|NTSTATUS)\r?\nExt2ProcessOrphanList\(.*?^\}';    text = $recover; name = 'Ext2ProcessOrphanList (recover.c)' }
)

$bodies = foreach ($ex in $extractions) {
    $m = [regex]::Match($ex.text, $ex.pattern)
    if (-not $m.Success -or [regex]::Matches($ex.text, $ex.pattern).Count -ne 1) {
        throw "Could not uniquely extract $($ex.name)."
    }
    $m.Value
}
$inc = ($bodies -join "`r`n`r`n") + "`r`n"

# Locate a build environment: cl.exe already on PATH, otherwise vcvars64.bat.
$clOnPath = Get-Command cl.exe -ErrorAction SilentlyContinue
$vcvars = $null
if (-not $clOnPath) {
    $candidates = @(
        'C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat',
        'C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat',
        'C:\Program Files\Microsoft Visual Studio\2022\Professional\VC\Auxiliary\Build\vcvars64.bat',
        'C:\Program Files\Microsoft Visual Studio\2022\Enterprise\VC\Auxiliary\Build\vcvars64.bat',
        'C:\Program Files\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat',
        'C:\Program Files (x86)\Microsoft Visual Studio\2019\Community\VC\Auxiliary\Build\vcvars64.bat'
    )
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    if (Test-Path $vswhere) {
        $installs = & $vswhere -latest -products * `
            -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 `
            -property installationPath 2>$null
        foreach ($p in @($installs)) {
            if ($p) {
                $candidate = Join-Path $p 'VC\Auxiliary\Build\vcvars64.bat'
                if ((Test-Path $candidate) -and ($candidates -notcontains $candidate)) {
                    $candidates = @($candidate) + $candidates
                }
            }
        }
    }
    $vcvars = $candidates | Where-Object { Test-Path $_ } | Select-Object -First 1
    if (-not $vcvars) {
        throw 'cl.exe not on PATH and vcvars64.bat not found.'
    }
}

$dir = Join-Path ([System.IO.Path]::GetTempPath()) `
    ('ext2fsd-orphan-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $dir | Out-Null
try {
    Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'orphan_replay_test.c') -Destination $dir
    [System.IO.File]::WriteAllText((Join-Path $dir 'orphan_replay_under_test.inc'), $inc,
                                   [System.Text.UTF8Encoding]::new($false))
    Push-Location $dir
    try {
        if ($clOnPath) {
            & cl.exe /nologo /utf-8 /TC /W3 orphan_replay_test.c /Fe:orphan_replay_test.exe
            if ($LASTEXITCODE -ne 0) { throw 'Orphan replay test compilation failed.' }
            & .\orphan_replay_test.exe
        }
        else {
            $cmd = 'call "' + $vcvars + '" && cl.exe /nologo /utf-8 /TC /W3 ' +
                   'orphan_replay_test.c /Fe:orphan_replay_test.exe && orphan_replay_test.exe'
            & cmd /c $cmd
        }
        if ($LASTEXITCODE -ne 0) { throw 'Orphan replay tests failed.' }
    } finally { Pop-Location }
} finally {
    # The freshly built exe/directory can be transiently locked (AV/indexer
    # scan or a lingering cmd handle); retry briefly and warn rather than
    # failing an otherwise green run.
    for ($attempt = 1; $attempt -le 5; $attempt++) {
        try {
            Remove-Item -LiteralPath $dir -Recurse -Force -ErrorAction Stop
            break
        } catch {
            if ($attempt -eq 5) {
                Write-Warning "Could not remove temp dir '$dir': $($_.Exception.Message)"
            } else {
                Start-Sleep -Milliseconds 300
            }
        }
    }
}
