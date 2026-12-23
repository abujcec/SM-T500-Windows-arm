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

# --- Interrupcion del tactil: en _CRS de TSC1 (DSDT) cambia la region MMIO 0x00D00000 (tile "east" del
# TLMM, que el driver no usa) por Interrupt(ResourceConsumer, Level, ActiveHigh, Exclusive) {259}:
# GIC SPI 227 = resumen de interrupciones del TLMM (sm6115.dtsi).  El tamano del dispositivo no cambia.
def fixsum(t,i,ln): t[i+9]=0; t[i+9]=(-sum(t[i:i+ln]))&0xFF
ds=dec.find(b'DSDT')
while ds>=0 and dec[ds+10:ds+14]!=b'QCOM': ds=dec.find(b'DSDT',ds+1)
assert ds>=0, 'no encuentro el DSDT'
dl=struct.unpack_from('<I',dec,ds+4)[0]
t=dec[ds:ds+dl].find(b'\x5b\x82\x4b\x06TSC1'); assert t>=0, 'no hay TSC1 (falta --tactil)'
t+=ds
crs_old=b'\x08_CRS\x11\x42\x04\x0a\x3e'
c=dec.find(crs_old,t,t+109); assert c>=0, 'el _CRS de TSC1 ya no es el original (ya parcheado?)'
data=c+len(crs_old)
mems=[dec[data+12*k:data+12*k+12] for k in range(5)]
assert all(m[:4]==b'\x86\x09\x00\x01' for m in mems) and dec[data+60:data+62]==b'\x79\x00'
keep=[m for m in mems if struct.unpack_from('<I',m,4)[0]!=0x00D00000]; assert len(keep)==4
irq=b'\x89\x06\x00\x01\x01'+struct.pack('<I',227+32)
newdata=b''.join(keep)+irq+b'\x79\x00'            # 48 + 9 + 2 = 59
new=b'\x08_CRS\x11'+bytes([3+len(newdata)])+b'\x0a'+bytes([len(newdata)])+newdata
old_len=len(crs_old)+62
assert len(new)<=old_len
dec[c:c+old_len]=new+b'\xa3'*(old_len-len(new))     # relleno con Noop dentro del Device
fixsum(dec,ds,dl); assert sum(dec[ds:ds+dl])%256==0
print('TSC1 _CRS: 0x00D00000 -> Interrupt GSIV',227+32,'(SPI 227); relleno',old_len-len(new))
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
