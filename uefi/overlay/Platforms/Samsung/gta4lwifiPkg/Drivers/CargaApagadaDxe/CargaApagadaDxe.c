/** @file
  Carga con la tablet apagada (Galaxy Tab A7 SM-T500, SM6115).

  Con la tablet apagada, al enchufar el cargador el cargador de arranque de Samsung la enciende
  (modo de carga) y arranca la particion boot, que es esta UEFI.  Este driver mira en el PMIC por
  que se encendio y, si fue solo por el cable, en lugar de arrancar Windows muestra una pantalla
  de carga y espera:
    - boton de encendido mantenido 1 s  -> sigue el arranque de Windows;
    - pulsacion corta                   -> vuelve a mostrar la pantalla (se apaga a los 20 s);
    - cable desenchufado                -> se apaga la tablet.
  El chip de carga (PMI632) carga solo mientras tanto.

  Razon de encendido: PON del PM6125 (SID 0), PON_REASON1 en 0x08C0 (PON gen2):
    0x80 tecla de encendido, 0x40 cable (CBLPWR), 0x01 reinicio por hardware.
  Medido en la tablet (18-dic): boton 0x80, reinicio 0x01, cargador con la tablet apagada 0x40,
  reinicio con el cargador puesto 0x41.  Pantalla de carga si está el cable y no la tecla:
  (razon & 0xC0) == 0x40 (también al reiniciar con el cargador puesto, pedido el 18-dic).

  Lectura del PMIC por el arbitro SPMI v5 (observador del EE 0), como el driver T500Pmic de Windows.
**/
#include <Uefi.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiRuntimeServicesTableLib.h>
#include <Library/UefiLib.h>
#include <Library/IoLib.h>
#include <Library/DebugLib.h>
#include <Library/PrintLib.h>
#include <Library/BaseMemoryLib.h>

#define SPMI_CORE      0x01C40000UL
#define SPMI_CORE_LEN  0x1100
#define SPMI_CNFG      0x01C0A000UL
#define SPMI_OBS       0x03E00000UL     /* observador del EE 0 */
#define ARB_VERSION    0x0000
#define ARB_APID_MAP(n) (0x900 + 4 * (n))
#define ARB_OWNER(n)    (0x700 + 4 * (n))
#define ARB_MAX_APID   ((SPMI_CORE_LEN - 0x900) / 4)
#define OBS_CMD        0x00
#define OBS_STATUS     0x08
#define OBS_RDATA0     0x18
#define OP_EXT_READL   1u

/* Periféricos que se usan: SID 0 PON (0x08), SID 2 CHGR (0x10), USBIN (0x13), QG (0x48), DCDC (0x11) y,
   opcional, TYPEC (0x15) para la carga rápida. */
typedef struct { UINT8 Sid; UINT8 Periph; UINT16 Apid; } PERIF;
STATIC PERIF mPerif[] = { { 0, 0x08, 0xFFFF }, { 2, 0x10, 0xFFFF }, { 2, 0x13, 0xFFFF }, { 2, 0x48, 0xFFFF }, { 2, 0x11, 0xFFFF },
                          { 2, 0x15, 0xFFFF } };
#define N_OBLIG 5   /* los 5 primeros son imprescindibles */
#define P_PON   0
#define P_CHGR  1
#define P_USBIN 2
#define P_QG    3
#define P_DCDC  4
#define P_TYPEC 5

STATIC BOOLEAN mHecho;

STATIC
BOOLEAN
BuscarApids (VOID)
{
  UINT32  Ver = MmioRead32 (SPMI_CORE + ARB_VERSION);
  if (Ver < 0x50000000 || Ver >= 0x60000000) {
    return FALSE;
  }
  for (UINT32 n = 0; n < ARB_MAX_APID; n++) {
    UINT32 Reg = MmioRead32 (SPMI_CORE + ARB_APID_MAP (n));
    if (Reg == 0) {
      continue;
    }
    UINT32 Ppid  = (Reg >> 8) & 0xFFF;
    UINT32 Owner = MmioRead32 (SPMI_CNFG + ARB_OWNER (n)) & 7;
    for (UINTN i = 0; i < ARRAY_SIZE (mPerif); i++) {
      if ((Ppid & 0xFF) != mPerif[i].Periph || (Ppid >> 8) != mPerif[i].Sid) {
        continue;
      }
      if (mPerif[i].Apid == 0xFFFF || Owner == 0) {
        mPerif[i].Apid = (UINT16)n;
      }
    }
  }
  for (UINTN i = 0; i < N_OBLIG; i++) {
    if (mPerif[i].Apid == 0xFFFF) {
      return FALSE;
    }
  }
  return TRUE;
}

