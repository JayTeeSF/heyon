@echo off
setlocal
cd /d "%~dp0"

set "JYT_ROOT=%CD%"
set "JYT_LOG=%JYT_ROOT%\windows-test.log"
set "JYT_INSTALLER=%JYT_ROOT%\bin\hey-windows-install-and-test.ps1"

if not exist "%JYT_INSTALLER%" (
  echo ============================================================
  echo FAILURE: The complete Hey Windows test ZIP was not extracted.
  echo Missing: %JYT_INSTALLER%
  echo.
  echo Extract the entire ZIP into one folder, then run
  echo RUN-WINDOWS-TEST.cmd from inside that extracted folder.
  echo ============================================================
  echo.
  pause
  exit /b 2
)

echo ============================================================
echo Hey Windows native promotion test
echo ============================================================
echo Root: %JYT_ROOT%
echo Log:  %JYT_LOG%
echo.
echo The test prints each stage before it runs.
echo The same progress is appended to windows-test.log.
echo This window pauses on success or failure.
echo.
echo No ZIP or folder rename is required.
echo No PowerShell command needs to be typed.
echo Administrator rights are not required for the test itself.
echo Windows may request UAC only if Microsoft Build Tools are missing.
echo Administrator mode does not bypass CrowdStrike or application policy.
echo.

powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%JYT_INSTALLER%" -InstallPrerequisites -Log "windows-test.log"
set "JYT_EXIT=%ERRORLEVEL%"

echo.
echo ============================================================
if "%JYT_EXIT%"=="0" (
  echo SUCCESS: Hey Windows native verification passed.
  echo Send back this one file:
  echo   %JYT_ROOT%\hey-windows-results.zip
) else (
  echo FAILURE: Hey Windows native verification exited with code %JYT_EXIT%.
  echo Send back this one file:
  echo   %JYT_ROOT%\hey-windows-results.zip
  echo Do not disable endpoint security or application-control policy.
)
echo ============================================================
echo.
pause
exit /b %JYT_EXIT%
