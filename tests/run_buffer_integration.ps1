<# Run from an MSVC developer command prompt. Uses actual extracted C bodies. #>
$ErrorActionPreference = 'Stop'
if (-not (Get-Command cl.exe -ErrorAction SilentlyContinue)) {
    throw 'cl.exe not found. Run from an MSVC developer command prompt.'
}
$repo = Split-Path -Parent $PSScriptRoot
$source = [System.IO.File]::ReadAllText((Join-Path $repo 'Ext4Fsd\ext3\generic.c'))
$functions = foreach ($name in @('Ext2LoadBuffer', 'Ext2ZeroBuffer', 'Ext2SaveBuffer')) {
    $match = [regex]::Match($source, ('(?ms)^BOOLEAN\r?\n' + $name + '\(.*?^\}'))
    if (-not $match.Success) { throw "Could not extract $name from generic.c." }
    $match.Value
}
$tempRoot = [System.IO.Path]::GetTempPath()
if (-not (Test-Path -LiteralPath $tempRoot -PathType Container)) {
    $tempRoot = [System.IO.Path]::GetTempPath()
}
$dir = Join-Path $tempRoot ('ext2fsd-buffer-integration-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $dir | Out-Null
try {
    Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'buffer_integration_test.c') -Destination $dir
    [System.IO.File]::WriteAllText((Join-Path $dir 'buffer_integration_under_test.inc'),
        ($functions -join "`r`n`r`n"), [System.Text.UTF8Encoding]::new($false))
    Push-Location $dir
    try {
        & cl.exe /nologo /utf-8 /TC /W4 buffer_integration_test.c /Fe:buffer_integration_test.exe
        if ($LASTEXITCODE -ne 0) { throw 'Buffer integration test compilation failed.' }
        & .\buffer_integration_test.exe
        if ($LASTEXITCODE -ne 0) { throw 'Buffer integration test failed.' }
    } finally { Pop-Location }
} finally {
    Remove-Item -LiteralPath $dir -Recurse -Force
}
