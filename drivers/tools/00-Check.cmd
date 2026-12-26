@echo off
setlocal EnableExtensions DisableDelayedExpansion
if not exist "%~dp0Y700Check.exe" goto missing
if /i "%~1"=="/quiet" goto quiet
start "" /wait "%~dp0Y700Check.exe"
if errorlevel 1 goto failed
exit /b 0
:quiet
start "" /wait "%~dp0Y700Check.exe" /quiet
exit /b %errorlevel%
:missing
echo Y700Check.exe is missing. Extract the updated package first.
goto stop
:failed
echo Open Y700Check.exe directly on Windows 11 ARM64 as administrator.
:stop
pause
exit /b 1