/* Lee Len (1..4) bytes del periférico P a partir del registro Reg (0x00-0xFF). */
STATIC
BOOLEAN
SpmiLeer (UINTN P, UINT8 Reg, UINT8 *Buf, UINTN Len)
{
  UINTN   Off = SPMI_OBS + 0x80 * (UINTN)mPerif[P].Apid;
  UINT32  St  = 0;

  MmioWrite32 (Off + OBS_CMD, (OP_EXT_READL << 27) | ((UINT32)Reg << 4) | ((UINT32)(Len - 1) & 7));
  for (UINTN t = 0; t < 1000; t++) {
    St = MmioRead32 (Off + OBS_STATUS);
    if (St & 1) {
      break;
    }
    gBS->Stall (1);
  }
  if (!(St & 1) || (St & 0xE)) {
    return FALSE;
  }
  UINT32 D = MmioRead32 (Off + OBS_RDATA0);
  for (UINTN k = 0; k < Len; k++) {
    Buf[k] = (UINT8)(D >> (8 * k));
  }
  return TRUE;
}

STATIC
UINT8
Leer1 (UINTN P, UINT8 Reg, UINT8 Defecto)
{
  UINT8 v;
  return SpmiLeer (P, Reg, &v, 1) ? v : Defecto;
}


/* ---------- Escritura en el PMIC y carga rápida (20-dic) ----------
   Canal de escritura del APID (0x01E00000 + 0x10000 * apid), solo si es del EE 0 (como T500Pmic). */
#define SPMI_CHNLS  0x01E00000UL
#define RW_CMD      0x00
#define RW_STATUS   0x08
#define RW_WDATA0   0x10

STATIC
BOOLEAN
SpmiEscribir (UINTN P, UINT8 Reg, UINT8 Val)
{
  if (mPerif[P].Apid == 0xFFFF || (MmioRead32 (SPMI_CNFG + ARB_OWNER (mPerif[P].Apid)) & 7) != 0) {
    return FALSE;
  }
  UINTN   Ch = SPMI_CHNLS + 0x10000 * (UINTN)mPerif[P].Apid;
  UINT32  St = 0;
  MmioWrite32 (Ch + RW_WDATA0, Val);
  MmioWrite32 (Ch + RW_CMD, (0u << 27) | ((UINT32)Reg << 4));   /* OP_EXT_WRITEL, 1 byte */
  for (UINTN t = 0; t < 1000; t++) {
    St = MmioRead32 (Ch + RW_STATUS);
    if (St & 1) {
      break;
    }
    gBS->Stall (1);
  }
  return (St & 1) && !(St & 0xE);
}

/* Lo mismo que hace T500Pmic en Windows: con un cargador USB-C que anuncia 3 A (o 1,5 A) por el Rp se sube el
   límite de entrada (ICL, USBIN 0x70) a eso y la carga de la batería (FCC, CHGR 0x61) a 2,5 A.  El AICL del PMIC
   baja la corriente si el cargador no aguanta; JEITA y la regulación térmica del chip siguen activas.
   Antes de arrancar Windows se dejan los valores que había (T500Pmic hace lo suyo). */
STATIC BOOLEAN  mCrActivo;
STATIC UINT8    mCrFcc0, mCrIcl0, mCrOpt0, mCrOvr0;
STATIC UINT32   mCrIclMa;

STATIC
VOID
CargaRapida (VOID)
{
  if (mCrActivo || mPerif[P_TYPEC].Apid == 0xFFFF) {
    return;
  }
  UINT8   Snk = Leer1 (P_TYPEC, 0x06, 0);       /* TYPE_C_SNK_STATUS: bit1 Rp 3 A, bit2 Rp 1,5 A */
  UINT32  Icl = (Snk & 0x02) ? 3000 : (Snk & 0x04) ? 1500 : 0;
  if (Icl == 0) {
    return;                                       /* cargador sin anuncio de corriente: se deja como está */
  }
  STATIC BOOLEAN Guardado;                       /* los valores originales se guardan solo la primera vez */
  if (!Guardado) {
    if (!SpmiLeer (P_CHGR, 0x61, &mCrFcc0, 1) || !SpmiLeer (P_USBIN, 0x70, &mCrIcl0, 1) ||
        !SpmiLeer (P_USBIN, 0x66, &mCrOpt0, 1) || !SpmiLeer (P_USBIN, 0x42, &mCrOvr0, 1)) {
      return;
    }
    Guardado = TRUE;
  }
  if (!SpmiEscribir (P_CHGR, 0x61, 2500 / 50)) {
    DEBUG ((DEBUG_WARN, "CargaApagada: sin permiso de escritura en el PMIC; carga normal\n"));
    return;
  }
  mCrActivo = TRUE;
  mCrIclMa  = Icl;
  (VOID)SpmiEscribir (P_USBIN, 0x70, (UINT8)(Icl / 50));
  (VOID)SpmiEscribir (P_USBIN, 0x66, (UINT8)((mCrOpt0 & ~0x03) | 0x01));   /* modo HC */
  (VOID)SpmiEscribir (P_USBIN, 0x42, 0x01);                                  /* ICL override */
  DEBUG ((DEBUG_WARN, "CargaApagada: carga rapida ICL %u mA, FCC 2500 mA (antes FCC %02x ICL %02x)\n", Icl, mCrFcc0, mCrIcl0));
}

