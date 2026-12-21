@echo off
setlocal EnableExtensions DisableDelayedExpansion
pushd "%~dp0" || exit /b 1
set "ECU_REPORT=phase0-report-%RANDOM%-%RANDOM%.json"
if not exist "bin\ecu-hub.exe" (
  echo %~dp0README.md
  popd
  exit /b 2
)
where.exe py.exe >nul 2>nul
if errorlevel 1 (
  python.exe -I -B -X utf8 phase0.py --report "%ECU_REPORT%"
) else (
  py.exe -3 -I -B -X utf8 phase0.py --report "%ECU_REPORT%"
)
set "ECU_EXIT=%ERRORLEVEL%"
if exist "%ECU_REPORT%" echo %ECU_REPORT%
popd
if /i "%~1" NEQ "--no-pause" pause
exit /b %ECU_EXIT%
