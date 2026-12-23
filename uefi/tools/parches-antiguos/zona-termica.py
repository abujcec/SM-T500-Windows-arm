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


# --- Zona termica para Windows (ThermalZone TZ0 con _TMP = el mas caliente de TSENS 6 (Gold) y 10 (Silver)).
# No cabe nada nuevo en el DSDT, asi que se reescribe el bloque Device(CPU0..CPU7) sin los _STA
# (todos devolvian 0x0F, que es lo mismo que no tenerlo) y con el ThermalZone detras; la fuente esta en
# acpi/zona-termica.asl (compilada con iasl: el cuerpo del Scope(\_SB)).  _TZP (sondeo cada 5 s) va en el
# SSDT de Samsung, en lugar del Scope(\_SB.TSC1){_STA=Ones} (sin _STA el dispositivo esta presente igual).
import subprocess, os, tempfile
asl=os.path.join(os.path.dirname(os.path.abspath(__file__)),'..','..','acpi','zona-termica.asl')
tmp=tempfile.mkdtemp(); subprocess.run(['iasl','-p',os.path.join(tmp,'tz'),asl],check=True,capture_output=True)
aml=open(os.path.join(tmp,'tz.aml'),'rb').read()[36:]
assert aml[0]==0x10 and aml[3:8]==b'\\_SB_', aml[:8].hex()
body=aml[8:]
def fixsum(t,i,ln): t[i+9]=0; t[i+9]=(-sum(t[i:i+ln]))&0xFF
ds=dec.find(b'DSDT')
while ds>=0 and dec[ds+10:ds+14]!=b'QCOM': ds=dec.find(b'DSDT',ds+1)
dl=struct.unpack_from('<I',dec,ds+4)[0]; t=dec[ds:ds+dl]
assert t.find(b'TZ0_')<0, 'ya tiene la zona termica'
a=t.find(b'CPU0')-3; e=t.find(b'URS0')-4
assert t[a:a+2]==b'\x5b\x82' and t[e:e+2]==b'\x5b\x82' and t[a:e].count(b'_STA')==8
assert len(body)<=e-a, (len(body),e-a)
dec[ds+a:ds+e]=body+b'\xa3'*(e-a-len(body)); fixsum(dec,ds,dl)
print('DSDT: CPU0-7 sin _STA + ThermalZone TZ0 (%d de %d bytes)'%(len(body),e-a))
si=dec.find(b'SSDT')
while si>=0 and dec[si+10:si+16]!=b'SAMSNG': si=dec.find(b'SSDT',si+1)
sl=struct.unpack_from('<I',dec,si+4)[0]
old=b'\x10\x14\\.\x5f\x53\x42\x5fTSC1\x14\x08_STA\x00\xa4\xff'
k=dec.find(old,si,si+sl); assert k>=0, 'no encuentro Scope(TSC1){_STA} en el SSDT de Samsung'
new=b'\x10\x12\\.\x5f\x53\x42\x5fTZ0_\x08_TZP\x0a\x32'
dec[k:k+len(old)]=new+b'\xa3'*(len(old)-len(new)); fixsum(dec,si,sl)
print('SSDT Samsung: Scope(TSC1){_STA} -> Scope(TZ0){_TZP=50}')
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