STATIC
VOID
CargaRapidaFin (VOID)
{
  if (!mCrActivo) {
    return;
  }

  (VOID)SpmiEscribir (P_USBIN, 0x42, mCrOvr0);
  (VOID)SpmiEscribir (P_USBIN, 0x70, mCrIcl0);
  (VOID)SpmiEscribir (P_USBIN, 0x66, mCrOpt0);
  (VOID)SpmiEscribir (P_CHGR, 0x61, mCrFcc0);
  mCrActivo = FALSE;
}

/* ---------- Medidor de batería CW2017 (I2C 0x63) por I2C por software en GPIO6 (SDA) / GPIO7 (SCL) ----------
 * Igual que T500Pmic (i2cbb.c): drenador abierto, bajo = OE=1 con salida 0, alto = OE=0 (pull-ups de la placa).
 * Al terminar se dejan los dos pines como estaban. */
#define TLMM_BASE     0x00500000UL
#define TLMM_CTL(n)   (TLMM_BASE + 0x1000UL * (n))
#define TLMM_IO(n)    (TLMM_BASE + 0x1000UL * (n) + 4)
#define CTL_OE        (1u << 9)
#define CTL_LIBRES    (~((0xFu << 2) | CTL_OE | 0x3u | (0x7u << 6)))   /* sin función, OE, pull ni fuerza */
#define SDA 6
#define SCL 7
STATIC UINT32 mCtl[2], mCtlOrig[2];

STATIC VOID Bajo (UINTN Pin) { MmioWrite32 (TLMM_CTL (Pin), mCtl[Pin - SDA] | CTL_OE); }
STATIC VOID Suelto (UINTN Pin) { MmioWrite32 (TLMM_CTL (Pin), mCtl[Pin - SDA]); }
STATIC UINT32 Nivel (UINTN Pin) { return MmioRead32 (TLMM_IO (Pin)) & 1; }
STATIC VOID Espera (VOID) { gBS->Stall (5); }

STATIC BOOLEAN SclAlto (VOID)
{
  Suelto (SCL);
  for (UINTN t = 0; t < 1000; t++) {
    if (Nivel (SCL)) {
      return TRUE;
    }
    gBS->Stall (1);
  }
  return FALSE;
}
STATIC BOOLEAN Inicio (VOID) { Suelto (SDA); if (!SclAlto ()) return FALSE; Espera (); Bajo (SDA); Espera (); Bajo (SCL); Espera (); return TRUE; }
STATIC VOID Fin (VOID) { Bajo (SDA); Espera (); SclAlto (); Espera (); Suelto (SDA); Espera (); }
STATIC BOOLEAN Escribir (UINT8 v)
{
  for (INTN i = 7; i >= 0; i--) {
    if (v & (1 << i)) Suelto (SDA); else Bajo (SDA);
    Espera (); if (!SclAlto ()) return FALSE; Espera (); Bajo (SCL);
  }
  Suelto (SDA); Espera ();
  if (!SclAlto ()) return FALSE;
  BOOLEAN Ack = Nivel (SDA) == 0;
  Espera (); Bajo (SCL); Espera ();
  return Ack;
}
STATIC UINT8 Leer (BOOLEAN Ack)
{
  UINT8 v = 0;
  Suelto (SDA);
  for (INTN i = 7; i >= 0; i--) {
    Espera (); SclAlto ();
    if (Nivel (SDA)) v |= (UINT8)(1 << i);
    Espera (); Bajo (SCL);
  }
  if (Ack) Bajo (SDA); else Suelto (SDA);
  Espera (); SclAlto (); Espera (); Bajo (SCL); Suelto (SDA); Espera ();
  return v;
}

/* Lee Len registros del CW2017 desde Reg.  Configura y devuelve los pines como estaban. */
STATIC BOOLEAN CwLeer (UINT8 Reg, UINT8 *Buf, UINTN Len)
{
  BOOLEAN Ok = FALSE;
  for (UINTN i = 0; i < 2; i++) {
    mCtlOrig[i] = MmioRead32 (TLMM_CTL (SDA + i));
    if (((mCtlOrig[i] & (0xFu << 2)) == 0) && (mCtlOrig[i] & CTL_OE)) {
      return FALSE;     /* el pin es una salida GPIO de otra cosa: no se toca */
    }
    mCtl[i] = mCtlOrig[i] & CTL_LIBRES;
  }
  for (UINTN i = 0; i < 2; i++) {
    MmioWrite32 (TLMM_IO (SDA + i), 0);
    MmioWrite32 (TLMM_CTL (SDA + i), mCtl[i]);
  }
  for (UINTN k = 0; k < 9 && !Nivel (SDA); k++) {   /* recuperar el bus */
    Bajo (SCL); Espera (); SclAlto (); Espera ();
  }
  Fin ();
  if (Inicio () && Escribir (0x63 << 1) && Escribir (Reg) && Inicio () && Escribir ((0x63 << 1) | 1)) {
    for (UINTN i = 0; i < Len; i++) {
      Buf[i] = Leer (i + 1 < Len);
    }
    Ok = TRUE;
  }
  Fin ();
  for (UINTN i = 0; i < 2; i++) {
    MmioWrite32 (TLMM_CTL (SDA + i), mCtlOrig[i]);
  }
  return Ok;
}

