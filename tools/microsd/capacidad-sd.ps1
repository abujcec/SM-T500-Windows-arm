# Capacidad real de la microSD (como H2testw/f3): llena el espacio libre con un fichero, escribe marcas distintas y las
# lee sin cache.  Rapida: 1 MB de cada 32.  Con -Completa: todo.  No borra nada de la tarjeta; al final quita su fichero.
param([switch]$Completa)
$d = Get-Disk | Where-Object { $_.BusType -eq 'SD' -and -not $_.IsBoot -and -not $_.IsSystem } | Select-Object -First 1
if (-not $d) { Write-Host 'No veo la tarjeta.'; exit 1 }
$l = (Get-Partition -DiskNumber $d.Number | Where-Object DriveLetter | Sort-Object Size -Descending | Select-Object -First 1).DriveLetter
if (-not $l) { Write-Host 'La tarjeta no tiene letra.'; exit 1 }
$v = Get-Volume -DriveLetter $l
if ($v.FileSystem -ne 'NTFS') { Write-Host "La tarjeta esta en $($v.FileSystem); esta prueba necesita NTFS."; exit 1 }
Add-Type -TypeDefinition @'
using System;
using System.ComponentModel;
using System.Runtime.InteropServices;
public static class SdCapacidad {
  [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
  static extern IntPtr CreateFileW(string n, uint acc, uint sh, IntPtr sa, uint disp, uint fl, IntPtr t);
  [DllImport("kernel32.dll", SetLastError = true)] static extern bool CloseHandle(IntPtr h);
  [DllImport("kernel32.dll", SetLastError = true)] static extern bool SetFilePointerEx(IntPtr h, long d, IntPtr np, uint m);
  [DllImport("kernel32.dll", SetLastError = true)] static extern bool SetEndOfFile(IntPtr h);
  [DllImport("kernel32.dll", SetLastError = true)] static extern bool SetFileValidData(IntPtr h, long len);
  [DllImport("kernel32.dll", SetLastError = true)] static extern bool ReadFile(IntPtr h, IntPtr b, uint n, out uint k, IntPtr o);
  [DllImport("kernel32.dll", SetLastError = true)] static extern bool WriteFile(IntPtr h, IntPtr b, uint n, out uint k, IntPtr o);
  [DllImport("kernel32.dll", SetLastError = true)] static extern bool FlushFileBuffers(IntPtr h);
  [DllImport("kernel32.dll", SetLastError = true)] static extern IntPtr VirtualAlloc(IntPtr a, UIntPtr s, uint t, uint p);
  [DllImport("kernel32.dll")] static extern IntPtr GetCurrentProcess();
  [DllImport("advapi32.dll", SetLastError = true)] static extern bool OpenProcessToken(IntPtr p, uint a, out IntPtr t);
  [DllImport("advapi32.dll", CharSet = CharSet.Unicode, SetLastError = true)] static extern bool LookupPrivilegeValueW(string s, string n, out long l);
  [StructLayout(LayoutKind.Sequential, Pack = 4)] struct TP { public uint Count; public long Luid; public uint Attr; }
  [DllImport("advapi32.dll", SetLastError = true)] static extern bool AdjustTokenPrivileges(IntPtr t, bool d, ref TP n, uint l, IntPtr p, IntPtr r);
  const int MB = 1048576;
  static void Falla(string q) { throw new Exception(q + ": " + new Win32Exception(Marshal.GetLastWin32Error()).Message); }
  static ulong Semilla(long pos, ulong s) { ulong x = (ulong)pos * 0x9E3779B97F4A7C15UL ^ s; return x == 0 ? 1UL : x; }
  static void Rellenar(long[] b, long pos, ulong s) {
    ulong x = Semilla(pos, s);
    for (int i = 0; i < b.Length; i++) { x ^= x << 13; x ^= x >> 7; x ^= x << 17; b[i] = (long)x; }
  }
  // Devuelve { marcas, buenas, posicion del primer fallo (-1 = ninguno) }
  public static long[] Probar(string ruta, long tam, long paso) {
    IntPtr tok; long luid;
    if (!OpenProcessToken(GetCurrentProcess(), 0x28, out tok)) Falla("token");
    if (!LookupPrivilegeValueW(null, "SeManageVolumePrivilege", out luid)) Falla("privilegio");
    TP tp = new TP(); tp.Count = 1; tp.Luid = luid; tp.Attr = 2;
    if (!AdjustTokenPrivileges(tok, false, ref tp, 0, IntPtr.Zero, IntPtr.Zero) || Marshal.GetLastWin32Error() != 0) Falla("privilegio");
    CloseHandle(tok);
    IntPtr mem = VirtualAlloc(IntPtr.Zero, (UIntPtr)(uint)MB, 0x3000, 4);
    if (mem == IntPtr.Zero) Falla("memoria");
    long[] b = new long[MB / 8], c = new long[MB / 8];
    ulong s = (ulong)DateTime.Now.Ticks;
    IntPtr h = CreateFileW(ruta, 0xC0000000, 0, IntPtr.Zero, 2, 0x20000000 | 0x80000000, IntPtr.Zero);
    if (h == new IntPtr(-1)) Falla("crear el fichero");
    try {
      uint k;
      if (!SetFilePointerEx(h, tam, IntPtr.Zero, 0) || !SetEndOfFile(h)) Falla("reservar el espacio");
      if (!SetFileValidData(h, tam)) Falla("preparar el fichero");
      long total = 0, buenas = 0, malo = -1;
      for (long p = 0; p + MB <= tam; p += paso) total++;
      long n = 0;
      for (long p = 0; p + MB <= tam; p += paso) {
        Rellenar(b, p, s); Marshal.Copy(b, 0, mem, b.Length);
        if (!SetFilePointerEx(h, p, IntPtr.Zero, 0)) Falla("mover");
        if (!WriteFile(h, mem, MB, out k, IntPtr.Zero) || k != MB) Falla("escribir en " + p / MB + " MB");
        if (++n % 8 == 0 || n == total) Console.Write("\rEscribiendo {0,3} %  ", n * 100 / total);
      }
      FlushFileBuffers(h);
      Console.WriteLine();
      n = 0;
      for (long p = 0; p + MB <= tam; p += paso) {
        bool ok = SetFilePointerEx(h, p, IntPtr.Zero, 0) && ReadFile(h, mem, MB, out k, IntPtr.Zero) && k == MB;
        if (ok) {
          Marshal.Copy(mem, c, 0, c.Length); Rellenar(b, p, s);
          for (int i = 0; i < b.Length; i++) if (b[i] != c[i]) { ok = false; break; }
        }
        if (ok) buenas++; else if (malo < 0) malo = p;
        if (++n % 8 == 0 || n == total) Console.Write("\rComprobando {0,3} %  ", n * 100 / total);
      }
      Console.WriteLine();
      return new long[] { total, buenas, malo };
    } finally { CloseHandle(h); }
  }
}
'@
$tam = [long][Math]::Floor(($v.SizeRemaining - 100MB) / 1MB) * 1MB
if ($tam -lt 100MB) { Write-Host 'La tarjeta esta casi llena: vaciala antes.'; exit 1 }
$paso = 32MB; if ($Completa) { $paso = 1MB }
$f = "${l}:\sdcapacidad.tmp"
Write-Host ('Tarjeta en {0}: dice {1:N1} GB; se comprueban {2:N1} GB libres.  No la saques ni apagues la tablet.' -f $l, ($d.Size / 1e9), ($tam / 1e9))
$t = Get-Date
try { $r = [SdCapacidad]::Probar($f, $tam, $paso) } catch { Write-Host "ERROR: $($_.Exception.Message)" -ForegroundColor Red; exit 1 }
finally { Remove-Item $f -Force -ErrorAction SilentlyContinue }
$min = ((Get-Date) - $t).TotalMinutes
if ($r[1] -eq $r[0]) { $txt = 'CAPACIDAD REAL (bien): {0} marcas de {0} correctas en {1:N1} GB, {2:N0} min' -f $r[0], ($tam / 1e9), $min; $col = 'Green' }
else { $txt = 'MAL: solo {0} marcas de {1} correctas (unos {2:N1} GB buenos de {3:N1}); primer fallo a {4:N1} GB' -f $r[1], $r[0], ($tam * $r[1] / $r[0] / 1e9), ($tam / 1e9), ($r[2] / 1e9); $col = 'Red' }
Write-Host "`n$txt`n" -ForegroundColor $col
$txt | Out-File C:\T500\sd-capacidad.txt
