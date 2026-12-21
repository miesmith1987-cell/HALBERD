@echo off
cd /d "%~dp0"
echo Waiting for your friend. The game window opens once they connect.
halberd-recomp.exe --host 7464
pause