/* % (en 1/256), mV y temperatura (décimas de °C) del CW2017, como CwSample de T500Pmic.
 * FALSE si no contesta o no está en modo normal. */
STATIC BOOLEAN CwMedir (UINTN *Pct256, UINTN *mV, INTN *TempDc)
{
  UINT8 b[7] = { 0 };
  if (!CwLeer (0x02, b, 7)) {     /* 0x02 VCELL (2), 0x04 SOC (2), 0x06 TEMP, 0x07, 0x08 MODO */
    return FALSE;
  }
  *mV     = (((UINTN)b[0] << 8) | b[1]) * 5 / 16;
  *Pct256 = ((UINTN)b[2] << 8) | b[3];
  if (*Pct256 > 100 * 256) {
    *Pct256 = 100 * 256;
  }
  *TempDc = (INTN)b[4] * 10 / 2 - 400;
  return b[6] == 0x00 && b[2] <= 100 && *mV > 2500 && *mV < 4600;
}

/* % aproximado por tensión (la misma tabla que T500Pmic; cargando marca algo de más). */
STATIC
UINTN
PorTension (UINTN mV)
{
  STATIC CONST UINT16 Ocv[] = { 3400, 3600, 3700, 3750, 3800, 3850, 3900, 3950, 4000, 4100, 4200, 4300, 4350 };
  STATIC CONST UINT8  Pct[] = {    0,    3,    8,   20,   33,   45,   55,   62,   69,   81,   91,   98,  100 };
  if (mV <= Ocv[0]) {
    return 0;
  }
  for (UINTN i = 1; i < ARRAY_SIZE (Ocv); i++) {
    if (mV < Ocv[i]) {
      return Pct[i - 1] + (mV - Ocv[i - 1]) * (Pct[i] - Pct[i - 1]) / (Ocv[i] - Ocv[i - 1]);
    }
  }
  return 100;
}

/* ---------- Cargador puesto pero sin cargar (21-dic, lo mismo que T500Pmic en Windows) ----------
   A veces el PMIC deja de cargar con el cargador puesto (0 mA y el % bajando) y vuelve al desenchufar y
   enchufar.  Si la carga esta parada (estado 0 o 7) con entrada: reconectar (quitar la proteccion 0x1572 bit4 y
   Type-C apagado 0,5 s) a los 2 s, luego a los 5 s y a los 10 s.  Si sigue igual, no se fuerza mas: aviso en
   pantalla hasta desenchufar. */
STATIC UINTN  mSinCargaN, mSinCargaIntento;
STATIC UINT8  mSinCargaAviso;   /* 1 = sigue sin cargar tras 3 reconexiones, 2 = con aviso de humedad */

STATIC
VOID
Reconectar (VOID)
{
  UINT8 Wp = 0, Modo = 0;
  if (!SpmiLeer (P_TYPEC, 0x44, &Modo, 1)) {
    return;
  }
  if (SpmiLeer (P_TYPEC, 0x72, &Wp, 1) && (Wp & 0x10)) {
    (VOID)SpmiEscribir (P_TYPEC, 0x72, (UINT8)(Wp & ~0x10));
  }
  (VOID)SpmiEscribir (P_TYPEC, 0x44, 0x01);                 /* TYPEC_DISABLE_CMD */
  gBS->Stall (500 * 1000);
  (VOID)SpmiEscribir (P_TYPEC, 0x44, (Modo == 0xEE || (Modo & 0x01)) ? 0x00 : Modo);
}

