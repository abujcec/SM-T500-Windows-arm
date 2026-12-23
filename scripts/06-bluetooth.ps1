# Saca de la propia tablet los dos ficheros de firmware del Bluetooth (particion vendor de Android), con TWRP
# abierto.  En la tablet solo lee.  Son de Qualcomm/Samsung: no se pueden publicar, cada uno saca los suyos.
# Uso:  .\6-bluetooth.cmd      (o)  scripts\06-bluetooth.ps1 [-Out carpeta] [-Imagen vendor.img ya copiada]
param([string]$Out = (Join-Path (Split-Path -Parent $PSScriptRoot) 'bluetooth-microsd\firmware'), [string]$Imagen = '')
. (Join-Path $PSScriptRoot 'common.ps1')

# Busca "vendor" en los metadatos LP de super (geometria en 0x1000, primera cabecera en 0x3000).
function Get-VendorExtent([byte[]]$d) {
  if ($d.Length -lt 0x4000 -or [BitConverter]::ToUInt32($d, 0x1000) -ne 0x616C4467) { throw 'super no tiene metadatos LP: ¿se ha borrado Android de esta tablet?' }
  $h = 0x3000
  if ([BitConverter]::ToUInt32($d, $h) -ne 0x414C5030) { throw 'No encuentro la cabecera LP en super.' }
  $t = $h + [int][BitConverter]::ToUInt32($d, $h + 8)
  $pOff = [int][BitConverter]::ToUInt32($d, $h + 80); $pNum = [int][BitConverter]::ToUInt32($d, $h + 84); $pTam = [int][BitConverter]::ToUInt32($d, $h + 88)
  $eOff = [int][BitConverter]::ToUInt32($d, $h + 92); $eTam = [int][BitConverter]::ToUInt32($d, $h + 100)
  for ($i = 0; $i -lt $pNum; $i++) {
    $p = $t + $pOff + $i * $pTam
    $n = [Text.Encoding]::ASCII.GetString($d, $p, 36).TrimEnd([char]0)
    if ($n -ne 'vendor' -and $n -ne 'vendor_a') { continue }
    $prim = [int][BitConverter]::ToUInt32($d, $p + 40); $num = [int][BitConverter]::ToUInt32($d, $p + 44)
    if ($num -ne 1) { throw "vendor esta en $num trozos y este script solo sabe con uno." }
    $e = $t + $eOff + $prim * $eTam
    if ([BitConverter]::ToUInt32($d, $e + 8) -ne 0) { throw 'vendor no es un trozo lineal de super.' }
    return [pscustomobject]@{ Inicio = [long][BitConverter]::ToUInt64($d, $e + 12); Sectores = [long][BitConverter]::ToUInt64($d, $e) }
  }
  throw 'No encuentro la particion vendor dentro de super.'
}

# ---- Lector minimo de ext4 (solo lectura; ficheros con extents) ----
function Read-At([long]$Pos, [int]$N) {
  $b = New-Object byte[] $N
  [void]$script:fs.Seek($Pos, [IO.SeekOrigin]::Begin)
  $k = 0
  while ($k -lt $N) { $r = $script:fs.Read($b, $k, $N - $k); if ($r -le 0) { throw 'La imagen de vendor esta cortada.' }; $k += $r }
  return ,$b
}
function Open-Ext4([string]$Ruta) {
  $script:fs = [IO.File]::OpenRead($Ruta)
  $s = Read-At 1024 1024
  if ([BitConverter]::ToUInt16($s, 56) -ne 0xEF53) { throw 'vendor no es ext4.' }
  $script:bs = [int](1024 -shl [int][BitConverter]::ToUInt32($s, 24))
  $script:ipg = [long][BitConverter]::ToUInt32($s, 40)
  $script:its = [int][BitConverter]::ToUInt16($s, 88)
  $script:gds = 32
  if ([BitConverter]::ToUInt32($s, 96) -band 0x80) { $script:gds = [int][BitConverter]::ToUInt16($s, 254) }
  $script:gdt = [long]([BitConverter]::ToUInt32($s, 20) + 1) * $script:bs
}
function Get-Inodo([long]$N) {
  $g = [long][Math]::Floor(($N - 1) / $script:ipg)
  $d = Read-At ($script:gdt + $g * $script:gds) $script:gds
  $tabla = [long][BitConverter]::ToUInt32($d, 8)
  if ($script:gds -ge 64) { $tabla += [long][BitConverter]::ToUInt32($d, 40) * 4294967296 }
  return ,(Read-At ($tabla * $script:bs + (($N - 1) % $script:ipg) * $script:its) $script:its)
}
function Copy-Extents([byte[]]$n, [int]$o, [byte[]]$dst) {
  if ([BitConverter]::ToUInt16($n, $o) -ne 0xF30A) { throw 'Fichero sin extents: formato no esperado.' }
  $num = [int][BitConverter]::ToUInt16($n, $o + 2); $prof = [int][BitConverter]::ToUInt16($n, $o + 6)
  for ($i = 1; $i -le $num; $i++) {
    $e = $o + 12 * $i
    if ($prof -gt 0) {
      $hijo = [long][BitConverter]::ToUInt32($n, $e + 4) + [long][BitConverter]::ToUInt16($n, $e + 8) * 4294967296
      Copy-Extents (Read-At ($hijo * $script:bs) $script:bs) 0 $dst
      continue
    }
    $len = [int][BitConverter]::ToUInt16($n, $e + 4)
    if ($len -gt 32768) { continue }                       # reservado sin escribir: ceros
    $pos = [long][BitConverter]::ToUInt32($n, $e) * $script:bs
    $fis = [long][BitConverter]::ToUInt32($n, $e + 8) + [long][BitConverter]::ToUInt16($n, $e + 6) * 4294967296
    $c = [Math]::Min([long]$len * $script:bs, $dst.Length - $pos)
    if ($c -le 0) { continue }
    [Array]::Copy((Read-At ($fis * $script:bs) ([int]$c)), 0, $dst, $pos, $c)
  }
}
function Get-Contenido([long]$N) {
  $i = Get-Inodo $N
  $dst = New-Object byte[] ([int][BitConverter]::ToUInt32($i, 4))
  if ($dst.Length) { Copy-Extents $i 40 $dst }
  return ,$dst
}
function Find-Entrada([long]$Dir, [string]$Nombre) {
  $d = Get-Contenido $Dir
  $p = 0
  while ($p + 8 -le $d.Length) {
    $ino = [long][BitConverter]::ToUInt32($d, $p); $rl = [int][BitConverter]::ToUInt16($d, $p + 4)
    if ($rl -lt 8) { break }
    if ($ino -and [Text.Encoding]::UTF8.GetString($d, $p + 8, $d[$p + 6]) -ceq $Nombre) { return $ino }
    $p += $rl
  }
  return [long]0
}

