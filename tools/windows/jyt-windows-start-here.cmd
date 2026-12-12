@echo off
setlocal
cd /d "%~dp0"

if not exist "%~dp0RUN-WINDOWS-TEST.cmd" (
  echo ============================================================
  echo FAILURE: RUN-WINDOWS-TEST.cmd is missing.
  echo Extract the complete ZIP into any folder, then double-click
  echo START-HERE.cmd from that extracted folder.
  echo No ZIP or folder rename is required.
  echo ============================================================
  echo.
  pause
  exit /b 2
)

call "%~dp0RUN-WINDOWS-TEST.cmd"
exit /b %ERRORLEVEL%
