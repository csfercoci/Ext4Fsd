# Elevated: grant read on Minidump + copy dumps to workspace
$ErrorActionPreference = 'Continue'
New-Item -ItemType Directory -Force C:\dev\Ext4Fsd\dumps | Out-Null
icacls C:\Windows\Minidump /grant "$env:USERNAME:(OI)(CI)R"
Copy-Item C:\Windows\Minidump\*.dmp C:\dev\Ext4Fsd\dumps\ -Force
if (Test-Path C:\Windows\MEMORY.DMP) {
    Copy-Item C:\Windows\MEMORY.DMP C:\dev\Ext4Fsd\dumps\MEMORY.dmp -Force
}
Get-ChildItem C:\dev\Ext4Fsd\dumps\*.dmp | ForEach-Object {
    icacls $_.FullName /grant "$env:USERNAME:R"
    "$($_.Name) $($_.Length)"
} | Out-File C:\dev\Ext4Fsd\dumps\export_result.txt -Encoding utf8
