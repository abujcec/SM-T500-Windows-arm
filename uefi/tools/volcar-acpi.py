# Extrae las tablas DSDT/SSDT del volumen DXE de una imagen boot de Mu-Silicium (para comprobar el resultado).
import struct,zlib,lzma,uuid,sys,re
img0=open(sys.argv[1],'rb').read(); outdir=sys.argv[2]
ks=struct.unpack_from('<I',img0,8)[0]; ps=struct.unpack_from('<I',img0,36)[0]
fd=zlib.decompressobj(31).decompress(img0[ps:ps+ks])
LZ=uuid.UUID('ee4e5898-3914-4259-9d6e-dc7bd79403cf').bytes_le
g=fd.find(LZ)
while fd[g-1]!=2: g=fd.find(LZ,g+1)
sec=g-4; ssz=int.from_bytes(fd[sec:sec+3],'little'); doff=struct.unpack_from('<H',fd,sec+20)[0]
dec=lzma.LZMADecompressor(format=lzma.FORMAT_ALONE).decompress(bytes(fd[sec+doff:sec+ssz]))
for sig in [b'DSDT',b'SSDT']:
    i=dec.find(sig)
    while i>=0:
        ln=struct.unpack_from('<I',dec,i+4)[0]
        if 36<ln<500000 and sum(dec[i:i+ln])%256==0:
            oem=re.sub(rb'[^A-Za-z0-9]',b'',dec[i+10:i+16]).decode()
            tid=re.sub(rb'[^A-Za-z0-9]',b'',dec[i+16:i+24]).decode()   # varias SSDT del mismo fabricante
            open(f"{outdir}/{sig.decode()}_{oem}_{tid}.aml",'wb').write(dec[i:i+ln]); print(sig, oem, tid, ln)
        i=dec.find(sig,i+1)
