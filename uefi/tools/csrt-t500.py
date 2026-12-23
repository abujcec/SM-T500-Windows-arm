"""Tabla ACPI CSRT del SM-T500 para la extensión del HAL (experimental/T500HalExt).

Un grupo de recursos VendorId "SMTA", DeviceId 0x0001 -> winload carga la DLL de
HKLM\\SYSTEM\\...\\Control\\OSExtensionDatabase\\VEN_SMTA&DEV_0001\\HALExtension.
Fase 1 (21-dic): un descriptor de temporizador (tipo 2, subtipo 0) con el QTimer del SoC, para más
adelante: frame 0 en 0x0F121000 (qcom,msm-qtimer del SM6115, 19,2 MHz, GSIV 40 = SPI 8).
Uso: python3 csrt-t500.py salida.aml
"""
import struct, sys

def tabla(sig, rev, cuerpo, oemid=b"SAMSNG", tid=b"SM-T500 ", oemrev=1):
    n = 36 + len(cuerpo)
    h = sig + struct.pack("<IBB", n, rev, 0) + oemid + tid + struct.pack("<I", oemrev) + b"T500" + struct.pack("<I", 1)
    t = bytearray(h + cuerpo)
    t[9] = (-sum(t)) & 0xFF
    return bytes(t)

# descriptor: Length, Type, Subtype, Uid + datos (base, tamaño, frecuencia, GSIV)
datos = struct.pack("<QIII", 0x0F121000, 0x1000, 19200000, 40)
desc = struct.pack("<IHHI", 12 + len(datos), 2, 0, 0) + datos
# 21-dic: con el descriptor de temporizador Windows se queda en la rueda; de momento el grupo va vacío
# Por defecto: un descriptor de tipo propio (0x7F00) que el HAL no conoce y solo lee nuestra extensión,
# con los mismos datos del QTimer.  --vacio = grupo sin descriptores (arranca, AddResourceGroup no se llama)
if "--temporizador" not in sys.argv:
    desc = b"" if "--vacio" in sys.argv else struct.pack("<IHHI", 12 + len(datos), 0x7F00, 0, 0) + datos
grupo = struct.pack("<I4sIHHHHI", 24 + len(desc), b"SMTA", 0, 0x0001, 0, 1, 0, 0) + desc
open(sys.argv[1], "wb").write(tabla(b"CSRT", 0, grupo))
print("CSRT", 36 + len(grupo), "bytes")
