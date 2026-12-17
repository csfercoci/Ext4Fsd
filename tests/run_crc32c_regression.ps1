$ErrorActionPreference = 'Stop'
if (-not (Get-Command cl.exe -ErrorAction SilentlyContinue)) {
    throw 'cl.exe not found. Run from an MSVC developer command prompt.'
}
$repo = Split-Path -Parent $PSScriptRoot
$source = [IO.File]::ReadAllText((Join-Path $repo 'Ext4Fsd\ext4\ext4_csum.c'))
$hardware = [regex]::Match($source, '(?ms)^static int ext4_has_sse42\(void\).*?^#endif')
$table = [regex]::Match($source, '(?ms)^static const __u32 crc32c_table\[256\] = \{.*?^\};')
$algorithm = [regex]::Match($source, '(?ms)^__u32 crc32c\(.*?^\}')
if (-not $hardware.Success -or -not $table.Success -or -not $algorithm.Success) {
    throw 'Could not extract production CRC32C implementation.'
}
$tempRoot = [IO.Path]::GetTempPath()
if (-not (Test-Path -LiteralPath $tempRoot -PathType Container)) {
    throw 'Temporary directory does not exist.'
}
$dir = Join-Path $tempRoot ('ext2fsd-crc32c-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $dir | Out-Null
try {
    Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'crc32c_regression_test.c') -Destination $dir
    $code = "#if defined(_M_AMD64) || defined(_M_X64)`r`n" +
            $hardware.Value.Replace('ext4_has_sse42', 'production_has_sse42') +
            "`r`n#if defined(_M_AMD64) || defined(_M_X64)`r`nstatic int forced_sse42;`r`n#define ext4_has_sse42() forced_sse42`r`n#endif" +
            "`r`n`r`n" + $table.Value + "`r`n`r`n" + $algorithm.Value
    [IO.File]::WriteAllText((Join-Path $dir 'crc32c_under_test.inc'), $code,
                            [Text.UTF8Encoding]::new($false))
    Push-Location $dir
    try {
        & cl.exe /nologo /utf-8 /TC /W4 /WX crc32c_regression_test.c /Fe:crc32c_regression_test.exe
        if ($LASTEXITCODE -ne 0) { throw 'CRC32C regression test compilation failed.' }
        & .\crc32c_regression_test.exe
        if ($LASTEXITCODE -ne 0) { throw 'CRC32C regression test failed.' }
    } finally { Pop-Location }
} finally {
    Remove-Item -LiteralPath $dir -Recurse -Force
}
