@echo off
setlocal
cd /d "%~dp0"

set "HEY_ROOT=%CD%"
set "HEY_LOG=%HEY_ROOT%\windows-test.log"
set "HEY_INSTALLER=%HEY_ROOT%\bin\hey-windows-install-and-test.ps1"

if not exist "%HEY_INSTALLER%" (
  echo ============================================================
  echo FAILURE: The complete Hey Windows test ZIP was not extracted.
  echo Missing: %HEY_INSTALLER%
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
echo Root: %HEY_ROOT%
echo Log:  %HEY_LOG%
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

powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%HEY_INSTALLER%" -InstallPrerequisites -Log "windows-test.log"
set "HEY_EXIT=%ERRORLEVEL%"

echo.
echo ============================================================
if "%HEY_EXIT%"=="0" (
  echo SUCCESS: Hey Windows native verification passed.
  echo Send back this one file:
  echo   %HEY_ROOT%\hey-windows-results.zip
) else (
  echo FAILURE: Hey Windows native verification exited with code %HEY_EXIT%.
  echo Send back this one file:
  echo   %HEY_ROOT%\hey-windows-results.zip
  echo Do not disable endpoint security or application-control policy.
)
echo ============================================================
echo.
pause
exit /b %HEY_EXIT%
