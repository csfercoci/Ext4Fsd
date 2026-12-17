<#
.SYNOPSIS
Read/write/truncate/rename/delete smoke test on an explicitly selected test volume.
.EXAMPLE
powershell -NoProfile -ExecutionPolicy Bypass -File tests\io_integration.ps1 -Root E:\
#>
param(
    [Parameter(Mandatory = $true)]
    [string] $Root
)

$ErrorActionPreference = 'Stop'
$volumeRoot = [System.IO.Path]::GetPathRoot([System.IO.Path]::GetFullPath($Root))
$systemRoot = [System.IO.Path]::GetPathRoot($env:SystemRoot)
if ($Root -notmatch '^[A-Za-z]:\\$' -or
    -not (Test-Path -LiteralPath $Root -PathType Container) -or
    [string]::IsNullOrEmpty($volumeRoot) -or
    $volumeRoot -ieq $systemRoot) {
    throw 'Specify the root of an existing test volume outside the Windows system volume.'
}
# Reject SUBST and other drive aliases: they can otherwise point at the system
# volume despite having a different drive letter.
$volume = Get-Volume -DriveLetter $Root[0] -ErrorAction SilentlyContinue
if (-not $volume -or $volume.DriveLetter -ne $Root[0]) {
    throw 'The supplied drive must be a real volume, not a drive alias.'
}

$testDir = Join-Path $Root ('ext2fsd-io-test-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $testDir -ErrorAction Stop | Out-Null
try {
    foreach ($size in @(1, 4097, 262144, 1048576)) {
        $expected = New-Object byte[] $size
        [System.Random]::new($size).NextBytes($expected)
        $path = Join-Path $testDir ("data-$size.bin")
        $stream = New-Object System.IO.FileStream(
            $path, [System.IO.FileMode]::CreateNew, [System.IO.FileAccess]::ReadWrite,
            [System.IO.FileShare]::None, 65536, [System.IO.FileOptions]::WriteThrough)
        try {
            $stream.Write($expected, 0, $expected.Length)
            $stream.Flush($true)
        } finally {
            $stream.Dispose()
        }
        $actual = [System.IO.File]::ReadAllBytes($path)
        if ($actual.Length -ne $expected.Length -or
            [System.Convert]::ToBase64String($actual) -cne
            [System.Convert]::ToBase64String($expected)) {
            throw "Readback mismatch for $size bytes."
        }
        $renamed = Join-Path $testDir ("renamed-$size.bin")
        [System.IO.File]::Move($path, $renamed)
        $stream = [System.IO.File]::Open($renamed, [System.IO.FileMode]::Open,
                                        [System.IO.FileAccess]::Write, [System.IO.FileShare]::None)
        try {
            $stream.SetLength(0)
            $stream.Flush($true)
        } finally {
            $stream.Dispose()
        }
        if ((Get-Item -LiteralPath $renamed).Length -ne 0) {
            throw "Truncate failed for $size bytes."
        }
        [System.IO.File]::Delete($renamed)
        if ([System.IO.File]::Exists($renamed)) {
            throw "Delete failed for $size bytes."
        }
        Write-Host "PASS: $size bytes write/read/rename/truncate/delete"
    }
} finally {
    # Only remove the uniquely named directory created by this test.
    Remove-Item -LiteralPath $testDir -Recurse -Force
}
