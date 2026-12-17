@echo off
setlocal
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0scripts\xiao_launcher.ps1" %*
endlocal
