# analyze_crash_core.ps1 - runs elevated (launched by analyze_crash.cmd)
# Exports minidumps, stages the crashing driver binary, runs kd !analyze -v
# on each dump, saves per-dump reports for offline reading.
$ErrorActionPreference = 'Continue'

$Root       = Split-Path -Parent $MyInvocation.MyCommand.Path
$DumpDir    = Join-Path $Root 'dumps'
$BinDir     = Join-Path $DumpDir 'bin'
$SymCache   = Join-Path $DumpDir 'sym'
$Kd         = 'C:\Program Files (x86)\Windows Kits\10\Debuggers\x64\kd.exe'
$PdbDir     = Join-Path $Root 'Ext4Fsd\Debug\x64'   # current PDB (best effort)
$LiveDriver = "$env:SystemRoot\System32\drivers\Ext2Fsd.sys"

foreach ($d in $DumpDir, $BinDir, $SymCache) {
    New-Item -ItemType Directory -Force $d | Out-Null
}

if (-not (Test-Path $Kd)) {
    "ERROR: kd.exe not found at $Kd (install WDK Debuggers)" | Out-File "$DumpDir\_error.txt"
    exit 1
}

Write-Host "== 1. Export minidumps =="
icacls C:\Windows\Minidump /grant "$env:USERNAME:(OI)(CI)R" 2>$null | Out-Null
$dumps = Get-ChildItem C:\Windows\Minidump\*.dmp -ErrorAction SilentlyContinue
if ($dumps) {
    $dumps | Copy-Item -Destination $DumpDir -Force
    Get-ChildItem "$DumpDir\*.dmp" | ForEach-Object {
        icacls $_.FullName /grant "$env:USERNAME:R" 2>$null | Out-Null
    }
}
"exported: $($dumps.Count) dumps"

# MEMORY.DMP too (if present)
if (Test-Path C:\Windows\MEMORY.DMP) {
    Copy-Item C:\Windows\MEMORY.DMP "$DumpDir\MEMORY.dmp" -Force
    icacls "$DumpDir\MEMORY.dmp" /grant "$env:USERNAME:R" 2>$null | Out-Null
}

Write-Host "== 2. Stage the crashing driver binary =="
# The dump references System32\drivers\Ext2Fsd.sys as loaded; kd needs the
# same-named image on its executable path to unwind our frames.
if (Test-Path $LiveDriver) {
    Copy-Item $LiveDriver "$BinDir\Ext2Fsd.sys" -Force
    "staged driver: $((Get-Item "$BinDir\Ext2Fsd.sys").LastWriteTime) $((Get-Item "$BinDir\Ext2Fsd.sys").Length) bytes"
}

Write-Host "== 3. kd analysis =="
$env:_NT_SYMBOL_PATH = "srv*$SymCache*https://msdl.microsoft.com/download/symbols;$PdbDir"
"symbol path: $env:_NT_SYMBOL_PATH" | Out-File "$DumpDir\_symcache.txt"

$targets = Get-ChildItem "$DumpDir\*.dmp" | Sort-Object Name
foreach ($dmp in $targets) {
    $out = Join-Path $DumpDir ("an_" + $dmp.BaseName + ".txt")
    Write-Host "   analyzing $($dmp.Name) ..."
    & $Kd -z $dmp.FullName -i $BinDir -y $env:_NT_SYMBOL_PATH -logo $out -c ".reload /f; !analyze -v; kv 50; lmvm Ext2Fsd; q" 2>$null | Out-Null
    if (Test-Path $out) {
        "   -> $out ($((Get-Item $out).Length) bytes)"
    } else {
        "   -> FAILED for $($dmp.Name)"
    }
}

Write-Host "== DONE =="
"done $(Get-Date)" | Out-File "$DumpDir\_done.txt"