$temporal = $false
if (-not $Imagen) {
  Write-Host '[1/3] Buscando vendor en la tablet...'
  Assert-Device
  $tmp = Join-Path ([IO.Path]::GetTempPath()) 'sm-t500-bt'
  New-Item -ItemType Directory -Force -Path $tmp | Out-Null
  $r = Invoke-DeviceScript 'dd if=/dev/block/by-name/super of=/tmp/super-cab.bin bs=4096 count=64 2>/dev/null && echo BIEN' 'super.sh'
  if ($r.Out -notmatch 'BIEN') { throw "No pude leer super: $($r.Err) $($r.Out)" }
  $c = Copy-FromDevice '/tmp/super-cab.bin' (Join-Path $tmp 'super-cab.bin')
  if (-not $c.Ok) { throw "No pude copiar la cabecera de super: $($c.Msg)" }
  $v = Get-VendorExtent ([IO.File]::ReadAllBytes((Join-Path $tmp 'super-cab.bin')))
  if (($v.Inicio % 8) -or ($v.Sectores % 8)) { throw 'vendor no esta alineada a 4096 bytes.' }
  Write-Host ("[2/3] Copiando vendor al PC ({0} MB, tarda un poco)..." -f [int]($v.Sectores / 2048))
  $sh = "rm -f /tmp/vendor.img; dd if=/dev/block/by-name/super of=/tmp/vendor.img bs=4096 skip=$($v.Inicio / 8) count=$($v.Sectores / 8) 2>/dev/null && echo BIEN"
  $r = Invoke-DeviceScript $sh 'vendor.sh' 600
  if ($r.Out -notmatch 'BIEN') { throw "No pude leer vendor: $($r.Err) $($r.Out)" }
  $Imagen = Join-Path $tmp 'vendor.img'; $temporal = $true
  $c = Copy-FromDevice '/tmp/vendor.img' $Imagen 1800
  [void](Invoke-Adb @('shell', 'rm', '-f', '/tmp/vendor.img', '/tmp/super-cab.bin') 60)
  if (-not $c.Ok) { throw "No pude copiar vendor: $($c.Msg)" }
}

Write-Host '[3/3] Sacando el firmware...'
Open-Ext4 (Resolve-Path -LiteralPath $Imagen).Path
try {
  $dir = Find-Entrada 2 'firmware'
  if (-not $dir) { throw 'vendor no tiene la carpeta firmware.' }
  New-Item -ItemType Directory -Force -Path $Out | Out-Null
  foreach ($f in 'apbtfw11.tlv', 'apnv11.bin') {
    $i = Find-Entrada $dir $f
    if (-not $i) { throw "No encuentro $f en vendor/firmware." }
    $b = Get-Contenido $i
    # Cabecera TLV: byte 0 = tipo, bytes 1-3 = longitud de lo que sigue a los 4 primeros bytes
    if ($b.Length -lt 1000 -or ([int]$b[1] + 256 * [int]$b[2] + 65536 * [int]$b[3]) -ne $b.Length - 4) { throw "$f no tiene el formato esperado." }
    $dest = Join-Path $Out $f
    [IO.File]::WriteAllBytes($dest, $b)
    Write-Host ("  {0}  {1} bytes  sha256 {2}" -f $f, $b.Length, (Get-FileHash -Algorithm SHA256 -LiteralPath $dest).Hash.ToLower())
  }
} finally {
  $script:fs.Dispose()
  if ($temporal) { Remove-Item -LiteralPath $Imagen -Force -ErrorAction SilentlyContinue }
}
Write-Host "Listo: el firmware esta en $Out"
