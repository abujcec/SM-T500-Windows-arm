#!/bin/sh
# Compila halextt500.dll (ARM64) en Linux con clang + lld-link y la firma con un certificado de prueba con
# los EKU de firma de código y de extensión del HAL (1.3.6.1.4.1.311.61.5.1).  Hace falta testsigning.
#   PRUEBA_CARGA=1 (por defecto): pantalla azul al cargarla, para comprobar que Windows la carga.
set -e
cd "$(dirname "$0")"
OUT=${OUT:-build}; P=${PRUEBA_CARGA:-1}
mkdir -p "$OUT"
clang --target=aarch64-pc-windows-msvc -O1 -fno-stack-protector -ffreestanding -fms-extensions \
  -DPRUEBA_CARGA=$P -c halextt500.c -o "$OUT/halextt500.obj"
lld-link /DRIVER /DLL /RELEASE /SUBSYSTEM:NATIVE /MACHINE:ARM64 /ENTRY:HalExtensionInit /NODEFAULTLIB \
  /OUT:"$OUT/halextt500.dll" "$OUT/halextt500.obj"
[ -f "$OUT/prueba.key" ] || python3 mkcert.py "$OUT/prueba"
osslsigncode sign -certs "$OUT/prueba.crt" -key "$OUT/prueba.key" -h sha256 -in "$OUT/halextt500.dll" -out "$OUT/halextt500.s.dll" >/dev/null
mv "$OUT/halextt500.s.dll" "$OUT/halextt500.dll"
echo "$OUT/halextt500.dll"
