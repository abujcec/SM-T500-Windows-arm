@echo off
rem Saca el firmware del Bluetooth de la propia tablet (con TWRP abierto).  En la tablet solo lee.
cd /d "%~dp0"
powershell -NoProfile -ExecutionPolicy Bypass -File "scripts\06-bluetooth.ps1" %*
echo.
pause
