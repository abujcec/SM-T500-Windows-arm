@echo off
rem Velocidad de la microSD y comprobacion de los datos.  En la tablet, como administrador.
fltmc >nul 2>&1 || (echo Hay que ejecutarlo como administrador. & pause & exit /b 1)
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0medir-sd.ps1"
pause
