$ErrorActionPreference = 'Stop'
if (-not (Get-Command cl.exe -ErrorAction SilentlyContinue)) {
    throw 'cl.exe not found. Run from an MSVC developer command prompt.'
}
$repo = Split-Path -Parent $PSScriptRoot
$flush = [System.IO.File]::ReadAllText((Join-Path $repo 'Ext4Fsd\flush.c'))
$block = [System.IO.File]::ReadAllText((Join-Path $repo 'Ext4Fsd\block.c'))
$linux = [System.IO.File]::ReadAllText((Join-Path $repo 'Ext4Fsd\linux.c'))
$functions = foreach ($name in @('Ext2FlushFileInternal', 'Ext2FlushVolume', 'Ext2FlushFile', 'Ext2FlushFiles', 'Ext2Flush')) {
    $match = [regex]::Match($flush, ('(?ms)^(?:static )?NTSTATUS\r?\n' + $name + '\s*\(.*?^\}'))
    if (-not $match.Success) { throw "Could not extract $name from flush.c." }
    $match.Value
}
$match = [regex]::Match($block, '(?ms)^NTSTATUS\r?\nExt2DiskFlushBuffers\s*\(.*?^\}')
if (-not $match.Success) { throw 'Could not extract Ext2DiskFlushBuffers from block.c.' }
$dirty = [regex]::Match($linux, '(?ms)^int ext2_flush_dirty_buffers\s*\(.*?^\}')
if (-not $dirty.Success) { throw 'Could not extract ext2_flush_dirty_buffers from linux.c.' }
$syncDirty = [regex]::Match($linux, '(?ms)^int sync_dirty_buffer\s*\(.*?^\}')
if (-not $syncDirty.Success) { throw 'Could not extract sync_dirty_buffer from linux.c.' }
$rw = [regex]::Match($linux, '(?ms)^void ll_rw_block\s*\(.*?^\}')
if (-not $rw.Success) { throw 'Could not extract ll_rw_block from linux.c.' }
$read = [regex]::Match($linux, '(?ms)^int bh_submit_read\s*\(.*?^\}')
if (-not $read.Success) { throw 'Could not extract bh_submit_read from linux.c.' }
$tempRoot = [System.IO.Path]::GetTempPath()
if (-not (Test-Path -LiteralPath $tempRoot -PathType Container)) { throw 'TEMP root does not exist.' }
$dir = Join-Path $tempRoot ('ext2-flush-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $dir | Out-Null
try {
    Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'flush_regression_test.c') -Destination $dir
    [System.IO.File]::WriteAllText((Join-Path $dir 'flush_under_test.inc'),
        (($functions + $match.Value + $dirty.Value + $syncDirty.Value + $rw.Value + $read.Value) -join "`r`n`r`n"), [System.Text.UTF8Encoding]::new($false))
    Push-Location $dir
    try {
        & cl.exe /nologo /utf-8 /TC /W4 /WX flush_regression_test.c /Fe:flush_regression_test.exe
        if ($LASTEXITCODE -ne 0) { throw 'Flush regression compilation failed.' }
        & .\flush_regression_test.exe
        if ($LASTEXITCODE -ne 0) { throw 'Flush regression failed.' }
    } finally { Pop-Location }
} finally {
    Remove-Item -LiteralPath $dir -Recurse -Force
}
