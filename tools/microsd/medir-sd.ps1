# Mide la microSD y comprueba que lo escrito se lee igual.  Usa un fichero temporal de 500 MB y lo borra.
$MB = 500
$d = Get-Disk | Where-Object { $_.BusType -eq 'SD' -and -not $_.IsBoot -and -not $_.IsSystem } | Select-Object -First 1
if (-not $d) { Write-Host 'No veo la tarjeta.'; exit 1 }
$l = (Get-Partition -DiskNumber $d.Number | Where-Object DriveLetter | Select-Object -First 1).DriveLetter
if (-not $l) { Write-Host 'La tarjeta no tiene letra.'; exit 1 }
if ((Get-Volume -DriveLetter $l).SizeRemaining -lt ($MB + 50) * 1MB) { Write-Host "En ${l}: no hay $MB MB libres."; exit 1 }
$a = 'C:\T500\sdprueba'; $b = "${l}:\sdprueba"; $c = 'C:\T500\sdvuelta'
New-Item -ItemType Directory -Force $a, $b, $c | Out-Null
try {
  Write-Host "Tarjeta en ${l}: ($($d.FriendlyName)).  Preparando $MB MB..."
  $buf = New-Object byte[] 1MB; $r = New-Object Random; $f = [IO.File]::Create("$a\datos.bin")
  for ($i = 0; $i -lt $MB; $i++) { $r.NextBytes($buf); $f.Write($buf, 0, $buf.Length) }
  $f.Dispose()
  Write-Host 'Escribiendo en la tarjeta...'
  $t = Measure-Command { robocopy $a $b datos.bin /J /NJH /NJS /NP | Out-Null }
  $w = $MB / $t.TotalSeconds
  Write-Host 'Leyendo de la tarjeta...'
  $t = Measure-Command { robocopy $b $c datos.bin /J /NJH /NJS /NP | Out-Null }
  $rd = $MB / $t.TotalSeconds
  $ok = (Get-FileHash "$a\datos.bin").Hash -eq (Get-FileHash "$c\datos.bin").Hash
  $txt = 'Escritura {0:N1} MB/s, lectura {1:N1} MB/s, datos {2}' -f $w, $rd, $(if ($ok) { 'IGUALES (bien)' } else { 'DISTINTOS (MAL)' })
  Write-Host "`n$txt`n" -ForegroundColor Green
  $txt | Out-File C:\T500\sd-velocidad.txt
} finally { Remove-Item $a, $b, $c -Recurse -Force -ErrorAction SilentlyContinue }
