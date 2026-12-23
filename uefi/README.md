# UEFI (Mu-Silicium, gta4lwifi)

Lo que este proyecto añade a [Mu-Silicium](https://github.com/Project-Silicium/Mu-Silicium). Lo une todo `.github/workflows/build-uefi.yml`.

- `overlay/` — ficheros que se copian encima de Mu-Silicium (plataforma, mapa de memoria, DTB, tablas ACPI, carga con la tablet apagada).
- `acpi/` — fuente de las tablas propias: dispositivos de los drivers, microSD y zona térmica.
- `variants/` — piezas que elige cada opción del workflow (`lpi`, `microsd`).
- `tools/` — generan o comprueban las tablas al compilar. `parches-antiguos/` son los parches sobre la imagen ya compilada que se usaban antes de compilarla aquí.
