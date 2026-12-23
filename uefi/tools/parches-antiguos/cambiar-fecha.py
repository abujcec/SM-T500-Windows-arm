import struct,zlib,lzma,hashlib,sys,uuid
src,out=sys.argv[1],sys.argv[2]
img0=open(src,'rb').read()
ks,ka,rs,ra,ss,sa,ta,ps,hv,osv=struct.unpack_from('<10I',img0,8)
al=lambda x:(x+ps-1)//ps*ps
d=zlib.decompressobj(31); fd=bytearray(d.decompress(img0[ps:ps+ks])); dtb=d.unused_data
r=img0[ps+al(ks):ps+al(ks)+rs]
LZ=uuid.UUID('ee4e5898-3914-4259-9d6e-dc7bd79403cf').bytes_le
g=fd.find(LZ)
while fd[g-1]!=2: g=fd.find(LZ,g+1)
sec=g-4; o=sec-24
assert fd[sec+3]==2 and fd[o+18]==0x0b, (hex(sec),fd[o+18])
ssz=int.from_bytes(fd[sec:sec+3],'little'); doff=struct.unpack_from('<H',fd,sec+20)[0]
oldend=o+int.from_bytes(fd[o+20:o+23],'little')
dec=bytearray(lzma.LZMADecompressor(format=lzma.FORMAT_ALONE).decompress(bytes(fd[sec+doff:sec+ssz])))
print('ffs',hex(o),'sec',hex(sec),'dec',len(dec))


# --- Cambia la fecha de la BIOS en SMBIOS (UTF-16, 10 caracteres mm/dd/aaaa).  Para probar si la fecha de
# compilacion es lo que hace que las UEFI compiladas en diciembre se cuelguen tras bootmgfw.
nueva=sys.argv[3] if len(sys.argv)>3 else '12/13/2026'
assert len(nueva)==10
import re
pat=re.compile(rb'(?:\d\x00){2}/\x00(?:\d\x00){2}/\x00(?:\d\x00){4}')
ms=list(pat.finditer(bytes(dec)))
print('fechas encontradas:',[bytes(m.group()).decode('utf-16-le') for m in ms])
assert len(ms)==1, 'esperaba una sola fecha'
dec[ms[0].start():ms[0].end()]=nueva.encode('utf-16-le')
print('fecha ->',nueva)
filt=[{'id':lzma.FILTER_LZMA1,'dict_size':1<<24,'lc':3,'lp':0,'pb':2,'preset':9|lzma.PRESET_EXTREME}]
comp=bytes([0x5d])+struct.pack('<I',1<<24)+struct.pack('<Q',len(dec))+lzma.compress(bytes(dec),format=lzma.FORMAT_RAW,filters=filt)
def hs(h): h=bytearray(h); h[17]=0; h[23]=0; return sum(h)&0xFF
nsec=bytearray(fd[sec:sec+doff]); nsz=doff+len(comp); nsec[0:3]=nsz.to_bytes(3,'little')
hdr=bytearray(fd[o:o+24]); hdr[20:23]=(24+nsz).to_bytes(3,'little'); hdr[16]=0; hdr[16]=(-hs(hdr))&0xFF
body=bytes(hdr)+bytes(nsec)+comp
body+=b'\xff'*(-len(body)%8)
if len(body)>oldend-o:   # detras del fichero solo hay espacio libre (0xFF): se puede crecer
    assert set(fd[oldend:o+len(body)])=={0xff}, 'detras del FFS no hay espacio libre'
    print('FFS crece', len(body)-(oldend-o), 'bytes')
fd[o:max(oldend,o+len(body))]=body+b'\xff'*max(0,oldend-o-len(body))
c=zlib.compressobj(9,zlib.DEFLATED,31); nk=c.compress(bytes(fd))+c.flush()+dtb
def sha(*bs):
    h=hashlib.sha1()
    for b in bs: h.update(b); h.update(struct.pack('<I',len(b)))
    return h.digest()
hd=bytearray(img0[:ps]); struct.pack_into('<I',hd,8,len(nk)); hd[576:608]=sha(nk,r,b'',b'')+b'\0'*12
open(out,'wb').write(bytes(hd)+nk+b'\0'*(al(len(nk))-len(nk))+r+b'\0'*(al(rs)-rs))
# verify
im=open(out,'rb').read(); f2=zlib.decompressobj(31).decompress(im[ps:ps+len(nk)]); assert f2==bytes(fd); print('ok',out)
print('Xhci in dxe:', dec.count('XhciDxe'.encode('utf-16le')))