/* Cada 100 ms.  Devuelve TRUE si acaba de reconectar (para volver a poner la carga rapida). */
STATIC
BOOLEAN
VigilarCarga (BOOLEAN Cable)
{
  STATIC CONST UINTN Espera[3] = { 20, 50, 100 };   /* decimas de segundo */
  STATIC UINTN       Descon;
  if (mPerif[P_TYPEC].Apid == 0xFFFF) {
    return FALSE;
  }
  UINT8   Cs     = Leer1 (P_CHGR, 0x06, 0) & 7;
  BOOLEAN Parada = Cable && (Cs == 0 || Cs == 7);
  Descon = Cable ? 0 : Descon + 1;
  if (Descon >= 30) {                         /* desenchufado de verdad (3 s): empezar de cero */
    mSinCargaIntento = 0; mSinCargaAviso = 0; mSinCargaN = 0;
  }
  if (!Parada) {
    if (!mSinCargaAviso) {
      mSinCargaIntento = 0;
    }
    mSinCargaN = 0;
    return FALSE;
  }
  if (mSinCargaAviso || ++mSinCargaN < Espera[mSinCargaIntento < 3 ? mSinCargaIntento : 2]) {
    return FALSE;
  }
  mSinCargaN = 0;
  if (mSinCargaIntento < 3) {
    mSinCargaIntento++;
    DEBUG ((DEBUG_WARN, "CargaApagada: sin cargar (estado %u); reconexion %u/3\n", Cs, mSinCargaIntento));
    Reconectar ();
    mCrActivo = FALSE;                        /* volver a poner la carga rapida (los originales ya estan guardados) */
    return TRUE;
  }
  mSinCargaAviso = (Leer1 (P_TYPEC, 0x0B, 0) & 0x80) ? 2 : 1;
  return FALSE;
}

/* ---------- Medidas de la carga (cada 5 s, también con la pantalla en negro) ---------- */
#define CAPACIDAD_MAH  7040
typedef struct {
  BOOLEAN  Ok, DelMedidor;
  UINTN    Pct256, mV;
  INTN     TempDc, mA;        /* mA > 0 = entra en la batería */
  UINTN    IclmA;             /* límite de corriente de entrada del cargador */
  UINT8    Estado, Apsd;
  UINTN    T0, Pct0;          /* primera muestra para la velocidad de carga (décimas de s, %/256) */
  UINTN    T;                 /* décimas de segundo desde que salió la pantalla */
} MEDIDA;
STATIC MEDIDA mM;

STATIC
VOID
Medir (UINTN Tick)
{
  UINT8 V[4] = { 0 };
  mM.T = Tick;
  mM.DelMedidor = CwMedir (&mM.Pct256, &mM.mV, &mM.TempDc);
  if (SpmiLeer (P_QG, 0xC0, V, 4)) {      /* QG: tensión (194,637 uV) y corriente (152,588 uA, > 0 = descarga) */
    INT16 Ir = (INT16)(V[2] | (V[3] << 8));
    mM.mA = -(INTN)(((INT64)Ir * 152588LL) / 1000000LL);
    if (!mM.DelMedidor) {
      mM.mV     = (UINTN)(((UINT64)(V[0] | (V[1] << 8)) * 194637ULL) / 1000000ULL);
      mM.Pct256 = PorTension (mM.mV) * 256;
      mM.TempDc = -9999;
    }
  }
  mM.Ok     = mM.mV > 2500 && mM.mV < 4600;
  mM.Estado = Leer1 (P_CHGR, 0x06, 0xFF) & 7;          /* BATTERY_CHARGER_STATUS_1 */
  mM.Apsd   = Leer1 (P_USBIN, 0x08, 0);                /* APSD_RESULT_STATUS */
  mM.IclmA  = (UINTN)Leer1 (P_DCDC, 0x07, 0) * 50;     /* ICL_STATUS, 50 mA por paso */
  if (mM.Ok && mM.DelMedidor && mM.T0 == 0) {
    mM.T0 = Tick; mM.Pct0 = mM.Pct256;
  }
}

STATIC CONST CHAR16 *
NombreEstado (UINT8 e)
{
  STATIC CONST CHAR16 *N[] = { L"inhibida", L"goteo", L"precarga", L"carga rapida", L"carga final (taper)",
                               L"completa", L"en pausa", L"desactivada" };
  return N[e & 7];
}

STATIC CONST CHAR16 *
NombreCargador (UINT8 a)
{
  if (a & 0x40) return L"Quick Charge 3";
  if (a & 0x20) return L"Quick Charge 2";
  if (a & 0x10) return L"flotante";
  if (a & 0x08) return L"cargador (DCP)";
  if (a & 0x04) return L"puerto de carga (CDP)";
  if (a & 0x02) return L"OCP";
  if (a & 0x01) return L"puerto USB de PC (SDP)";
  return L"desconocido";
}

STATIC
VOID
Linea (UINTN Fila, CONST CHAR16 *Fmt, ...)
{
  CHAR16   Buf[100];
  VA_LIST  Ap;
  VA_START (Ap, Fmt);
  UnicodeVSPrint (Buf, sizeof (Buf), Fmt, Ap);
  VA_END (Ap);
  gST->ConOut->SetCursorPosition (gST->ConOut, 2, Fila);
  gST->ConOut->OutputString (gST->ConOut, Buf);
}

