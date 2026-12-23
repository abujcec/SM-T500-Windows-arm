@echo off
rem Instala el regulador de brillo (ejecutar como administrador en la tablet, desde esta carpeta).
net session >nul 2>&1 || (echo Ejecuta este archivo como administrador ^(clic derecho - Ejecutar como administrador^). & pause & exit /b 1)
set DEST=%ProgramFiles%\T500Brillo
if not exist "%DEST%" mkdir "%DEST%"
copy /y "%~dp0T500Brillo.exe" "%DEST%\" >nul || (echo No se pudo copiar T500Brillo.exe & pause & exit /b 1)
rem Clave que lee el driver T500Plataforma; Usuarios pueden escribirla (el regulador no necesita ser administrador).
powershell -NoProfile -Command "$k='HKLM:\SOFTWARE\T500Brillo'; if(!(Test-Path $k)){New-Item $k | Out-Null}; if((Get-ItemProperty $k).Brillo -eq $null){New-ItemProperty $k -Name Brillo -PropertyType DWord -Value 50 | Out-Null}; $a=Get-Acl $k; $sid=New-Object System.Security.Principal.SecurityIdentifier('S-1-5-32-545'); $r=New-Object System.Security.AccessControl.RegistryAccessRule($sid,'FullControl','Allow'); $a.AddAccessRule($r); Set-Acl $k $a"
rem El driver tiene que estar enviando el brillo.
reg add HKLM\SYSTEM\CurrentControlSet\Services\T500Plataforma\Parameters /v BrilloStage /t REG_DWORD /d 2 /f >nul
rem Arrancar con Windows para el usuario actual.
reg add HKCU\Software\Microsoft\Windows\CurrentVersion\Run /v T500Brillo /t REG_SZ /d "\"%DEST%\T500Brillo.exe\"" /f >nul
start "" "%DEST%\T500Brillo.exe"
echo Listo. El icono del sol aparece junto al reloj (puede estar en la flecha de iconos ocultos).
pause
