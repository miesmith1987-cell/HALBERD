@echo off
cd /d "%~dp0"
set /p ADDR=Host IP address: 
halberd-recomp.exe --join "%ADDR%:7464"
pause
