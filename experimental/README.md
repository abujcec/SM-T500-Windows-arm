# Pruebas aparcadas

Nada de esta carpeta se compila con los drivers ni se instala.

- `T500HalExt/` — extensión del HAL para el temporizador (parada; workflow *build-halext*).
- `T500Display/` — driver de pantalla de prueba (muestra KMDOD de Microsoft). El brillo lo lleva T500Plataforma.
- `acelerometro/` — giro automático: el acelerómetro está detrás del ADSP y no se llegó a leer. Era parte de HimaxSpiTouch y no compila suelto.
- `touch-ssdt-antiguo.asl` — primera tabla ACPI del táctil; la actual va en la UEFI.
