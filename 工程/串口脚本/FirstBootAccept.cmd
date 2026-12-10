@echo off
setlocal
"%SystemRoot%\System32\WindowsPowerShell\v1.0\powershell.exe" -NoLogo -NoProfile -ExecutionPolicy RemoteSigned -File "%~dp0FirstBootAccept.ps1" %*
set "result=%ERRORLEVEL%"
echo(
pause
exit /b %result%