STATIC
VOID
Pantalla (BOOLEAN Visible)
{
  EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL  *Con = gST->ConOut;

  if (Con == NULL) {
    return;
  }
  Con->SetAttribute (Con, EFI_TEXT_ATTR (EFI_LIGHTGREEN, EFI_BLACK));
  Con->ClearScreen (Con);
  Con->EnableCursor (Con, FALSE);
  if (!Visible) {
    return;
  }
  Linea (2, L"Cargando la bateria");
  Con->SetAttribute (Con, EFI_TEXT_ATTR (EFI_WHITE, EFI_BLACK));
  if (!mM.Ok) {
    Linea (4, L"Bateria: sin lectura");
  } else {
    UINTN Pct10 = mM.Pct256 * 10 / 256;
    Linea (4, L"Bateria:      %s%d,%d %%", mM.DelMedidor ? L"" : L"~", (INT32)(Pct10 / 10), (INT32)(Pct10 % 10));
    Linea (5, L"Tension:      %d mV", (INT32)mM.mV);
    Linea (6, L"Corriente:    %d mA %s", (INT32)mM.mA, mM.mA >= 0 ? L"(entrando)" : L"(saliendo)");
    if (mM.mA > 0) {
      Linea (7, L"Potencia:     %d mW", (INT32)(mM.mV * (UINTN)mM.mA / 1000));
    }
    if (mM.TempDc > -9999) {
      INTN t = mM.TempDc < 0 ? -mM.TempDc : mM.TempDc;
      Linea (8, L"Temperatura:  %s%d,%d C", mM.TempDc < 0 ? L"-" : L"", (INT32)(t / 10), (INT32)(t % 10));
    }
    Linea (9,  L"Estado:       %s", NombreEstado (mM.Estado));
    Linea (10, L"Cargador:     %s, limite de entrada %d mA", NombreCargador (mM.Apsd), (INT32)mM.IclmA);

    /* Velocidad de carga: con el % del medidor, a partir de 1 minuto de medidas. */
    UINTN Dt = mM.T - mM.T0;                                /* décimas de segundo */
    if (mM.DelMedidor && mM.T0 != 0 && Dt >= 600 && mM.Pct256 > mM.Pct0) {
      UINTN Dp        = mM.Pct256 - mM.Pct0;                     /* subida en 1/256 de % */
      UINTN Milesimas = Dp * 10000 / (256 * Dt);                 /* milésimas de % por segundo */
      UINTN CentMin   = Dp * 60000 / (256 * Dt);                 /* centésimas de % por minuto */
      Linea (12, L"Velocidad:    +%d,%03d %%/s   (+%d,%02d %%/min)", (INT32)(Milesimas / 1000), (INT32)(Milesimas % 1000),
             (INT32)(CentMin / 100), (INT32)(CentMin % 100));
      if (mM.Pct256 < 100 * 256) {
        UINTN Seg = (100 * 256 - mM.Pct256) * Dt / (10 * Dp);   /* lo que falta al ritmo medido */
        Linea (13, L"Tiempo hasta el 100 %%:  %d h %02d min (segun la velocidad medida)", (INT32)(Seg / 3600), (INT32)((Seg / 60) % 60));
      }
    } else if (mM.mA > 50 && mM.Pct256 < 100 * 256) {
      UINTN Min = (100 * 256 - mM.Pct256) * CAPACIDAD_MAH * 60 / 256 / 100 / (UINTN)mM.mA;
      Linea (12, L"Velocidad:    midiendo... (hace falta 1 minuto)");
      Linea (13, L"Tiempo hasta el 100 %%:  ~%d h %02d min (segun la corriente)", (INT32)(Min / 60), (INT32)(Min % 60));
    }
    if (mM.Estado == 5) {
      Linea (13, L"Carga completa.                                                ");
    }
  }
  if (mSinCargaAviso) {
    Con->SetAttribute (Con, EFI_TEXT_ATTR (EFI_YELLOW, EFI_BLACK));
    Linea (14, L"AVISO: el cargador esta puesto pero no carga (3 reconexiones sin exito).");
    Linea (15, mSinCargaAviso == 2 ? L"Posible humedad o suciedad en el conector: secalo y vuelve a enchufar."
                                   : L"Desenchufa y vuelve a enchufar el cargador.");
  } else if (mSinCargaIntento) {
    Linea (14, L"Carga parada: reconectando el cargador (%d/3)...", (INT32)mSinCargaIntento);
  }
  Con->SetAttribute (Con, EFI_TEXT_ATTR (EFI_LIGHTGRAY, EFI_BLACK));
  Linea (16, L"Manten pulsado el boton de encendido para arrancar Windows.");
  Linea (17, L"Pulsacion corta: encender la pantalla.  Sin cargador: se apaga.");
}

