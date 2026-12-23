/** @file
  Velocidad de la RAM en el Galaxy Tab A7 SM-T500 (SM6115).

  En Android la frecuencia de la DDR la sube y la baja el driver de bus de Qualcomm (votos al RPM).
  En Windows nadie la pide y la copia de memoria va a ~1,2 GB/s frente a ~2,0 GB/s en Android.
  Este driver, justo antes de arrancar Windows, usa el protocolo DDRGetInfo de DDRInfoDxe (binario de
  Qualcomm incluido en la UEFI) para pedir la frecuencia más alta de la tabla.  El voto lo hace la
  UEFI y se queda puesto en el RPM porque Windows no vuelve a votar.

  Resultado en \T500Ram.txt de la ESP (texto): revisión del protocolo, tabla de frecuencias,
  frecuencia antes y después.  Para desactivarlo: crear \T500RamNo.txt en la ESP.

  Por si el binario fuera de otra revisión del protocolo, solo se usan los primeros miembros, que
  son iguales en todas: Revision, GetDDRDetails, GetDDRFreqTable, GetDDRFreq, SetDDRFreq.
**/
#include <Uefi.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>
#include <Library/DebugLib.h>
#include <Library/PrintLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Protocol/SimpleFileSystem.h>
#include <Guid/FileInfo.h>

STATIC EFI_GUID  mDdrGuid = { 0x1a7c0eb8, 0x5646, 0x45f7, { 0xab, 0x20, 0xea, 0xe5, 0xda, 0x46, 0x40, 0xa2 } };

typedef struct {
  UINT32  freq_khz;
  UINT8   enable;
} DDR_FREQ;
typedef struct {
  DDR_FREQ  ddr_freq[14];
  UINT8     num_ddr_freqs;
  UINT32    *clk_period_address;
  UINT32    max_nom_ddr_freq;
} DDR_PLAN;

typedef struct _DDR_PROTO DDR_PROTO;
typedef EFI_STATUS (EFIAPI *DDR_DETAILS)(DDR_PROTO *This, VOID *Details);
typedef EFI_STATUS (EFIAPI *DDR_TABLE)(DDR_PROTO *This, DDR_PLAN *Plan);
typedef EFI_STATUS (EFIAPI *DDR_GETF)(DDR_PROTO *This, UINT32 *Khz);
typedef EFI_STATUS (EFIAPI *DDR_SETF)(DDR_PROTO *This, UINT32 Khz);
struct _DDR_PROTO {
  UINT64       Revision;
  DDR_DETAILS  GetDDRDetails;
  DDR_TABLE    GetDDRFreqTable;
  DDR_GETF     GetDDRFreq;
  DDR_SETF     SetDDRFreq;
};

STATIC BOOLEAN  mHecho;
STATIC CHAR8    mTexto[2048];
STATIC UINTN    mLen;

STATIC VOID
Ap (CONST CHAR8 *Fmt, ...)
{
  VA_LIST  Ap;
  VA_START (Ap, Fmt);
  mLen += AsciiVSPrint (mTexto + mLen, sizeof (mTexto) - mLen, Fmt, Ap);
  VA_END (Ap);
}

/* Abre la ESP de Windows (la que tiene \EFI\Microsoft\Boot\bootmgfw.efi). */
STATIC EFI_FILE_PROTOCOL *
AbrirEsp (VOID)
{
  EFI_HANDLE  *H;
  UINTN       N;
  if (EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gEfiSimpleFileSystemProtocolGuid, NULL, &N, &H))) {
    return NULL;
  }
  EFI_FILE_PROTOCOL  *Res = NULL;
  for (UINTN i = 0; i < N && Res == NULL; i++) {
    EFI_SIMPLE_FILE_SYSTEM_PROTOCOL  *Fs;
    EFI_FILE_PROTOCOL                *Raiz, *F;
    if (EFI_ERROR (gBS->HandleProtocol (H[i], &gEfiSimpleFileSystemProtocolGuid, (VOID **)&Fs)) ||
        EFI_ERROR (Fs->OpenVolume (Fs, &Raiz))) {
      continue;
    }
    if (!EFI_ERROR (Raiz->Open (Raiz, &F, L"\\EFI\\Microsoft\\Boot\\bootmgfw.efi", EFI_FILE_MODE_READ, 0))) {
      F->Close (F);
      Res = Raiz;
    } else {
      Raiz->Close (Raiz);
    }
  }
  FreePool (H);
  return Res;
}

STATIC BOOLEAN
Existe (EFI_FILE_PROTOCOL *Raiz, CHAR16 *Nombre)
{
  EFI_FILE_PROTOCOL  *F;
  if (EFI_ERROR (Raiz->Open (Raiz, &F, Nombre, EFI_FILE_MODE_READ, 0))) {
    return FALSE;
  }
  F->Close (F);
  return TRUE;
}

