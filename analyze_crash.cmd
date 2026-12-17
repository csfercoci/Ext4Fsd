@echo off
rem ============================================================================
rem  analyze_crash.cmd - Export + analyze BSOD minidumps for Ext4Fsd crashes.
rem
rem  Self-elevates to Administrator (approve the UAC prompt), then:
rem    1. copies all C:\Windows\Minidump\*.dmp to .\dumps\
rem    2. grants the current user read access on them
rem    3. copies the LIVE driver (System32\drivers\Ext2Fsd.sys) the crash used
rem       to .\dumps\bin\ so kd resolves its image
rem    4. runs kd !analyze -v + raw stack on every dump, saving each report
rem       to .\dumps\an_<dumpname>.txt
rem
rem  Usage: double-click, or run from a terminal. Approve the UAC prompt.
rem ============================================================================
net session >nul 2>&1
if %errorlevel% neq 0 (
    echo Requesting administrator privileges...
    powershell -NoProfile -Command "Start-Process -FilePath '%~f0' -Verb RunAs"
    exit /b
)

powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0analyze_crash_core.ps1"
echo.
pause