/*
  Panel dormido mientras la pantalla de carga esta en negro (19-dic).  Antes solo se borraba la pantalla y la
  retroiluminacion seguia encendida.  El panel HX83102E controla su luz: se le manda por DSI (DSI0 0x05E94000,
  modo FIFO de comandos, igual que brillo.c de T500Plataforma) DCS 0x28 (display off) + 0x10 (sleep in) para
  dormirlo y 0x11 (sleep out) + 0x29 (display on) para despertarlo.
*/
#define DSI0                 0x05E94000UL
#define DSI_CTRL             0x0004
#define DSI_CMD_DMA_CTRL     0x003C
#define DSI_DMA_CMD_OFFSET   0x0048
#define DSI_DMA_CMD_LENGTH   0x004C
#define DSI_TRIG_CTRL        0x0084
#define DSI_DMA_SW_TRIGGER   0x0090
#define DSI_INT_CTRL         0x0110
#define DSI_TPG_CTRL         0x015C
#define DSI_TPG_DMA_INIT     0x017C
#define DSI_TPG_FIFO_RESET   0x01EC

STATIC BOOLEAN  mPanelDormido = FALSE;

STATIC
BOOLEAN
EnviarDcs (UINT8 Cmd)
{
  UINT32 W0 = 1u | (0x39u << 16) | (0xC0u << 24);          /* DCS long write, 1 byte, ultimo */
  UINT32 W1 = Cmd | 0xFFFFFF00u;
  UINT32 Ctrl = MmioRead32 (DSI0 + DSI_CTRL);
  UINT32 Trig = MmioRead32 (DSI0 + DSI_TRIG_CTRL);
  UINT32 Dma  = MmioRead32 (DSI0 + DSI_CMD_DMA_CTRL);
  if ((Ctrl & 1) == 0) {
    return FALSE;                                          /* DSI apagado */
  }
  MmioWrite32 (DSI0 + DSI_TRIG_CTRL, (Trig & ~0x7u) | 0x4);
  MmioWrite32 (DSI0 + DSI_CTRL, Ctrl | (1u << 2));
  MmioWrite32 (DSI0 + DSI_TPG_CTRL, (1u << 1) | (1u << 2) | (0x3u << 16));
  MmioWrite32 (DSI0 + DSI_TPG_DMA_INIT, W0);
  MmioWrite32 (DSI0 + DSI_TPG_DMA_INIT, W1);
  MmioWrite32 (DSI0 + DSI_CMD_DMA_CTRL, (Dma & ~((1u << 31) | (1u << 30) | (1u << 26))) | (1u << 30) | (1u << 28));
  MmioWrite32 (DSI0 + DSI_DMA_CMD_OFFSET, 0);
  MmioWrite32 (DSI0 + DSI_DMA_CMD_LENGTH, 8);
  MmioWrite32 (DSI0 + DSI_INT_CTRL, MmioRead32 (DSI0 + DSI_INT_CTRL) | 1u);
  MmioWrite32 (DSI0 + DSI_DMA_SW_TRIGGER, 1);
  BOOLEAN Hecho = FALSE;
  for (UINTN i = 0; i < 200 && !Hecho; i++) {
    if (MmioRead32 (DSI0 + DSI_INT_CTRL) & 1u) {
      Hecho = TRUE;
    } else {
      gBS->Stall (100);
    }
  }
  MmioWrite32 (DSI0 + DSI_INT_CTRL, MmioRead32 (DSI0 + DSI_INT_CTRL) | 1u);
  MmioWrite32 (DSI0 + DSI_TPG_CTRL, 0);
  MmioWrite32 (DSI0 + DSI_TPG_FIFO_RESET, 1);
  gBS->Stall (1);
  MmioWrite32 (DSI0 + DSI_TPG_FIFO_RESET, 0);
  MmioWrite32 (DSI0 + DSI_CMD_DMA_CTRL, Dma);
  MmioWrite32 (DSI0 + DSI_CTRL, Ctrl);
  MmioWrite32 (DSI0 + DSI_TRIG_CTRL, Trig);
  return Hecho;
}

STATIC
VOID
PanelEncendido (BOOLEAN Encender)
{
  if (Encender == !mPanelDormido) {
    return;
  }
  if (Encender) {
    EnviarDcs (0x11);
    gBS->Stall (120 * 1000);
    EnviarDcs (0x29);
    gBS->Stall (20 * 1000);
    mPanelDormido = FALSE;
  } else {
    EnviarDcs (0x28);
    gBS->Stall (20 * 1000);
    EnviarDcs (0x10);
    gBS->Stall (120 * 1000);
    mPanelDormido = TRUE;
  }
}