/* Escribe el informe en \T500Ram.txt; si no se puede, lo enseña 8 s en la pantalla. */
STATIC VOID
Guardar (EFI_FILE_PROTOCOL *Raiz)
{
  EFI_FILE_PROTOCOL  *F;
  EFI_STATUS         S = EFI_NOT_FOUND, Sw = EFI_NOT_STARTED, Sc = EFI_NOT_STARTED;
  if (Raiz == NULL) {
    goto Pantalla;
  }
  if (!EFI_ERROR (Raiz->Open (Raiz, &F, L"\\T500Ram.txt", EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE, 0))) {
    F->Delete (F);    /* para no dejar restos de un texto anterior más largo */
  }
  S = Raiz->Open (Raiz, &F, L"\\T500Ram.txt", EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE | EFI_FILE_MODE_CREATE, 0);
  if (!EFI_ERROR (S)) {
    UINTN Sz = mLen;
    Sw = F->Write (F, &Sz, mTexto);
    Sc = F->Close (F);
    if (!EFI_ERROR (Sw) && !EFI_ERROR (Sc)) {
      return;
    }
  }
Pantalla:
  Ap ("No se pudo guardar \\T500Ram.txt: ESP %a, abrir %r, escribir %r, cerrar %r\r\n",
      Raiz ? "encontrada" : "NO encontrada", S, Sw, Sc);
  if (gST->ConOut != NULL) {
    gST->ConOut->ClearScreen (gST->ConOut);
    Print (L"%a", mTexto);
    gBS->Stall (8 * 1000 * 1000);
  }
}

STATIC VOID
EFIAPI
AlArrancar (IN EFI_EVENT Event, IN VOID *Context)
{
  (VOID)Context;
  if (mHecho) {
    return;
  }
  mHecho = TRUE;
  gBS->CloseEvent (Event);

  EFI_FILE_PROTOCOL  *Esp = AbrirEsp ();
  DDR_PROTO          *D   = NULL;
  EFI_STATUS         S    = gBS->LocateProtocol (&mDdrGuid, NULL, (VOID **)&D);

  Ap ("T500 RamRapidaDxe\r\n");
  if (EFI_ERROR (S) || D == NULL) {
    Ap ("Protocolo DDRGetInfo: no encontrado (%r)\r\n", S);
    Guardar (Esp);
    return;
  }
  Ap ("Protocolo DDRGetInfo: revision 0x%lx\r\n", D->Revision);

  UINT32 Antes = 0;
  S = D->GetDDRFreq (D, &Antes);
  Ap ("Frecuencia actual: %u kHz (%r)\r\n", Antes, S);

  DDR_PLAN *Plan = AllocateZeroPool (4096);     /* de sobra por si la estructura de esta revisión es mayor */
  UINT32   Max   = 0;
  if (Plan != NULL) {
    S = D->GetDDRFreqTable (D, Plan);
    Ap ("Tabla (%r): %u frecuencias, max_nom %u kHz\r\n", S, Plan->num_ddr_freqs, Plan->max_nom_ddr_freq);
    for (UINTN i = 0; !EFI_ERROR (S) && i < Plan->num_ddr_freqs && i < 14; i++) {
      Ap ("  %u kHz %a\r\n", Plan->ddr_freq[i].freq_khz, Plan->ddr_freq[i].enable ? "activa" : "no");
      if (Plan->ddr_freq[i].enable && Plan->ddr_freq[i].freq_khz > Max && Plan->ddr_freq[i].freq_khz < 3000000) {
        Max = Plan->ddr_freq[i].freq_khz;
      }
    }
    FreePool (Plan);
  }

  if (Esp != NULL && Existe (Esp, L"\\T500RamNo.txt")) {
    Ap ("Desactivado (existe \\T500RamNo.txt): no se cambia\r\n");
  } else if (Max == 0 || Antes == 0) {
    Ap ("Sin tabla o sin frecuencia actual: no se cambia\r\n");
  } else if (Max <= Antes) {
    Ap ("Ya esta al maximo (%u kHz)\r\n", Max);
  } else {
    S = D->SetDDRFreq (D, Max);
    UINT32 Despues = 0;
    EFI_STATUS S2 = D->GetDDRFreq (D, &Despues);
    Ap ("SetDDRFreq(%u kHz): %r -> ahora %u kHz (%r)\r\n", Max, S, Despues, S2);
  }
  Guardar (Esp);
  if (Esp != NULL) {
    Esp->Close (Esp);
  }
}

EFI_STATUS
EFIAPI
RamRapidaEntry (IN EFI_HANDLE ImageHandle, IN EFI_SYSTEM_TABLE *SystemTable)
{
  EFI_EVENT  Ev;
  (VOID)ImageHandle;
  (VOID)SystemTable;
  return EfiCreateEventReadyToBootEx (TPL_CALLBACK, AlArrancar, NULL, &Ev);
}
