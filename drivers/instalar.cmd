@echo off
rem instalar.cmd - instala o actualiza en la tablet los drivers que haya junto a este fichero (una carpeta por driver).
rem Clic derecho -> Ejecutar como administrador.  Con nombres instala solo esos:  instalar.cmd T500Bt T500Sd
rem   HimaxSpiTouch   tactil            T500Rpm   alimentacion (hace falta para T500Bt y T500Sd)
rem   T500Pmic        bateria, carga    T500Bt    Bluetooth: el firmware de tu tablet (6-bluetooth.cmd) va en "firmware"
rem   T500Plataforma  CPU y brillo      T500Sd    ranura microSD
rem   T500UsbC        conector USB-C
rem T500Pep no se instala aqui: es un servicio de arranque y lo pone windows\preparar-imagen.
fltmc >nul 2>&1 || (echo Hay que ejecutarlo como administrador. & pause & exit /b 1)
cd /d "%~dp0"
set "LISTA=%*"
if not defined LISTA set "LISTA=HimaxSpiTouch T500Pmic T500Plataforma T500UsbC T500Rpm T500Bt T500Sd"

rem --- certificados de prueba
for /r %%f in (*.cer) do (certutil -f -addstore Root "%%f" >nul & certutil -f -addstore TrustedPublisher "%%f" >nul)

for %%d in (%LISTA%) do if exist "%%d\%%d.inf" call :uno %%d
echo.
echo Listo.  REINICIA la tablet para que empiece a funcionar.
echo Registros: %SystemRoot%\(nombre del driver).log
pause
exit /b 0

:uno
echo --- %1
if /i "%1"=="T500Bt" call :bluetooth
if /i "%1"=="T500Sd" call :microsd
pnputil /add-driver "%1\%1.inf" /install
rem UEFI anteriores al 20-12-2026: no tienen estos dispositivos y se crean como dispositivos raiz
if /i "%1"=="T500Pmic" call :raiz %1 SMTA0001
if /i "%1"=="T500Plataforma" call :raiz %1 SMTA0002
if /i "%1"=="T500UsbC" call :raiz %1 SMTA0003
exit /b 0

:raiz
reg query HKLM\SYSTEM\CurrentControlSet\Enum\ACPI\%2 >nul 2>&1 && exit /b 0
if exist T500Instalar.exe T500Instalar.exe instalar "%1\%1.inf" ROOT\%1
exit /b 0

:bluetooth
if not exist "%SystemRoot%\T500Bt" mkdir "%SystemRoot%\T500Bt"
if exist "firmware\apbtfw11.tlv" copy /y "firmware\apbtfw11.tlv" "%SystemRoot%\T500Bt\" >nul
if exist "firmware\apnv11.bin" copy /y "firmware\apnv11.bin" "%SystemRoot%\T500Bt\" >nul
set "BT=si"
if not exist "%SystemRoot%\T500Bt\apbtfw11.tlv" set "BT=no"
if not exist "%SystemRoot%\T500Bt\apnv11.bin" set "BT=no"
if "%BT%"=="no" echo AVISO: falta el firmware del Bluetooth (6-bluetooth.cmd en el PC): no funcionara hasta ponerlo.
rem restos de la version de un solo driver
reg delete HKLM\SYSTEM\CurrentControlSet\Services\T500Bt\Parameters /v MicroSd /f >nul 2>&1
if exist T500Instalar.exe T500Instalar.exe quitar ROOT\T500Bt >nul 2>&1
exit /b 0

:microsd
rem restos de la version con tareas programadas
schtasks /delete /tn T500-microSD /f >nul 2>&1
schtasks /delete /tn T500-microSD-cambio /f >nul 2>&1
for %%f in (t500-sd.ps1 t500-sd.log t500-sd-letras.txt tareas-sd.ps1 instalar-sd.cmd expulsar-sd.cmd expulsar-sd.ps1 ver-sd.cmd) do if exist "C:\T500\%%f" del /q "C:\T500\%%f"
exit /b 0
