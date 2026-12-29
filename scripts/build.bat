@echo off
setlocal
if /i "%~1"=="skip-tests" (
  powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0build.ps1" -SkipTests
) else (
  powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0build.ps1" %*
)
if errorlevel 1 exit /b 1