STATIC
VOID
EFIAPI
AlArrancarCarga (IN EFI_EVENT Event, IN VOID *Context)
{
  (VOID)Context;
  if (mHecho) {
    return;
  }
  mHecho = TRUE;
  gBS->CloseEvent (Event);

  if (!BuscarApids ()) {
    DEBUG ((DEBUG_WARN, "CargaApagada: sin SPMI, se sigue\n"));
    return;
  }
  UINT8 Razon = Leer1 (P_PON, 0xC0, 0);
  DEBUG ((DEBUG_WARN, "CargaApagada: PON_REASON1 = 0x%02x\n", Razon));
  if ((Razon & 0xC0) != 0x40) {
    return;   /* botón, reinicio u otra cosa: arranque normal */
  }
  if (Razon & 0x01) {
    /* Reinicio con cable.  Si es el de un PC (APSD = SDP), p. ej. al salir de TWRP: arranque normal.  La deteccion
       del tipo de cable puede no haber terminado aun, asi que se espera hasta 1,5 s (19-dic: al salir del recovery
       a veces entraba en la pantalla de carga y, al quitar el cable, la tablet se apagaba). */
    for (UINTN i = 0; i < 15; i++) {
      if (Leer1 (P_USBIN, 0x08, 0) & 0x01) {
        return;
      }
      if ((Leer1 (P_USBIN, 0x10, 0x10) & 0x10) == 0) {
        return;   /* ya no hay cable: arranque normal */
      }
      gBS->Stall (100 * 1000);
    }
  }

  gBS->SetWatchdogTimer (0, 0, 0, NULL);
  CargaRapida ();
  Medir (1);
  Pantalla (TRUE);

  UINTN  Visible = 200;   /* décimas de segundo que queda encendida la pantalla */
  UINTN  Pulsado = 0;
  UINTN  SinCable = 0;
  UINTN  Tick = 0;
  for (;;) {
    gBS->Stall (100 * 1000);
    Tick++;
    BOOLEAN Tecla = (Leer1 (P_PON, 0x10, 0) & 0x01) != 0;     /* PON INT_RT_STS bit0 = KPDPWR */
    BOOLEAN Cable = (Leer1 (P_USBIN, 0x10, 0x10) & 0x10) != 0;   /* USBIN INT_RT_STS bit4 = enchufado */

    if (Tecla) {
      if (++Pulsado >= 10) {      /* 1 s mantenido: arrancar */
        CargaRapidaFin ();
        PanelEncendido (TRUE);
        gST->ConOut->SetAttribute (gST->ConOut, EFI_TEXT_ATTR (EFI_LIGHTGRAY, EFI_BLACK));
        gST->ConOut->ClearScreen (gST->ConOut);
        return;
      }
    } else {
      if (Pulsado > 0) {          /* pulsación corta: encender la pantalla otra vez */
        PanelEncendido (TRUE);
        Medir (Tick);
        Pantalla (TRUE);
        Visible = 200;
      }
      Pulsado = 0;
    }

    if (VigilarCarga (Cable)) {
      CargaRapida ();
      Medir (Tick);
      if (Visible > 0) {
        Pantalla (TRUE);
      }
    }

    SinCable = Cable ? 0 : SinCable + 1;
    if (SinCable >= 20) {         /* 2 s sin cable */
      if (Razon & 0x01) {         /* venia de un reinicio (se queria arrancar): seguir con Windows en vez de apagar */
        CargaRapidaFin ();
        PanelEncendido (TRUE);
        gST->ConOut->SetAttribute (gST->ConOut, EFI_TEXT_ATTR (EFI_LIGHTGRAY, EFI_BLACK));
        gST->ConOut->ClearScreen (gST->ConOut);
        return;
      }
      gRT->ResetSystem (EfiResetShutdown, EFI_SUCCESS, 0, NULL);   /* encendida solo por el cargador: apagar */
    }

    if ((Tick % 50) == 0) {
      CargaRapida ();             /* por si el anuncio de corriente del cargador aun no estaba al entrar */
      Medir (Tick);               /* medidas cada 5 s, aunque la pantalla esté en negro */
    }
    if (Visible > 0) {
      if (--Visible == 0) {
        Pantalla (FALSE);         /* pantalla en negro para gastar menos */
        PanelEncendido (FALSE);   /* y el panel dormido: sin retroiluminacion */
      } else if ((Tick % 50) == 0) {
        Pantalla (TRUE);          /* actualizar cada 5 s */
      }
    }
  }
}

/*
  20-dic: QUITADO.  Subir aqui la CPU a velocidad media (PERF_STATE 0x920 de qcom,cpufreq-hw) antes de Windows
  dejaba la copia de memoria en 1,1-1,5 GB/s en vez de 4,1 (todo iba lento), aunque luego el gobernador pusiera
  la CPU al maximo.  Probado: misma UEFI sin esto = 4,1 GB/s.  La specialize vuelve a ir a la velocidad del
  cargador de arranque.
*/

STATIC
VOID
EFIAPI
AlArrancar (IN EFI_EVENT Event, IN VOID *Context)
{
  AlArrancarCarga (Event, Context);   /* pantalla de carga si toca; si vuelve, se arranca Windows */
}

EFI_STATUS
EFIAPI
CargaApagadaEntry (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_EVENT  Ev;
  (VOID)ImageHandle;
  (VOID)SystemTable;
  return EfiCreateEventReadyToBootEx (TPL_CALLBACK, AlArrancar, NULL, &Ev);
}
