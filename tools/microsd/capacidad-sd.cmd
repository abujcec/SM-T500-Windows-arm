@echo off
rem Capacidad real de la microSD.  En la tablet, como administrador.  capacidad-sd.cmd completa = todo (mucho mas lento).
fltmc >nul 2>&1 || (echo Hay que ejecutarlo como administrador. & pause & exit /b 1)
set "C="
if /i "%~1"=="completa" set "C=-Completa"
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0capacidad-sd.ps1" %C%
pause
