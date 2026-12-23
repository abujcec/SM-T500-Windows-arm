"""Aplica a las tablas ACPI de la UEFI (antes de compilarla) los cambios del SM-T500 que hasta ahora se
parcheaban en la imagen ya hecha con parchear-uefi.py --tactil, tactil-irq.py y zona-termica.py.

Uso:  python3 acpi-t500.py DSDT.aml SSDT.aml
      (DSDT = Silicium-ACPI/Silicon/Qualcomm/Kamorta/DSDT.aml, SSDT = el de Samsung gta4lwifi, sin _LPI)
Modifica los dos ficheros en el sitio.  El resultado es byte a byte el de la UEFI que funciona.

  DSDT: Device(UFS0) -> Device(TSC1) (_HID HMXT8310, 4 regiones MMIO + Interrupt GSIV 259 = SPI 227,
        el resumen de interrupciones del TLMM); Device(CPU0..CPU7) sin _STA + ThermalZone TZ0
        (uefi/acpi/zona-termica.asl).
  SSDT: Scope(\\_SB.UFS0){_STA=0} -> Scope(\\_SB.TZ0_){_TZP=50}; External UFS0 -> TSC1.
"""
import os, struct, subprocess, sys, tempfile

dsdt_p, ssdt_p = sys.argv[1], sys.argv[2]
ds = bytearray(open(dsdt_p, 'rb').read())
ss = bytearray(open(ssdt_p, 'rb').read())
assert ds[:4] == b'DSDT' and ss[:4] == b'SSDT' and ss[10:16] == b'SAMSNG'


def fixsum(t):
    t[9] = 0
    t[9] = (-sum(t)) & 0xFF


# --- 1. UFS0 -> TSC1 (misma longitud, 109 bytes, relleno con Noop) -------------------------------
u = ds.find(b'\x5b\x82\x4b\x06UFS0')
assert u >= 0 and ds.find(b'TSC1') < 0, 'no encuentro Device(UFS0) o TSC1 ya existe'
body = (b'TSC1' + b'\x08_HID\x0dHMXT8310\x00' + b'\x08_UID\x01' + b'\x08_CRS\x11\x42\x04\x0a\x3e'
        + b''.join(b'\x86\x09\x00\x01' + struct.pack('<II', a, l) for a, l in
                   [(0x04A80000, 0x4000), (0x00500000, 0x400000), (0x00D00000, 0x400000),
                    (0x01400000, 0x1F0000), (0x04AC0000, 0x2000)])
        + b'\x79\x00')
new = b'\x5b\x82\x4b\x06' + body
new += b'\xa3' * (109 - len(new))
ds[u:u + 109] = new
print('DSDT: UFS0 -> TSC1')

# --- 2. Interrupcion del tactil: la region 0x00D00000 de TSC1 -> Interrupt GSIV 259 ----------------
t = ds.find(b'\x5b\x82\x4b\x06TSC1')
crs_old = b'\x08_CRS\x11\x42\x04\x0a\x3e'
c = ds.find(crs_old, t, t + 109)
assert c >= 0
data = c + len(crs_old)
mems = [ds[data + 12 * k:data + 12 * k + 12] for k in range(5)]
keep = [m for m in mems if struct.unpack_from('<I', m, 4)[0] != 0x00D00000]
assert len(keep) == 4
newdata = b''.join(keep) + b'\x89\x06\x00\x01\x01' + struct.pack('<I', 227 + 32) + b'\x79\x00'
newc = b'\x08_CRS\x11' + bytes([3 + len(newdata)]) + b'\x0a' + bytes([len(newdata)]) + newdata
old_len = len(crs_old) + 62
ds[c:c + old_len] = newc + b'\xa3' * (old_len - len(newc))
print('DSDT: TSC1 _CRS con Interrupt GSIV 259')

# --- 3. Zona termica TZ0 en el hueco de los _STA de CPU0-7 ----------------------------------------
asl = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'acpi', 'zona-termica.asl')
tmp = tempfile.mkdtemp()
subprocess.run(['iasl', '-p', os.path.join(tmp, 'tz'), asl], check=True, capture_output=True)
aml = open(os.path.join(tmp, 'tz.aml'), 'rb').read()[36:]
assert aml[0] == 0x10 and aml[3:8] == b'\\_SB_', aml[:8].hex()
tz = aml[8:]
a = ds.find(b'CPU0') - 3
e = ds.find(b'URS0') - 4
assert ds[a:a + 2] == b'\x5b\x82' and ds[e:e + 2] == b'\x5b\x82' and ds[a:e].count(b'_STA') == 8
assert len(tz) <= e - a
ds[a:e] = tz + b'\xa3' * (e - a - len(tz))
print('DSDT: CPU0-7 sin _STA + ThermalZone TZ0 (%d de %d bytes)' % (len(tz), e - a))
fixsum(ds)

# --- SSDT de Samsung --------------------------------------------------------------------------------
assert ss.count(b'UFS0') == 2
k = ss.rfind(b'UFS0')
m = ss.find(b'_STA\x00\xa4\x00', k) - 2
assert m > k - 2 and ss[m:m + 2] == b'\x14\x08'
ss[:] = ss.replace(b'UFS0', b'TSC1')
old = b'\x10\x14\\.\x5f\x53\x42\x5fTSC1\x14\x08_STA\x00\xa4\x00'
k = ss.find(old)
assert k >= 0
newz = b'\x10\x12\\.\x5f\x53\x42\x5fTZ0_\x08_TZP\x0a\x32'
ss[k:k + len(old)] = newz + b'\xa3' * (len(old) - len(newz))
fixsum(ss)
print('SSDT: Scope(UFS0){_STA} -> Scope(TZ0){_TZP=50}')

assert sum(ds) % 256 == 0 and sum(ss) % 256 == 0
open(dsdt_p, 'wb').write(ds)
open(ssdt_p, 'wb').write(ss)
print('ok')
