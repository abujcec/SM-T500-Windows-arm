# Lo que falta y cómo se podría hacer

Investigación del 22-12-2026 para quien continúe con el hardware que aún no funciona en Windows.

- **Medido** = visto en una SM-T500 con Windows. **Documentado** = está en el código de Linux o de Android para este chip. **Idea** = propuesta sin probar.
- Las direcciones salen del DTB de la tablet y de `sm6115.dtsi` de Linux. Si no coinciden, manda el DTB de la tablet.

## Resumen

| Parte | Depende de | Dificultad | Primer paso útil |
|---|---|---|---|
| Vídeo (Venus) | TrustZone, SMMU | Alta | Driver permanente y MFT: ya descodifica H.264 (rama `venus`) |
| Sonido | ADSP | Muy alta | Arrancar el ADSP |
| Giro automático y luz | ADSP | Alta, una vez arrancado el ADSP | Arrancar el ADSP |
| Wi-Fi | Módem | Muy alta | Arrancar el módem y servirle sus ficheros |
| GPU | TrustZone, SMMU propio, driver WDDM completo | Enorme | Leer registros con la GPU encendida |
| Cámaras | Alimentaciones, SMMU, driver AVStream | Muy alta | Leer el identificador de un sensor |

**Referencia clave:** Linux ya funciona en este chip. La [tabla de postmarketOS](https://wiki.postmarketos.org/wiki/Qualcomm_Snapdragon_460/662_(SM4250/SM6115)) da por buenos la GPU, el Wi-Fi y el Bluetooth, y por no probado el sonido. La Lenovo Tab P11 (`sm6115p-lenovo-j606f.dts`) es la tablet más parecida con soporte oficial.

## Base común: arrancar otro procesador

Venus, ADSP, CDSP y módem arrancan igual. Referencias: `qcom_scm.c`, `mdt_loader.c`, `qcom_q6v5_pas.c`.

1. Encender sus alimentaciones y relojes.
2. Dar a TrustZone la cabecera y la firma (`.mdt`): llamada SMC `02.01`.
3. Indicarle la zona de memoria: `02.02`.
4. Copiar los trozos `.bNN` a esa zona.
5. Pedir que lo compruebe y lo arranque: `02.05`. Para pararlo: `02.06`.

**Medido:** TrustZone contesta a Windows con llamadas SMC de 64 bits y tiene todas esas funciones, además de `0C.08` (memoria protegida de vídeo) y `0C.16` (asignar memoria a otro procesador). A la pregunta «¿admites este firmware?» (`02.07`) responde que no a los cinco, pero **no hay que hacerle caso: Venus arranca con estos pasos** (22-12-2026: firma aceptada, arrancado y parado sin errores). El mismo método debería servir para el ADSP, el CDSP y el módem; con ellos no se ha probado.

| Firmware | Id | Memoria reservada | Ficheros (partición) |
|---|---|---|---|
| Venus | 9 | `0x51400000`, 5 MB | `venus.*` (`apnhlos`) |
| ADSP | 1 | `0x53800000`, 30 MB | `adsp.*` (`apnhlos`) |
| CDSP | 18 | `0x51A00000`, 30 MB | `cdsp.*` (`apnhlos`) |
| Módem | 4 | `0x4AB00000`, 105 MB | `modem.*` (`modem`) |
| GPU (zap) | 13 | `0x55615000`, 8 KB | `a610_zap.*` (`apnhlos`) |

La UEFI ya aparta toda esa memoria, así que Windows no la usa. `apnhlos` y `modem` son particiones FAT16; los ficheros están en `/image`. **Son propietarios: cada uno usa los de su tablet y no se publican.**

### Hablar con el ADSP y el módem

Venus usa colas propias. Los otros necesitan, por capas:

1. **SMEM** (`0x46000000`): memoria compartida donde están las colas. `smem.c`
2. **SMP2P**: avisos de «listo», «fallo» y «para». `smp2p.c`
3. **GLINK por SMEM**: canales. `qcom_glink_smem.c`. `T500Rpm` ya implementa GLINK para el RPM; cambia el transporte y hay que añadir los *intents*.
4. **QRTR + QMI**: servicios y mensajes. `net/qrtr`, `qmi_interface.c`
5. **PDR**: saber qué parte del firmware está en marcha. `qcom_pd_mapper.c` ya trae la lista del SM6115.

| | Interrupción SMP2P | Interrupción GLINK | Aviso (bit de `0x0F111008`): GLINK / SMP2P | Id |
|---|---|---|---|---|
| ADSP | SPI 279 | SPI 277 | 8 / 10 | 2 |
| Módem | SPI 70 | SPI 68 | 12 / 14 | 1 |

**Idea:** un solo driver, `T500Dsp`, con todo esto, que ofrezca canales a los de sonido, sensores y Wi-Fi. Igual que con el RPM: un único dueño.

### Alimentaciones

- **ADSP:** `VDD_LPI_CX` y `VDD_LPI_MX`. **Módem, Venus y GPU:** `VDD_CX`. Todas las lleva el RPM.
- `T500Rpm` tiene preparada la petición general (`IOCTL_T500RPM_RECURSO`, rama `venus`), con esos recursos **desactivados**. Activar uno es poner su máximo en `g_Recursos`.
- Venus puede arrancar a 19,2 MHz sin tocar tensiones. A 133 MHz tampoco (medido), y ya da 1080p fluido. De 240 MHz en adelante hay que asegurar más `VDD_CX`.

### SMMU (control de acceso a la memoria)

**Medido** en `0x0C600000`: está encendido y **rechaza todo flujo que no tenga entrada**. Usa 5 de 50 entradas y admite 48 contextos.

| Flujo | Uso |
|---|---|
| `0x860`, `0x880` | Venus |
| `0x1A0`, `0x1A1` | Wi-Fi |

**Medido:** funciona con entradas nuevas (la 48 y la 49) que apuntan a un contexto libre (el 47) con la traducción apagada, de modo que la dirección es la física. Un contexto está libre si ninguna entrada apunta a él y el bit 0 de su `SCTLR` es 0; los demás bits no son cero tras un reset. En algunos chips de Qualcomm el hipervisor convierte el modo «directo» en «fallo»; por eso Linux usa un contexto (`arm-smmu-qcom.c`). No hay que tocar las 5 entradas existentes: por ellas pasan dispositivos ya en marcha.

Conviene un dueño único también aquí. La GPU tiene su propio SMMU en `0x059A0000`.

## Vídeo: Venus

- **Qué da:** reproduce H.264, HEVC y VP9; graba H.264 y HEVC; hasta 1080p. No sustituye a la GPU.
- **Referencias:** `drivers/media/platform/qcom/venus` (buscar `AR50_LITE` y `qcm2290`) y el driver nuevo, `iris`. En mayo de 2026 se probó `iris` en una placa con este chip ([serie de parches](https://lkml.iu.edu/hypermail/linux/kernel/2605.1/14894.html)).

| Dato | Valor |
|---|---|
| Registros | `0x05A00000`; CPU en `+0xA0000`, envoltorio en `+0xB0000` |
| Interrupción | SPI 225 |
| Alimentación interna | GDSC `0x0145807C` (Venus) y `0x01458098` (vcodec0) |
| Firmware de la tablet | `VIDEO.VE.6.0-00049` |

**Fases**

1. **Mirar.** Hecha (medido).
2. **Arrancar el firmware y pararlo.** Hecha (medido).
3. **Hablar con él (HFI).** Hecha (medido): contesta en 94 ms. Reservar memoria con las tres colas (órdenes, mensajes, depuración), escribir su dirección en `UC_REGION_ADDR` y `SCIACMDARG2`, poner `VIDC_CTRL_INIT` y esperar `SCIACMDARG0`. Después, `SYS_INIT` y leer la versión. Ver `venus_run()`, `venus_boot_core()` y `venus_interface_queues_init()`.
4. **Descodificar H.264.** Hecha (medido): 1080p con los 120 fotogramas idénticos a los de ffmpeg. Velocidad con un vídeo de prueba de 5 Mbps:

   | Reloj de Venus | Bus con la RAM (`mmnrt`) | 1080p |
   |---|---|---|
   | 133 MHz | sin tocar | 18-19 fps |
   | 133 MHz | 100 MHz | 57 fps |
   | 133 MHz | 200 MHz | 57 fps |

   133 MHz es el primer escalón y no hace falta pedir más tensión. El reloj sale de `GPLL11`, que solo usa Venus. El bus lo lleva el RPM: recurso `mmxi` 0, clave `KHz`. La prueba está en `deco.h`, dentro del driver.
5. **Integrarlo en los programas** (ver más abajo).

**Cuidado con las direcciones:** la zona no protegida empieza en `0x70800000` y Linux limita la memoria a menos de `0xE0000000`. Si se usa la dirección física tal cual, hay que reservar la memoria dentro de ese margen. TrustZone recibe esos límites con `0C.08`.

### Que lo usen los programas

Un MFT es el descodificador que Windows ofrece a los programas. Hecho para hardware, es [asíncrono](https://learn.microsoft.com/windows/win32/medfound/hardware-mfts) y hace de intermediario con el driver. Lo que se ha visto en el código de los navegadores (22-12-2026):

| Programa | Cómo descodifica | Con un MFT de Venus |
|---|---|---|
| Aplicaciones de Media Foundation | `MFTEnumEx` | Debería funcionar |
| Firefox, H.264 | Crea **por su CLSID** el descodificador de Microsoft (`CLSID_CMSH264DecoderMFT`), también sin GPU | Solo si el nuestro ocupa ese CLSID |
| Firefox, VP9, AV1 y HEVC | MFT, pero **exige DXVA** (GPU) | No |
| Chrome y Edge | `D3DVideoDecoder`, con el dispositivo D3D11 o D3D12 de la GPU. No usa MFT | No |

Referencias: `WMFDecoderModule.cpp` y `MFTDecoder.cpp` (Firefox), `gpu_mojo_media_client_win.cc` (Chromium). El dibujado por software de Windows (WARP) no ofrece vídeo: `ID3D11VideoDevice` devuelve `E_NOINTERFACE`.

**Caminos, de menos a más trabajo**

1. **Reproductor propio:** un ffmpeg o mpv que hable con `T500Venus`, y una extensión «abrir en el reproductor» para los vídeos web. No necesita GPU. No vale para vídeo protegido (Netflix y similares).
2. **MFT** para las aplicaciones de Windows.
3. **Firefox con H.264:** registrar el MFT con el CLSID de Microsoft y forzar H.264 en YouTube con una extensión. Dudas: el proceso que descodifica está aislado y puede no poder abrir el driver, y Windows protege ese registro. La alternativa es compilar un Firefox modificado.
4. **GPU por software con vídeo por Venus** (más abajo): lo único que daría vídeo nativo en Chrome y Edge. Con una extensión también se podría; ver los atajos.

### Atajos sin driver de GPU

**Ideas, sin probar.** Venus ya descodifica (fase 4); falta que los programas puedan pedírselo.

- **Redirigir el descodificador de Windows:** registrar nuestro MFT en lugar del de H.264 de Microsoft, cambiando el registro y no su DLL. Sirve para las aplicaciones de Media Foundation y quizá para Firefox. A Chrome y Edge no les afecta.
- **Extensión con programa auxiliar:** la extensión captura los trozos de vídeo que recibe la página (MSE) y se los pasa a un programa local, que descodifica con Venus y dibuja encima del vídeo. Valdría para Chrome, Edge y Firefox. Dificultades: sincronizar con el sonido, pantalla completa y que el navegador no descodifique también por su cuenta. No vale para vídeo protegido.
- **`d3d11.dll` intermedia:** envuelve el Direct3D por CPU de Windows (WARP) y le añade las funciones de vídeo. Ahorra las piezas 1 y 2 del apartado siguiente, pero no el traductor de DXVA a Venus. Hay que conseguir que el navegador la cargue y que su proceso aislado pueda abrir el driver, y puede romperse con cada actualización.

### GPU por software con vídeo por Venus

**Idea, sin probar.** Un driver WDDM que dibuja con la CPU, como ahora, y descodifica con Venus. Hacen falta cuatro piezas:

1. **Driver de kernel WDDM** completo: memoria, colas y pantalla. El de prueba (`experimental/T500Display`) solo es de pantalla. Modelo abierto: [viogpu3d](https://github.com/virtio-win/kvm-guest-drivers-windows/pull/943), que es de máquinas virtuales y sigue sin integrarse oficialmente.
2. **Driver de Direct3D en modo usuario** que dibuje con la CPU. Mesa tuvo uno, `d3d10umd` con `llvmpipe`, [retirado en octubre de 2026](https://www.phoronix.com/news/Mesa-Drops-Direct3D-10-UMD); habría que partir de una versión anterior a la 26.3. Es de Direct3D 10 y las funciones de vídeo son de la 11.1.
3. **Las funciones de vídeo de Direct3D 11** (`D3D11_1DDI_VIDEODEVICEFUNCS`).
4. **Traductor de DXVA a Venus.** DXVA entrega cada imagen ya analizada (parámetros y trozos) y decide qué imágenes se guardan. Venus espera el vídeo original y lo gestiona él. Habría que reconstruir las cabeceras (SPS/PPS) y pedirle las imágenes en orden de descodificación.

- **A favor:** la pieza 1 es la misma que necesita la GPU real. Se podría empezar dibujando por CPU y pasar después el dibujado a la Adreno.
- **En contra:** pasa a depender de este driver todo el escritorio, no solo el vídeo, y un fallo puede dejar la pantalla en negro. Además el escritorio puede ir más lento que con WARP, que está muy optimizado.

**Medido en Edge 159 (22-12-2026):** YouTube enseña unos 13 fps casi igual a 1080p que a 144p, así que ahí no frena la descodificación, sino el dibujado por CPU del navegador. Windows, sin navegador, llega a 53 fps a pantalla completa (2000x1200), aunque gastando casi 3 núcleos. Por eso el camino más prometedor es un reproductor propio.

## Sonido

**Por qué hace falta el ADSP:** los relojes y pines de audio (LPASS) son suyos. Sin él no se puede mandar sonido a los altavoces.

**Camino de los altavoces:** programa → ADSP → I2S → 4 amplificadores Foursemi FS18xx en I2C (`0x34`-`0x37`, bus SE1; **medido**: contestan).

1. Arrancar el ADSP y abrir el canal `apr_audio_svc`.
2. Hablar APR con sus servicios: `q6core`, `q6afe` (puertos y relojes), `q6adm` (rutas), `q6asm` (flujo de audio). Código en `sound/soc/qcom/qdsp6`.
3. Configurar los amplificadores. El driver está en el kernel de Samsung (`techpack/audio/asoc`, carpeta `foursemi`, y `bengal.c`). También hace falta su fichero de ajustes.
4. Driver de audio de Windows: [ACX](https://learn.microsoft.com/windows-hardware/drivers/audio/acx-audio-class-extensions-overview) o PortCls. Microsoft publica [ejemplos de ACX](https://github.com/microsoft/Windows-driver-samples/tree/main/audio/Acx/Samples).

- **Referencia:** en la placa RB2, del mismo chip, se consiguió [salida I2S con esta cadena](https://lkml.iu.edu/hypermail/linux/kernel/2412.0/04844.html). Es el caso más parecido al nuestro.
- Los auriculares con cable van por otro camino (códec WCD937x por SoundWire): dejarlos para después.
- **Riesgo:** un volumen o unos ajustes incorrectos pueden **quemar los altavoces**. Empezar con volumen muy bajo y tonos cortos.
- **Alternativa que ya funciona:** Bluetooth o un adaptador USB de audio.

## Giro automático y sensor de luz

- **Medido:** los sensores no están en ningún bus accesible desde Windows, y tocar los pines de su bus reinicia la tablet. Los lleva el ADSP.
- **Camino:** ADSP → QRTR → servicio de sensores por QMI, con mensajes en Protobuf.
- **Referencias:** [libssc](https://codeberg.org/samcday/libssc) y su [explicación del protocolo](https://sources.debian.org/src/libssc/0.3.0-1/docs/Qualcomm-Sensorcore-Docs.md).
- El ADSP pide ficheros de configuración de los sensores, que en Linux sirve `hexagonrpcd`. En los móviles Qualcomm suelen estar en `persist` y en `vendor`; falta localizarlos en esta tablet.
- En Windows sería un driver de sensores (SensorsCx) o un HID virtual, como ya hace el táctil.
- Es **el mejor primer objetivo tras arrancar el ADSP**: pocos datos y sin riesgo para los altavoces.

## Wi-Fi

El chip de radio (WCN3988) ya lo enciende `T500Bt`, pero el firmware del Wi-Fi corre **dentro del módem**, aunque la tablet no tenga red móvil.

1. Arrancar el módem.
2. Servirle lo que pide. En Linux lo hacen programas aparte:
   - [rmtfs](https://github.com/linux-msm/rmtfs): sus particiones de datos.
   - [tqftpserv](https://github.com/linux-msm/tqftpserv): ficheros, entre ellos `wlanmdsp.mbn`, que es el firmware del Wi-Fi.
   - El mapa de dominios (PDR).
3. Hablar con el servicio WLFW por QMI: memoria, calibración (`bdwlan.*`) y arranque. `ath10k/qmi.c`
4. Manejar los anillos de datos en `0x0C800000` (interrupciones SPI 358-369). `ath10k/snoc.c`, `ce.c`, `htt*.c`, `wmi*.c`
5. Driver de red de Windows con [WiFiCx](https://learn.microsoft.com/windows-hardware/drivers/netcx/wifi-wdf-class-extension-wificx): búsqueda, conexión, claves WPA y potencia.

> ⚠️ `modemst1`, `modemst2` y `fsg` guardan el **IMEI y la calibración, únicos de cada tablet**. El servidor de ficheros debe trabajar sobre una copia en RAM y **no escribir nunca en el eMMC**.

- Alimentaciones: L8, L16, L17 y L23. L16, L17 y L23 ya las pide el Bluetooth: habrá que contar quién las usa para que uno no se las apague al otro.
- Es el proyecto más largo después de la GPU: `ath10k` son decenas de miles de líneas.
- **Alternativas que ya funcionan:** adaptador de red USB, o Internet desde el móvil por USB o Bluetooth.

## GPU: Adreno 610

- **Referencias:** `drivers/gpu/drm/msm/adreno` (`a6xx_gpu.c`, y A610 en `a6xx_catalog.c`) y [Mesa](https://docs.mesa3d.org/drivers/freedreno.html) (freedreno y Turnip).
- **Ventaja:** la A610 no tiene GMU real; se manejan los relojes directamente (`gmu_wrapper`).

| Dato | Valor |
|---|---|
| Registros | `0x05900000` |
| Relojes | `0x05990000` |
| Interrupción | SPI 177 |
| Firmware | `a630_sqe.fw` (`/vendor/firmware`) y `a610_zap.*` (`apnhlos`) |

1. Encender GDSC y relojes y leer el identificador del chip.
2. Configurar su SMMU y cargar `a610_zap` (sale del modo seguro).
3. Cargar el microcódigo SQE y ejecutar una orden mínima.
4. **Lo enorme:** Windows necesita un driver de kernel WDDM y otro de Direct3D en modo usuario. No he encontrado ninguno abierto para Adreno. Mesa permite cambiar la capa que habla con el kernel, así que Vulkan (Turnip) sobre un driver propio sería un objetivo intermedio más realista que Direct3D.

abujcec tiene un primer driver (`T500Gpu`, rama `gpu-bringup` de su copia) que se carga y lee ajustes, sin tocar aún la GPU.

## Cámaras

- Bloque propio (3 CSIPHY, 3 CSID, 3 TFE) y sensores en el bus CCI. En Linux no está soportado para este chip.
- Haría falta alimentar los sensores, configurarlos por CCI, recibir la imagen en bruto y convertirla a color por software, con un driver AVStream encima.
- Mucho trabajo para poco uso. Lo último de la lista.

## Orden recomendado

1. ~~Venus, fase 2~~: hecha. TrustZone deja arrancar firmware desde Windows.
2. **ADSP con `T500Dsp`:** arrancarlo, SMEM, SMP2P y GLINK.
3. **Sensores**, para comprobar QRTR y QMI con algo sencillo.
4. **Sonido** por los altavoces.
5. **Wi-Fi**, reutilizando los puntos 2 y 3.
6. **Venus, fase 5**, en cualquier momento: no dependen del ADSP.

## Reglas para no romper nada

- Una **guarda** por paso: se escribe en el registro antes de tocar hardware y, si la vez anterior se cortó ahí, no se repite.
- Un solo dueño por recurso compartido (RPM, SMMU, ADSP).
- No escribir en `efs`, `persist`, `modemst1`, `modemst2` ni `fsg`.
- No subir tensiones por encima de las del DTB de la tablet.
- No tocar los pines del bus SE5 ni el GPIO 31: reinician la tablet.
- No subir firmware ni ficheros de Windows al repositorio.
- El código de Linux y Android es GPL en su mayoría (ath10k, ISC). Sirve para aprender registros y protocolos; copiarlo obliga a respetar su licencia.
