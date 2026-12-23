/*
 * pmic.c — diagnóstico de solo lectura del PMI632 por SPMI (ver pmic.h).
 *
 * Protocolo del árbitro v5 tomado de Linux drivers/spmi/spmi-pmic-arb.c:
 *   - core + 0x900 + 4*n : tabla APID -> PPID (bits 19:8 = SID<<8 | periférico)
 *   - cnfg + 0x700 + 4*n : propietario (EE) de cada APID (bits 2:0)
 *   - obsrvr + 0x10000*ee + 0x80*apid : canal de lectura
 *        +0x00 CMD   = (opcode << 27) | (dirección baja << 4) | (bytes - 1)
 *        +0x08 STATUS  bit0 hecho, bit1 fallo, bit2 denegado, bit3 descartado
 *        +0x18 RDATA0
 * Registros del cargador y del QG: smb5-reg.h y qg-reg.h del kernel de Samsung.
 */
#include <ntddk.h>
#include <wdf.h>
#include "device.h"
#include "pmic.h"
#include "util.h"
#include "i2cbb.h"
#include "../../common/t500typec.h"

#define SPMI_CORE_PHYS    0x01C40000ULL
#define SPMI_CORE_LEN     0x1100
#define SPMI_CNFG_PHYS    0x01C0A000ULL
#define SPMI_CNFG_LEN     0x1000
#define SPMI_OBS_PHYS     0x03E00000ULL     /* EE 0 */
#define SPMI_OBS_LEN      0x10000
#define ARB_VERSION       0x0000
#define ARB_APID_MAP(n)   (0x900 + 4 * (n))
#define ARB_OWNER(n)      (0x700 + 4 * (n))
#define ARB_MAX_APID      ((SPMI_CORE_LEN - 0x900) / 4)
#define OBS_CMD           0x00
#define OBS_STATUS        0x08
#define OBS_RDATA0        0x18
#define OP_EXT_READL      1u
#define SPMI_CHNLS_PHYS   0x01E00000ULL     /* canales de escritura: + 0x10000 * apid */
#define RW_CMD            0x00
#define RW_STATUS         0x08
#define RW_WDATA0         0x10
#define OP_EXT_WRITEL     0u
#define REG_OTG           0x1140            /* DCDC_CMD_OTG, bit0 = OTG encendido */

#define PMI_SID           2

#define XHCI_PHYS        0x04E00000ULL
#define XHCI_LEN         0xD000
#define DWC3_GCTL        0xC110        /* bits 13:12 PRTCAPDIR: 1 = host */
#define GCC_USB30_GDSCR  0x1A004       /* bit31 PWR_ON, bit0 SW_COLLAPSE */
#define GCC_USB30_MASTER 0x1A010       /* CBCR, bit31 CLK_OFF */

/* Periféricos del PMI632 que se leen (dirección alta). */
/* SID 2 (PMI632): cargador y QG.  SID 0 (PM6125): PON (encendido/Volumen-), GPIO5 (Volumen+), RTC.
 * Las direcciones de SID 0 se escriben como 0x1xxxx en el código (bit 16 = SID 0). */
static const UCHAR PmicSid[]     = { 2, 2, 2, 2, 2, 2, 2, 0, 0, 0 };
static const UCHAR PmicPeriphs[] = { 0x10, 0x11, 0x12, 0x13, 0x15, 0x16, 0x48, 0x08, 0xC4, 0x60 };
static const char *PmicNames[]   = { "CHGR", "DCDC", "BATIF", "USBIN", "TYPEC", "MISC", "QG", "PON", "GPIO5", "RTC" };
#define PM0(a) (0x10000u | (a))      /* registro del PM6125 (SID 0) */
#define NPERIPH (sizeof(PmicPeriphs) / sizeof(PmicPeriphs[0]))

/* Registros de estado que se vigilan (se registra cualquier cambio). */
static const USHORT Watch[] = {
    0x1006, 0x1007, 0x1010,           /* estado de carga 1/2, RT del cargador */
    0x110B, 0x1110, 0x1140,           /* power path, RT del DCDC, OTG */
    0x1210,                           /* RT de BATIF (batería presente, temperatura) */
    0x1308, 0x1310, 0x1340,           /* APSD, RT de USBIN (bit4 = enchufado), suspend */
    0x1506, 0x1508, 0x1509, 0x150B,   /* Type-C: sink, source, máquina, misc */
    0x150F, 0x1510, 0x1544,           /* micro-USB, RT de Type-C, modo configurado */
    0x4808,                           /* estado del QG */
};
#define NWATCH (sizeof(Watch) / sizeof(Watch[0]))

static KSTART_ROUTINE PmicThread;

static ULONG ParamGet(PCWSTR Name, ULONG Default)
{
    ULONG value = Default;
    WDFKEY key = NULL;
    UNICODE_STRING name;
    RtlInitUnicodeString(&name, Name);
    if (NT_SUCCESS(WdfDriverOpenParametersRegistryKey(WdfGetDriver(), KEY_READ,
                                                      WDF_NO_OBJECT_ATTRIBUTES, &key))) {
        ULONG v = 0;
        if (NT_SUCCESS(WdfRegistryQueryULong(key, &name, &v))) value = v;
        WdfRegistryClose(key);
    }
    return value;
}

static VOID ParamSet(PCWSTR Name, ULONG Value, BOOLEAN Remove)
{
    WDFKEY key = NULL;
    UNICODE_STRING name;
    RtlInitUnicodeString(&name, Name);
    if (NT_SUCCESS(WdfDriverOpenParametersRegistryKey(WdfGetDriver(), KEY_SET_VALUE | KEY_QUERY_VALUE,
                                                      WDF_NO_OBJECT_ATTRIBUTES, &key))) {
        if (Remove) (VOID)WdfRegistryRemoveValue(key, &name);
        else        (VOID)WdfRegistryAssignULong(key, &name, Value);
        (VOID)ZwFlushKey(WdfRegistryWdmGetHandle(key));
        WdfRegistryClose(key);
    }
}

static ULONG Rd32(PUCHAR b, ULONG o) { return READ_REGISTER_ULONG((volatile ULONG *)(b + o)); }

static PUCHAR MapPhys(ULONGLONG Phys, SIZE_T Len)
{
    PHYSICAL_ADDRESS pa; pa.QuadPart = (LONGLONG)Phys;
    return (PUCHAR)MmMapIoSpaceEx(pa, Len, PAGE_READWRITE | PAGE_NOCACHE);
}

static VOID Unmap(PMIC_STATE *p)
{
    if (p->DcdcRw) { MmUnmapIoSpace(p->DcdcRw, PAGE_SIZE);     p->DcdcRw = NULL; }
    if (p->TypecRw){ MmUnmapIoSpace(p->TypecRw, PAGE_SIZE);    p->TypecRw = NULL; }
    if (p->ChgrRw) { MmUnmapIoSpace(p->ChgrRw, PAGE_SIZE);     p->ChgrRw = NULL; }
    if (p->UsbinRw){ MmUnmapIoSpace(p->UsbinRw, PAGE_SIZE);    p->UsbinRw = NULL; }
    if (p->Xhci)   { MmUnmapIoSpace(p->Xhci, XHCI_LEN);        p->Xhci = NULL; }
    if (p->Core)   { MmUnmapIoSpace(p->Core, SPMI_CORE_LEN);  p->Core = NULL; }
    if (p->Cnfg)   { MmUnmapIoSpace(p->Cnfg, SPMI_CNFG_LEN);  p->Cnfg = NULL; }
    if (p->Obsrvr) { MmUnmapIoSpace(p->Obsrvr, SPMI_OBS_LEN); p->Obsrvr = NULL; }
}

/* Tabla APID: como pmic_arb_read_apid_map_v5 (prefiere la entrada cuyo dueño es el EE 0). */
static VOID FindApids(PMIC_STATE *p)
{
    for (ULONG i = 0; i < NPERIPH; i++) p->Apid[i] = 0xFFFF;
    for (ULONG n = 0; n < ARB_MAX_APID; n++) {
        ULONG reg = Rd32(p->Core, ARB_APID_MAP(n));
        if (!reg) continue;
        ULONG ppid = (reg >> 8) & 0xFFF;
        ULONG owner = Rd32(p->Cnfg, ARB_OWNER(n)) & 7;
        for (ULONG i = 0; i < NPERIPH; i++) {
            if ((ppid & 0xFF) != PmicPeriphs[i] || (ppid >> 8) != PmicSid[i]) continue;
            HxLog("PMIC: APID %u -> SID%u %s (0x%02X00) dueño=EE%u irq=%u",
                  n, PmicSid[i], PmicNames[i], PmicPeriphs[i], owner, (reg >> 24) & 1);
            if (p->Apid[i] == 0xFFFF || owner == 0) p->Apid[i] = (USHORT)n;
        }
    }
}

static LONG PeriphIndex(ULONG Addr)
{
    UCHAR sid = (Addr & 0x10000) ? 0 : 2;
    for (ULONG i = 0; i < NPERIPH; i++)
        if (PmicPeriphs[i] == ((Addr >> 8) & 0xFF) && PmicSid[i] == sid) return (LONG)i;
    return -1;
}

/* Lee Len (1..4) bytes a partir de Addr (SID 2, o SID 0 con PM0()). Devuelve FALSE si falla. */
static BOOLEAN SpmiRead(PMIC_STATE *p, ULONG Addr, UCHAR *Buf, ULONG Len)
{
    LONG i = PeriphIndex(Addr);
    if (i < 0 || p->Apid[i] == 0xFFFF || Len == 0 || Len > 4) return FALSE;
    ULONG off = 0x80u * p->Apid[i];
    ULONG cmd = (OP_EXT_READL << 27) | ((ULONG)(Addr & 0xFF) << 4) | ((Len - 1) & 7);
    WRITE_REGISTER_ULONG((volatile ULONG *)(p->Obsrvr + off + OBS_CMD), cmd);
    ULONG st = 0;
    for (ULONG t = 0; t < 1000; t++) {
        st = Rd32(p->Obsrvr, off + OBS_STATUS);
        if (st & 1) break;
        KeStallExecutionProcessor(1);
    }
    if (!(st & 1) || (st & 0xE)) return FALSE;
    ULONG d = Rd32(p->Obsrvr, off + OBS_RDATA0);
    for (ULONG k = 0; k < Len; k++) Buf[k] = (UCHAR)(d >> (8 * k));
    return TRUE;
}


/* ---------- Diagnóstico de la microSD (21-dic, para probar con la UEFI -microsd-experimental) ----------
 * SdDiag = 1: al arrancar y cada 30 s apunta el estado de las alimentaciones de la tarjeta según el DT de
 * Android (vmmc = pm6125_l22 2,952 V, vqmmc = pm6125_l5): para cada candidato SID 0/1, periféricos 0x44 (L5) y
 * 0x55 (L22), tipo/subtipo (0x04-05), STATUS (0x08, bit7 = encendido), VSET (0x40-41, mV) y EN_CTL (0x46).
 * Solo lecturas por el canal observador; los busca en la tabla APID (dueño incluido).
 * SdDiagHc = 1: además lee PRESENT_STATE (0x24, bit16 = tarjeta dentro) y POWER/HOST (0x28) del SDHCI de SDC2
 * (0x04784000).  Apagado por defecto: si SDC2 no tiene reloj, leerlo podría colgar la tablet. */
static BOOLEAN SpmiReadSid(PMIC_STATE *p, UCHAR Sid, UCHAR Periph, UCHAR Reg, UCHAR *Buf, ULONG Len, ULONG *Owner)
{
    for (ULONG n = 0; n < ARB_MAX_APID; n++) {
        ULONG m = Rd32(p->Core, ARB_APID_MAP(n));
        if (!m || ((m >> 8) & 0xFFF) != (((ULONG)Sid << 8) | Periph)) continue;
        if (Owner) *Owner = Rd32(p->Cnfg, ARB_OWNER(n)) & 7;
        ULONG off = 0x80u * n, st = 0;
        WRITE_REGISTER_ULONG((volatile ULONG *)(p->Obsrvr + off + OBS_CMD), (OP_EXT_READL << 27) | ((ULONG)Reg << 4) | ((Len - 1) & 7));
        for (ULONG t = 0; t < 1000; t++) { st = Rd32(p->Obsrvr, off + OBS_STATUS); if (st & 1) break; KeStallExecutionProcessor(1); }
        if (!(st & 1) || (st & 0xE)) return FALSE;
        ULONG d = Rd32(p->Obsrvr, off + OBS_RDATA0);
        for (ULONG k = 0; k < Len; k++) Buf[k] = (UCHAR)(d >> (8 * k));
        return TRUE;
    }
    return FALSE;
}

typedef struct { UCHAR per; const char *nom; } LDO_DIAG;

static VOID LdoDiag(PMIC_STATE *p, const char *Tag, const LDO_DIAG *l, ULONG n)
{
    for (UCHAR sid = 0; sid <= 1; sid++)
        for (ULONG i = 0; i < n; i++) {
            UCHAR t[2] = { 0 }, st = 0, v[2] = { 0 }, en = 0; ULONG own = 9;
            if (!SpmiReadSid(p, sid, l[i].per, 0x04, t, 2, &own)) continue;
            (VOID)SpmiReadSid(p, sid, l[i].per, 0x08, &st, 1, NULL);
            (VOID)SpmiReadSid(p, sid, l[i].per, 0x40, v, 2, NULL);
            (VOID)SpmiReadSid(p, sid, l[i].per, 0x46, &en, 1, NULL);
            HxLog("%s: SID%u 0x%02X00 %s: tipo %02X/%02X dueño EE%u STATUS %02X (%s) VSET %u mV EN_CTL %02X",
                  Tag, sid, l[i].per, l[i].nom, t[0], t[1], own, st, (st & 0x80) ? "encendido" : "apagado", v[0] | (v[1] << 8), en);
        }
}

/* Diagnóstico del Bluetooth (21-dic): BtDiag = 1 apunta, al arrancar y cada 30 s, las alimentaciones del
 * WCN3990 según el DT de Android (bt_wcn3990): vdd-io = pm6125_l9 (1,7-1,9 V), vdd-xtal = L16 (1,7-1,9 V),
 * vdd-core = L17 (1,304 V), vdd-pa = L23 (3-3,3 V).  Son reguladores del RPM: solo se leen (canal observador). */
static VOID BtDiag(PMIC_STATE *p)
{
    static const LDO_DIAG l[] = { { 0x48, "L9 (bt vdd-io)" }, { 0x4F, "L16 (bt vdd-xtal)" },
                                  { 0x50, "L17 (bt vdd-core)" }, { 0x56, "L23 (bt vdd-pa)" } };
    LdoDiag(p, "BT", l, 4);
}

static VOID SdDiag(PMIC_STATE *p)
{
    static const LDO_DIAG l[] = { { 0x44, "L5 (vqmmc)" }, { 0x55, "L22 (vmmc)" } };
    LdoDiag(p, "SD", l, 2);
    if (ParamGet(L"SdDiagHc", 0)) {
        PHYSICAL_ADDRESS pa; pa.QuadPart = 0x04784000ULL;
        PUCHAR hc = (PUCHAR)MmMapIoSpaceEx(pa, 0x1000, PAGE_READWRITE | PAGE_NOCACHE);
        if (hc) {
            ULONG ps = READ_REGISTER_ULONG((volatile ULONG *)(hc + 0x24)), pw = READ_REGISTER_ULONG((volatile ULONG *)(hc + 0x28));
            HxLog("SD: SDC2 PRESENT_STATE %08X (tarjeta %s) HOST/POWER %08X", ps, (ps & 0x10000) ? "DENTRO" : "fuera", pw);
            MmUnmapIoSpace(hc, 0x1000);
        }
    }
}

/* Escribe un byte. Solo se permite 0x1140 (OTG). */
static BOOLEAN SpmiWriteOtg(PMIC_STATE *p, UCHAR Val)
{
    if (!p->DcdcRw) return FALSE;
    WRITE_REGISTER_ULONG((volatile ULONG *)(p->DcdcRw + RW_WDATA0), Val);
    WRITE_REGISTER_ULONG((volatile ULONG *)(p->DcdcRw + RW_CMD),
                         (OP_EXT_WRITEL << 27) | ((ULONG)(REG_OTG & 0xFF) << 4));
    ULONG st = 0;
    for (ULONG t = 0; t < 1000; t++) {
        st = Rd32(p->DcdcRw, RW_STATUS);
        if (st & 1) break;
        KeStallExecutionProcessor(1);
    }
    UCHAR rb = 0xEE;
    (VOID)SpmiRead(p, REG_OTG, &rb, 1);
    HxLog("PMIC: escribir OTG=%u -> estado %08X, lectura %02X", Val, st, rb);
    return (st & 1) && !(st & 0xE) && ((rb & 1) == (Val & 1));
}

/* Escribe un registro del Type-C (0x15xx).  Solo se usan 0x1544 (TYPE_C_MODE_CFG: 0x00 = DRP,
 * 0x02 = solo sink, como la UEFI) y 0x1572 (protección contra humedad del micro-USB). */
static BOOLEAN SpmiWriteTypec(PMIC_STATE *p, UCHAR Reg, UCHAR Val)
{
    if (!p->TypecRw || (Reg != 0x44 && Reg != 0x72)) return FALSE;
    WRITE_REGISTER_ULONG((volatile ULONG *)(p->TypecRw + RW_WDATA0), Val);
    WRITE_REGISTER_ULONG((volatile ULONG *)(p->TypecRw + RW_CMD), (OP_EXT_WRITEL << 27) | ((ULONG)Reg << 4));
    ULONG st = 0;
    for (ULONG t = 0; t < 1000; t++) { st = Rd32(p->TypecRw, RW_STATUS); if (st & 1) break; KeStallExecutionProcessor(1); }
    UCHAR rb = 0xEE;
    (VOID)SpmiRead(p, 0x1500 | Reg, &rb, 1);
    HxLog("PMIC: escribir 0x15%02X=%02X -> estado %08X, lectura %02X", Reg, Val, st, rb);
    return (st & 1) && !(st & 0xE) && rb == Val;
}
#define SpmiWriteTypecMode(p, v) SpmiWriteTypec((p), 0x44, (v))

/* Escribe un registro de la carga.  Lista blanca: 0x1061 (FCC), 0x1342 (ICL override),
 * 0x1343 (petición HVDCP/QC), 0x1362 (opciones HVDCP), 0x1366 (modo de ICL), 0x1370 (ICL). */
static BOOLEAN SpmiWriteCarga(PMIC_STATE *p, USHORT Addr, UCHAR Val)
{
    PUCHAR ch = NULL;
    switch (Addr) {
    case 0x1061: ch = p->ChgrRw; break;
    case 0x1342: case 0x1343: case 0x1362: case 0x1366: case 0x1370: ch = p->UsbinRw; break;
    default: return FALSE;
    }
    if (!ch) return FALSE;
    WRITE_REGISTER_ULONG((volatile ULONG *)(ch + RW_WDATA0), Val);
    WRITE_REGISTER_ULONG((volatile ULONG *)(ch + RW_CMD), (OP_EXT_WRITEL << 27) | ((ULONG)(Addr & 0xFF) << 4));
    ULONG st = 0;
    for (ULONG t = 0; t < 1000; t++) { st = Rd32(ch, RW_STATUS); if (st & 1) break; KeStallExecutionProcessor(1); }
    UCHAR rb = 0xEE;
    (VOID)SpmiRead(p, Addr, &rb, 1);
    HxLog("CARGA: escribir 0x%04X=%02X -> estado %08X, lectura %02X", Addr, Val, st, rb);
    return (st & 1) && !(st & 0xE);
}

static PUCHAR MapCanal(PMIC_STATE *p, USHORT Addr)
{
    LONG i = PeriphIndex(Addr);
    if (i < 0) return NULL;
    USHORT apid = p->Apid[i];
    if (apid == 0xFFFF || (Rd32(p->Cnfg, ARB_OWNER(apid)) & 7) != 0) return NULL;
    return MapPhys(SPMI_CHNLS_PHYS + 0x10000ULL * apid, PAGE_SIZE);
}

/* % por tensión en circuito abierto (aprox. celda de 4,4 V; 3,71 V ~ 5 % según el CW2017). */
static LONG OcvToPct(LONG mv)
{
    /* Aproximada para una celda de 4,4 V; el QG de Linux daba 21 % con OCV 3,747 V. */
    static const SHORT ocv[] = { 3400, 3600, 3700, 3750, 3800, 3850, 3900, 3950, 4000, 4100, 4200, 4300, 4350 };
    static const SHORT pct[] = {    0,    3,    8,   20,   33,   45,   55,   62,   69,   81,   91,   98,  100 };
    const ULONG n = sizeof(ocv) / sizeof(ocv[0]);
    if (mv <= ocv[0]) return 0;
    if (mv >= ocv[n - 1]) return 100;
    for (ULONG i = 1; i < n; i++)
        if (mv < ocv[i])
            return pct[i - 1] + (mv - ocv[i - 1]) * (pct[i] - pct[i - 1]) / (ocv[i] - ocv[i - 1]);
    return 100;
}

static const char *ChgState(UCHAR s)
{
    static const char *n[] = { "inhibida", "trickle", "precarga", "carga-rapida",
                                "taper", "terminada", "pausa", "desactivada" };
    return n[s & 7];
}

static const char *Apsd(UCHAR a)
{
    if (a & 0x40) return "QC3";
    if (a & 0x20) return "QC2";
    if (a & 0x10) return "flotante";
    if (a & 0x08) return "DCP(cargador)";
    if (a & 0x04) return "CDP";
    if (a & 0x02) return "OCP";
    if (a & 0x01) return "SDP(PC)";
    return "ninguno";
}

/* Lee tensión y corriente del QG. */
static BOOLEAN ReadVi(PMIC_STATE *p, LONG *Mv, LONG *Ma)
{
    UCHAR v[4] = { 0 };
    if (!SpmiRead(p, 0x48C0, v, 4)) return FALSE;
    ULONG vr = v[0] | ((ULONG)v[1] << 8);
    SHORT ir = (SHORT)(v[2] | ((USHORT)v[3] << 8));
    *Mv = (LONG)(((ULONGLONG)vr * 194637ULL) / 1000000ULL);
    *Ma = (LONG)(((LONGLONG)ir * 152588LL) / 1000000LL);
    return *Mv > 2500 && *Mv < 4600;
}

/* Índices en Watch[] */
#define W_CHG1   0   /* 0x1006 */
#define W_OTG    5   /* 0x1140 */
#define W_APSD   7   /* 0x1308 */
#define W_USBRT  8   /* 0x1310 */
#define W_SNK   10   /* 0x1506 */
#define W_SRC   11   /* 0x1508 */
#define W_SM    12   /* 0x1509 */
#define W_MISC  13   /* 0x150B */
#define W_MODE  16   /* 0x1544 */

static VOID LogDecoded(PMIC_STATE *p, const UCHAR *w, const char *Tag)
{
    UCHAR misc = w[W_MISC];
    HxLog("PMIC:%s %ld%%%s Vbat=%ld mV Ibat=%ld mA | red=%ld carga=%ld (%s) | CC=%s sm=%02X misc=%02X snk=%02X | USBIN=%s APSD=%s | OTG=%u modo=%02X",
          Tag, p->Pct, p->PctSrc ? "(CW2017)" : "(estimado)", p->Mv, p->Ma, p->Online, p->Charging, ChgState(w[W_CHG1]),
          (misc & 1) ? "conectado" : "libre", w[W_SM], misc, w[W_SNK],
          (w[W_USBRT] & 0x10) ? "si" : "no", Apsd(w[W_APSD]), w[W_OTG] & 1, w[W_MODE]);
}

enum { ST_OTG = 0, ST_CHARGER = 1, ST_IDLE = 2 };

/* ---------- Reloj: RTC del PM6125 (0x6000) ----------
 * RTC_RW: WDATA0..3 en 0x6040 (escritura), RDATA0..3 en 0x6048..0x604B (lectura) = segundos, little-endian;
 * RTC_EN_CTL 0x6046 bit7 (rtc-pm8xxx.c, pm8941_regs).  Hasta el 14-dic se leía 0x6040 y daba siempre 0.
 * En Android el RTC no se escribe: el sistema guarda un desfase.  Aquí igual: Parameters\RtcOffset
 * (segundos, con signo) = hora de Windows - RTC.  Se guarda cuando la hora de Windows parece buena
 * (año >= 2025: la pusiste a mano o se sincronizó) y se aplica al arrancar. */
NTSYSAPI NTSTATUS NTAPI ZwSetSystemTime(PLARGE_INTEGER NewTime, PLARGE_INTEGER OldTime);
#define UNIX_TO_NT(s)  ((LONGLONG)(s) * 10000000LL + 116444736000000000LL)
#define NT_TO_UNIX(t)  (((t) - 116444736000000000LL) / 10000000LL)
#define UNIX_2025      1735689600LL
#define NO_OFFSET      0x7FFFFFFF

static BOOLEAN RtcRead(PMIC_STATE *p, ULONG *Secs)
{
    UCHAR a[4], b[4];
    for (ULONG t = 0; t < 3; t++) {
        if (!SpmiRead(p, PM0(0x6048), a, 4) || !SpmiRead(p, PM0(0x6048), b, 4)) return FALSE;
        if (RtlCompareMemory(a, b, 4) == 4 || a[0] + 1 == b[0]) {
            *Secs = b[0] | ((ULONG)b[1] << 8) | ((ULONG)b[2] << 16) | ((ULONG)b[3] << 24);
            return TRUE;
        }
    }
    return FALSE;
}

static VOID RtcSync(PMIC_STATE *p, BOOLEAN Boot)
{
    ULONG rtc = 0;
    if (!RtcRead(p, &rtc)) { if (Boot) HxLog("RTC: no se puede leer"); return; }
    LARGE_INTEGER now; KeQuerySystemTime(&now);
    LONGLONG unixNow = NT_TO_UNIX(now.QuadPart);
    LONG off = (LONG)ParamGet(L"RtcOffset2", NO_OFFSET);
    if (Boot) {
        UCHAR en = 0; (VOID)SpmiRead(p, PM0(0x6046), &en, 1);
        if (ParamGet(L"RtcDiag", 1)) {
            /* Diagnóstico: el contador salía siempre 0.  Tipo/subtipo, datos y alarma, y otra lectura 2 s después. */
            UCHAR id[8] = { 0 }, rw[8] = { 0 }, al[8] = { 0 }, al2[8] = { 0 }, rw2[4] = { 0 };
            (VOID)SpmiRead(p, PM0(0x6004), id, 2);
            (VOID)SpmiRead(p, PM0(0x6040), rw, 4); (VOID)SpmiRead(p, PM0(0x6044), rw + 4, 4);
            (VOID)SpmiRead(p, PM0(0x6104), al, 2);
            (VOID)SpmiRead(p, PM0(0x6140), al2, 4); (VOID)SpmiRead(p, PM0(0x6144), al2 + 4, 4);
            HxSleepMs(2000);
            (VOID)SpmiRead(p, PM0(0x6048), rw2, 4);
            HxLog("RTC diag: RW tipo=%02X sub=%02X | 6040..47=%02X %02X %02X %02X %02X %02X %02X %02X | 2 s despues 6048..4B=%02X %02X %02X %02X",
                  id[0], id[1], rw[0], rw[1], rw[2], rw[3], rw[4], rw[5], rw[6], rw[7], rw2[0], rw2[1], rw2[2], rw2[3]);
            HxLog("RTC diag: ALARM tipo=%02X sub=%02X | 6140..47=%02X %02X %02X %02X %02X %02X %02X %02X",
                  al[0], al[1], al2[0], al2[1], al2[2], al2[3], al2[4], al2[5], al2[6], al2[7]);
        }
        HxLog("RTC: PM6125 RTC=%u s (EN_CTL=%02X), hora de Windows (unix)=%I64d, desfase guardado=%ld",
              rtc, en, unixNow, off == NO_OFFSET ? 0 : off);
        if (off != NO_OFFSET && ParamGet(L"RtcSync", 1)) {
            LONGLONG want = (LONGLONG)rtc + off;
            if (want > unixNow + 60 || want < unixNow - 60) {
                LARGE_INTEGER t; t.QuadPart = UNIX_TO_NT(want);
                NTSTATUS s = ZwSetSystemTime(&t, NULL);
                HxLog("RTC: hora de Windows puesta a unix %I64d (%08X)", want, (ULONG)s);
            }
        }
        return;
    }
    /* Periódico: si la hora de Windows es buena y el desfase cambió (hora puesta a mano), guardarlo. */
    if (unixNow >= UNIX_2025) {
        LONGLONG d = unixNow - (LONGLONG)rtc;
        if (off == NO_OFFSET || d > (LONGLONG)off + 30 || d < (LONGLONG)off - 30) {
            ParamSet(L"RtcOffset2", (ULONG)(LONG)d, FALSE);
            HxLog("RTC: nuevo desfase guardado: %I64d s", d);
        }
    }
}

/* ---------- Botones (PM6125) ---------- */
static UCHAR ReadButtons(PMIC_STATE *p, BOOLEAN *Ok)
{
    UCHAR pon = 0, g5 = 0, b = 0;
    BOOLEAN a = SpmiRead(p, PM0(0x0810), &pon, 1);   /* PON INT_RT_STS: bit0 encendido, bit1 RESIN (Vol-) */
    BOOLEAN c = SpmiRead(p, PM0(0xC408), &g5, 1);    /* GPIO5 STATUS1: bit0 nivel (activo bajo = Vol+) */
    if (a) { if (pon & 2) b |= 2; if (pon & 1) b |= 4; }
    if (c && !(g5 & 1)) b |= 1;
    *Ok = a;
    return b;
}

/* ---------- USB: bit "conectado" de los puertos del xHCI ---------- */

/* Devuelve FALSE si el USB está apagado o no está en modo host (no se lee nada del USB). */
static BOOLEAN XhciPorts(PDEVICE_CONTEXT c, ULONG *Mask, ULONG *Ports, ULONG *Sc0)
{
    PMIC_STATE *p = &c->Pmic;
    if (!p->Xhci || !c->Gcc) return FALSE;
    ULONG gdsc = READ_REGISTER_ULONG((volatile ULONG *)(c->Gcc + GCC_USB30_GDSCR));
    ULONG mclk = READ_REGISTER_ULONG((volatile ULONG *)(c->Gcc + GCC_USB30_MASTER));
    if (!(gdsc & 0x80000000u) || (gdsc & 1) || (mclk & 0x80000000u)) return FALSE;
    ULONG gctl = Rd32(p->Xhci, DWC3_GCTL);
    if (((gctl >> 12) & 3) != 1) return FALSE;
    ULONG caplen = Rd32(p->Xhci, 0) & 0xFF;
    ULONG n = Rd32(p->Xhci, 4) >> 24;
    if (caplen < 0x10 || caplen > 0x80 || n == 0 || n > 4) return FALSE;
    ULONG m = 0;
    for (ULONG i = 0; i < n; i++) {
        ULONG sc = Rd32(p->Xhci, caplen + 0x400 + 0x10 * i);
        if (i == 0 && Sc0) *Sc0 = sc;
        if (sc & 1) m |= 1u << i;
    }
    *Mask = m; *Ports = n;
    return TRUE;
}

/* ---------- medidor de batería CW2017 (I2C 0x63) ---------- */
#define CW_ADDR        0x63
#define CW_REG_VERSION 0x00
#define CW_REG_VCELL   0x02   /* 2 bytes, big-endian, x 5/16 = mV */
#define CW_REG_SOC     0x04   /* % entero; 0x05 = decimales /256 */
#define CW_REG_TEMP    0x06   /* x 10 / 2 - 400 = décimas de °C */
#define CW_REG_MODE    0x08   /* 0x00 = funcionando */

static VOID CwGuard(ULONG Bus, ULONG Step) { ParamSet(L"CwGuard", 10 * Bus + Step, FALSE); }

/* Lee % / mV / temperatura / modo. */
static BOOLEAN CwSample(PDEVICE_CONTEXT c, LONG *Pct, LONG *Mv, LONG *TempDc, UCHAR *Mode)
{
    UCHAR b[7] = { 0 };
    if (!NT_SUCCESS(BbRead(c, 2, CW_ADDR, CW_REG_VCELL, b, 7))) return FALSE;   /* 0x02..0x08 */
    *Mv = (LONG)((((ULONG)b[0] << 8) | b[1]) * 5 / 16);
    *Pct = b[2] + (b[3] >= 128 ? 1 : 0);
    if (*Pct > 100) *Pct = 100;
    *TempDc = (LONG)b[4] * 10 / 2 - 400;
    *Mode = b[6];
    return b[2] <= 100 && *Mv > 2500 && *Mv < 4600;
}

static VOID CwSetup(PDEVICE_CONTEXT c)
{
    PMIC_STATE *p = &c->Pmic;
    ULONG want = ParamGet(L"CwBus", 0);
    ULONG g = ParamGet(L"CwGuard", 0);
    if (g) {
        HxLog("CW: el arranque anterior se cortó con el I2C por software (paso %u); CW desactivado (CwBus=9)", g);
        ParamSet(L"CwBus", 9, FALSE);
        ParamSet(L"CwGuard", 0, TRUE);
        return;
    }
    if (want == 9) { HxLog("CW: desactivado (CwBus=9)"); return; }

    /* El CW2017 está en el SE2 (dmesg de TWRP: se sondea justo tras i2c_geni 4a88000). */
    RtlZeroMemory(&p->Cw, sizeof(p->Cw));
    p->Cw.Bus = 2;
    p->Cw.Addr = CW_ADDR;
    CwGuard(2, 1);
    NTSTATUS s = BbInit(c, 2);
    UCHAR ver = 0;
    if (NT_SUCCESS(s)) { CwGuard(2, 2); s = BbRead(c, 2, CW_ADDR, CW_REG_VERSION, &ver, 1); }
    ParamSet(L"CwGuard", 0, TRUE);
    if (!NT_SUCCESS(s)) { HxLog("CW: I2C por software: no contesta en 0x%02X (%08X)", CW_ADDR, s); return; }
    LONG pct = 0, mv = 0, t = 0; UCHAR mode = 0xFF;
    BOOLEAN ok = CwSample(c, &pct, &mv, &t, &mode);
    HxLog("CW: CW2017 versión=%02X -> %ld%% %ld mV %ld.%ld C modo=%02X %s",
          ver, pct, mv, t / 10, (t < 0 ? -t : t) % 10, mode, ok ? "" : "(datos no válidos)");
    if (ok && mode == 0x00) p->Cw.Ok = TRUE;
    else if (ok) HxLog("CW: el CW2017 no está en modo normal (modo=%02X); se usa el contador de carga", mode);
}


/* ---------- Estado del USB-C para T500UsbC (cliente de UcmCx) ----------
 * Objeto de callback \Callback\T500TypeC: aquí se publica el estado; T500UsbC lo recibe y se lo
 * pasa a Windows.  T500UsbC puede pedir que se reenvíe (al arrancar después de este driver). */
static PCALLBACK_OBJECT g_TcObj;
static PVOID g_TcReg;
static volatile LONG g_TcPedido;

static VOID TcCallback(PVOID Ctx, PVOID A1, PVOID A2)
{
    UNREFERENCED_PARAMETER(Ctx); UNREFERENCED_PARAMETER(A2);
    if (A1 == T500_TYPEC_PEDIR) InterlockedExchange(&g_TcPedido, 1);
}

static VOID TcOpen(VOID)
{
    UNICODE_STRING n = RTL_CONSTANT_STRING(T500_TYPEC_CALLBACK);
    OBJECT_ATTRIBUTES oa;
    InitializeObjectAttributes(&oa, &n, OBJ_CASE_INSENSITIVE | OBJ_PERMANENT | OBJ_KERNEL_HANDLE, NULL, NULL);
    NTSTATUS s = ExCreateCallback(&g_TcObj, &oa, TRUE, TRUE);
    if (NT_SUCCESS(s)) g_TcReg = ExRegisterCallback(g_TcObj, TcCallback, NULL);
    g_TcPedido = 1;
    HxLog("TYPEC: canal para T500UsbC %s (%08X)", g_TcReg ? "listo" : "NO creado", s);
}

static VOID TcClose(VOID)
{
    if (g_TcReg) { ExUnregisterCallback(g_TcReg); g_TcReg = NULL; }
    if (g_TcObj) { ObDereferenceObject(g_TcObj); g_TcObj = NULL; }
}

/* Traduce los registros del Type-C del PMI632 (smb5-reg.h) y publica si cambió. */

/* Diagnóstico de la carga (para la carga rápida): configuración de corriente, tensión, JEITA y
 * temperaturas del PMI632 (smb5-reg.h).  Solo lectura. */
static VOID CargaDiag(PMIC_STATE *p, const char *Cuando)
{
    static const USHORT r[] = {
        0x1061, 0x1070,                 /* FCC (corriente de carga, 50 mA/paso), FV (tensión de flotación) */
        0x1090, 0x1094, 0x1095,         /* JEITA: activado, umbrales */
        0x1206,                         /* BATIF: rango de temperatura de la batería */
        0x1342, 0x1360, 0x1362,         /* USBIN: ICL override, tensiones permitidas, opciones HVDCP */
        0x1366, 0x1370,                 /* USBIN: opciones de ICL, límite de corriente de entrada (50 mA/paso) */
        0x1107, 0x110A,                 /* DCDC: ICL efectivo (50 mA/paso), estado del AICL */
        0x1309,                         /* QC: tensión negociada (bit0 5 V, bit1 9 V, bit2 12 V) */
    };
    UCHAR v[sizeof(r) / sizeof(r[0])];
    for (ULONG i = 0; i < sizeof(r) / sizeof(r[0]); i++)
        if (!SpmiRead(p, r[i], &v[i], 1)) v[i] = 0xEE;
    HxLog("CARGA %s: FCC=%02X(%u mA) FV=%02X JEITA=%02X umbr=%02X/%02X BATTEMP=%02X | ICLOVR=%02X ALLOW=%02X OPT1=%02X ICLOPT=%02X ICL=%02X(%u mA) | efectivo=%02X(%u mA) AICL=%02X QC=%02X",
          Cuando, v[0], v[0] * 50u, v[1], v[2], v[3], v[4], v[5], v[6], v[7], v[8], v[9], v[10], v[10] * 50u,
          v[11], v[11] * 50u, v[12], v[13]);
}

/* ---------- Carga rápida ----------
 * Con un cargador USB-C que anuncia 3 A (o 1,5 A) por el Rp se sube el límite de entrada (ICL) a eso;
 * con un cargador Quick Charge 2.0/3.0 (APSD QC2/QC3, tras la autenticación HVDCP) se pide 9 V y el
 * ICL baja a IclQcMa (15 W).  La corriente de carga de la batería (FCC) sube a FccMa mientras haya
 * cargador.  El AICL del PMIC baja la corriente solo si el cargador no aguanta, y JEITA y la regulación
 * térmica del chip siguen activas.  Al desconectar se restauran los valores que había.
 * Parámetros: CargaRapida (1), FccMa (2500), IclMaxMa (3000), QuickCharge (1), IclQcMa (1650). */
static ULONG g_CrOn, g_CrFcc, g_CrIcl, g_CrQc, g_CrIclQc;
static ULONG g_SinCargaAviso;   /* 1 = cargador puesto y sin cargar tras 3 reconexiones (2 = con aviso de humedad) */

static VOID CargaInit(PMIC_STATE *p)
{
    g_CrOn = ParamGet(L"CargaRapida", 1);
    g_CrFcc = ParamGet(L"FccMa", 2500);   if (g_CrFcc < 500) g_CrFcc = 500;   if (g_CrFcc > 3000) g_CrFcc = 3000;
    g_CrIcl = ParamGet(L"IclMaxMa", 3000); if (g_CrIcl < 500) g_CrIcl = 500;  if (g_CrIcl > 3000) g_CrIcl = 3000;
    g_CrQc = ParamGet(L"QuickCharge", 1);
    g_CrIclQc = ParamGet(L"IclQcMa", 1650); if (g_CrIclQc > 2000) g_CrIclQc = 2000;
    if (!g_CrOn) { HxLog("CARGA: carga rápida desactivada (CargaRapida=0)"); return; }
    p->ChgrRw = MapCanal(p, 0x1061);
    p->UsbinRw = MapCanal(p, 0x1370);
    HxLog("CARGA: carga rápida FCC=%u mA ICL=%u mA QC=%u (ICL a 9 V %u mA); canales %p %p",
          g_CrFcc, g_CrIcl, g_CrQc, g_CrIclQc, p->ChgrRw, p->UsbinRw);
    if (!p->ChgrRw || !p->UsbinRw) { g_CrOn = 0; HxLog("CARGA: sin canales de escritura; no se cambia nada"); return; }
    UCHAR o = 0;
    if (g_CrQc && SpmiRead(p, 0x1362, &o, 1) && !(o & 0x40))
        (VOID)SpmiWriteCarga(p, 0x1362, (UCHAR)(o | 0x40 | 0x04));   /* HVDCP_AUTH_ALG_EN + HVDCP_EN */
}

static VOID CargaAjustar(PMIC_STATE *p, const T500_TYPEC *t)
{
    static BOOLEAN activo; static UCHAR fcc0, icl0, opt0; static ULONG modo, iclPuesto;
    if (!g_CrOn) return;
    if (t->Rol != T500_TC_CARGADOR) {
        if (activo) {
            (VOID)SpmiWriteCarga(p, 0x1342, 0x00);
            (VOID)SpmiWriteCarga(p, 0x1370, icl0);
            (VOID)SpmiWriteCarga(p, 0x1366, opt0);
            (VOID)SpmiWriteCarga(p, 0x1061, fcc0);
            HxLog("CARGA: cargador quitado; restaurados FCC=%02X ICL=%02X opciones=%02X", fcc0, icl0, opt0);
        }
        activo = FALSE; modo = 0; iclPuesto = 0;
        return;
    }
    ULONG quiero = 0, icl = 0;
    if (g_CrQc && (t->Apsd & 0x60)) { quiero = 2; icl = g_CrIclQc; }
    else if (t->Corriente == T500_TC_I_3000) { quiero = 1; icl = g_CrIcl; }
    else if (t->Corriente == T500_TC_I_1500) { quiero = 1; icl = g_CrIcl < 1500 ? g_CrIcl : 1500; }
    if (!quiero || (quiero == modo && icl == iclPuesto)) return;
    if (!activo) {
        if (!SpmiRead(p, 0x1061, &fcc0, 1) || !SpmiRead(p, 0x1370, &icl0, 1) || !SpmiRead(p, 0x1366, &opt0, 1)) return;
        activo = TRUE;
        (VOID)SpmiWriteCarga(p, 0x1061, (UCHAR)(g_CrFcc / 50));
    }
    if (quiero == 2 && modo != 2) {
        HxLog("CARGA: cargador Quick Charge (APSD %02X): se piden 9 V", t->Apsd);
        (VOID)SpmiWriteCarga(p, 0x1343, 0x10);          /* FORCE_9V */
    }
    (VOID)SpmiWriteCarga(p, 0x1370, (UCHAR)(icl / 50));
    (VOID)SpmiWriteCarga(p, 0x1366, (UCHAR)((opt0 & ~0x03) | 0x01));   /* modo HC */
    (VOID)SpmiWriteCarga(p, 0x1342, 0x01);                             /* ICL override */
    HxLog("CARGA: %s, límite de entrada %u mA, carga de la batería %u mA",
          quiero == 2 ? "Quick Charge a 9 V" : "USB-C a 5 V", icl, g_CrFcc);
    modo = quiero; iclPuesto = icl;
}

static VOID TcPublish(PMIC_STATE *p, const UCHAR *w, T500_TYPEC *last)
{
    if (!g_TcObj) return;
    T500_TYPEC t = { 0 };
    UCHAR snk = w[W_SNK], src = w[W_SRC], misc = w[W_MISC];
    t.Version = T500_TYPEC_VERSION;
    if (misc & 0x01) {                                  /* CC conectado */
        if (!(misc & 0x40)) t.Rol = T500_TC_CARGADOR;   /* SNK_SRC_MODE=0: la tablet es sumidero */
        else if (src & 0x01) t.Rol = T500_TC_AUDIO;     /* AUDIO_ACCESS_RA_RA */
        else if (src & 0x10) t.Rol = T500_TC_DEPURACION;
        else if ((src & 0x04) || (src & 0x08)) t.Rol = T500_TC_PERIFERICO;   /* Rd (+Ra) */
        else if (src & 0x02) t.Rol = T500_TC_CABLE;     /* solo Ra */
        else t.Rol = T500_TC_PERIFERICO;
    }
    if (t.Rol == T500_TC_CARGADOR)
        t.Corriente = (snk & 0x02) ? T500_TC_I_3000 : (snk & 0x04) ? T500_TC_I_1500 : T500_TC_I_DEFECTO;
    /* 20-dic: mientras se reintenta (o por cortes de un momento, p. ej. el paso a 9 V del Quick Charge) no se
     * le dice a Windows que no carga; solo cuando se ha rendido (g_SinCargaAviso) o, sin el reintento, tras 10 s. */
    {
        static ULONGLONG ultimaCarga;
        ULONGLONG ya = KeQueryInterruptTime();
        if (p->Charging) ultimaCarga = ya;
        BOOLEAN reciente = ultimaCarga && ya - ultimaCarga < 10ULL * 10000000;
        t.Cargando = (p->Charging || (p->TypecRw ? !g_SinCargaAviso : reciente)) ? 1 : 0;
    }
    t.Lleno = (t.Rol == T500_TC_CARGADOR && (w[W_CHG1] & 7) == 5) ? 1 : 0;
    t.Registros = snk | ((ULONG)src << 8) | ((ULONG)misc << 16);
    t.Apsd = w[W_APSD];
    /* Lento: puerto de ordenador (SDP, 500 mA) o sin tipo detectado, y el cable anuncia solo la
     * corriente por defecto.  Un cargador de pared con cable USB-A (DCP) no cuenta como lento. */
    /* Se esperan 3 s desde la conexión: la detección BC1.2 (APSD) tarda en dar el tipo de cargador. */
    static ULONGLONG desde;
    ULONGLONG ahora = KeQueryInterruptTime();
    if (t.Rol != T500_TC_CARGADOR) desde = 0;
    else if (!desde) desde = ahora;
    t.Lento = (t.Rol == T500_TC_CARGADOR && ahora - desde > 3ULL * 10000000 &&
               t.Corriente == T500_TC_I_DEFECTO && (t.Apsd & 0x7E) == 0) ? 1 : 0;
    CargaAjustar(p, &t);
    {   /* con cargador: diagnóstico a los 5 s y luego cada minuto */
        static ULONGLONG diag;
        if (t.Rol != T500_TC_CARGADOR) diag = 0;
        else if (!diag) diag = ahora + 5ULL * 10000000;
        else if (ahora >= diag) { CargaDiag(p, "con cargador"); diag = ahora + 60ULL * 10000000; }
    }
    BOOLEAN pedir = InterlockedExchange(&g_TcPedido, 0) != 0;
    if (!pedir && t.Rol == last->Rol && t.Corriente == last->Corriente &&
        t.Cargando == last->Cargando && t.Lleno == last->Lleno && t.Lento == last->Lento) return;
    if (t.Rol != last->Rol || t.Corriente != last->Corriente)
        HxLog("TYPEC: rol=%u corriente=%u cargando=%u lleno=%u lento=%u apsd=%02X (regs %06X)%s", t.Rol, t.Corriente,
              t.Cargando, t.Lleno, t.Lento, t.Apsd, t.Registros, pedir ? " [pedido]" : "");
    if (t.Rol != last->Rol && t.Rol == T500_TC_CARGADOR) CargaDiag(p, "al conectar");
    *last = t;
    ExNotifyCallback(g_TcObj, T500_TYPEC_ESTADO, &t);
}

static VOID PmicThread(PVOID Context)
{
    PDEVICE_CONTEXT c = (PDEVICE_CONTEXT)Context;
    PMIC_STATE *p = &c->Pmic;
    LARGE_INTEGER due;

    /* Que el táctil arranque primero. */
    due.QuadPart = -(LONGLONG)10 * 1000 * 10000;
    if (KeWaitForSingleObject(&p->Stop, Executive, KernelMode, FALSE, &due) == STATUS_SUCCESS)
        goto out;

    if (ParamGet(L"PmicGuard", 0)) {
        HxLog("PMIC: el arranque anterior se cortó leyendo el SPMI; PMIC desactivado (PmicDiag=0)");
        ParamSet(L"PmicDiag", 0, FALSE);
        ParamSet(L"PmicGuard", 0, TRUE);
        goto out;
    }

    p->Core = MapPhys(SPMI_CORE_PHYS, SPMI_CORE_LEN);
    p->Cnfg = MapPhys(SPMI_CNFG_PHYS, SPMI_CNFG_LEN);
    p->Obsrvr = MapPhys(SPMI_OBS_PHYS, SPMI_OBS_LEN);
    if (!p->Core || !p->Cnfg || !p->Obsrvr) { HxLog("PMIC: no se pudo mapear el SPMI"); goto out; }

    ParamSet(L"PmicGuard", 1, FALSE);
    ULONG ver = Rd32(p->Core, ARB_VERSION);
    HxLog("PMIC: versión del árbitro %08X", ver);
    if (ver < 0x50000000 || ver >= 0x60000000) {
        HxLog("PMIC: no es un árbitro v5; se para");
        ParamSet(L"PmicGuard", 0, TRUE);
        goto out;
    }
    FindApids(p);
    UCHAR id[4] = { 0 };
    BOOLEAN ok = SpmiRead(p, 0x1004, id, 2);
    ParamSet(L"PmicGuard", 0, TRUE);
    HxLog("PMIC: primera lectura %s: CHGR tipo=%02X subtipo=%02X", ok ? "OK" : "FALLIDA", id[0], id[1]);
    if (!ok || id[0] != 0x02) goto out;

    {   /* Por qué se encendió la tablet (para la carga con la tablet apagada): registros de razón del PON
         * del PM6125.  Según la versión del PON están en 0x08 (gen1: PON_REASON1, WARM, POFF, ...) o en 0xC0
         * (gen2: PON_REASON1 0xC0, ...).  Se vuelcan los dos bloques y se publican en Parameters\PonRazon. */
        UCHAR a[4] = { 0 }, b[4] = { 0 }, c4[4] = { 0 }, d4[4] = { 0 }, rev[4] = { 0 };
        BOOLEAN r0 = SpmiRead(p, PM0(0x0800), rev, 4);
        BOOLEAN r1 = SpmiRead(p, PM0(0x0808), a, 4);
        BOOLEAN r2 = SpmiRead(p, PM0(0x080C), b, 4);
        BOOLEAN r3 = SpmiRead(p, PM0(0x08C0), c4, 4);
        BOOLEAN r4 = SpmiRead(p, PM0(0x08C4), d4, 4);
        HxLog("PON: rev %02X %02X %02X %02X (%d) | 0x08: %02X %02X %02X %02X %02X %02X %02X %02X (%d%d) | 0xC0: %02X %02X %02X %02X %02X %02X %02X %02X (%d%d)",
              rev[0], rev[1], rev[2], rev[3], r0, a[0], a[1], a[2], a[3], b[0], b[1], b[2], b[3], r1, r2,
              c4[0], c4[1], c4[2], c4[3], d4[0], d4[1], d4[2], d4[3], r3, r4);
        ParamSet(L"PonRazon08", (ULONG)a[0] | ((ULONG)a[1] << 8) | ((ULONG)a[2] << 16) | ((ULONG)a[3] << 24), FALSE);
        ParamSet(L"PonRazonC0", (ULONG)c4[0] | ((ULONG)c4[1] << 8) | ((ULONG)c4[2] << 16) | ((ULONG)c4[3] << 24), FALSE);
        ParamSet(L"PonRev", (ULONG)rev[0] | ((ULONG)rev[1] << 8) | ((ULONG)rev[2] << 16) | ((ULONG)rev[3] << 24), FALSE);
    }

    BOOLEAN autoOtg = ParamGet(L"PmicAuto", 1) != 0;
    if (autoOtg) {
        /* Canal de escritura del DCDC: solo el APID cuyo dueño es el EE 0. */
        LONG i = PeriphIndex(REG_OTG);
        USHORT apid = p->Apid[i];
        if (apid != 0xFFFF && (Rd32(p->Cnfg, ARB_OWNER(apid)) & 7) == 0)
            p->DcdcRw = MapPhys(SPMI_CHNLS_PHYS + 0x10000ULL * apid, PAGE_SIZE);
        if (!p->DcdcRw) { HxLog("PMIC: sin canal de escritura del DCDC; solo lectura"); autoOtg = FALSE; }
    }
    ULONG usbMode = autoOtg ? ParamGet(L"UsbMode", 1) : 0;
    if (usbMode == 1) {
        USHORT apid = p->Apid[PeriphIndex(0x1544)];
        if (apid != 0xFFFF && (Rd32(p->Cnfg, ARB_OWNER(apid)) & 7) == 0)
            p->TypecRw = MapPhys(SPMI_CHNLS_PHYS + 0x10000ULL * apid, PAGE_SIZE);
        /* La UEFI deja activa la protección contra humedad (0x1572 bit4): en la prueba marcaba
         * "agua" (0x150B bit7) y al dar 5 V el Type-C se desconectaba.  Android la desactiva. */
        UCHAR wp = 0;
        if (p->TypecRw && SpmiRead(p, 0x1572, &wp, 1) && (wp & 0x10))
            (VOID)SpmiWriteTypec(p, 0x72, (UCHAR)(wp & ~0x10));
        if (!p->TypecRw || !SpmiWriteTypecMode(p, 0x00)) {
            HxLog("PMIC: no se pudo poner el Type-C en DRP; se sigue como la UEFI");
            usbMode = 0;
        } else {
            HxLog("PMIC: Type-C en DRP: 5 V solo con un periférico conectado");
            HxSleepMs(1500);   /* que termine la detección por CC */
        }
    }
    HxLog("PMIC: cambio automático del OTG %s", autoOtg ? "ACTIVO" : "desactivado (PmicAuto=0)");

    p->TempDc = -9999;
    BOOLEAN rescanOn = ParamGet(L"PmicRescan", 1) != 0;
    if (rescanOn) {
        UNICODE_STRING en = RTL_CONSTANT_STRING(L"\\BaseNamedObjects\\T500UsbRescan");
        p->RescanEvent = IoCreateSynchronizationEvent(&en, &p->RescanHandle);
        if (p->RescanEvent) KeClearEvent(p->RescanEvent);
        HxLog("PMIC: evento Global\\T500UsbRescan %s", p->RescanEvent ? "creado" : "NO creado");
    }

    BOOLEAN tcOn = ParamGet(L"TypeC", 1) != 0;
    T500_TYPEC tcLast = { 0 };
    tcLast.Rol = 0xFFFFFFFF;
    if (tcOn) TcOpen();
    CargaInit(p);

    CwSetup(c);

    RtcSync(p, TRUE);
    if (ParamGet(L"SdDiag", 0)) SdDiag(p);
    if (ParamGet(L"BtDiag", 0)) BtDiag(p);
    UCHAR btnPrev = 0;
    BOOLEAN btnOn = ParamGet(L"Buttons", 1) != 0;
    if (btnOn) {
        UCHAR g[4] = { 0 }, po[2] = { 0 };
        (VOID)SpmiRead(p, PM0(0xC440), g, 4);   /* GPIO5: MODE_CTL, DIG_VIN, DIG_PULL, DIG_IN */
        (VOID)SpmiRead(p, PM0(0x0810), po, 1);
        BOOLEAN bok = FALSE;
        btnPrev = ReadButtons(p, &bok);
        HxLog("BTN: GPIO5 MODE=%02X VIN=%02X PULL=%02X | PON RT=%02X | pulsados=%X (lectura %s)",
              g[0], g[1], g[2], po[0], btnPrev, bok ? "OK" : "FALLIDA");
        if (!bok || !NT_SUCCESS(BtnHidCreate(c))) btnOn = FALSE;
        if (btnPrev & 1) HxLog("BTN: Volumen+ sale pulsado sin tocarlo: GPIO5 no configurado; se ignora");
    }
    UCHAR btnMask = (btnPrev & 1) ? 6 : 7;   /* si Vol+ da siempre pulsado, no se usa */
    btnPrev &= btnMask;

    ULONG usbMask = 0xFFFFFFFF;
    if (ParamGet(L"PmicXhci", 1)) {
        if (ParamGet(L"XhciGuard", 0)) {
            HxLog("USB: el arranque anterior se cortó leyendo el xHCI; desactivado (PmicXhci=0)");
            ParamSet(L"PmicXhci", 0, FALSE);
            ParamSet(L"XhciGuard", 0, TRUE);
        } else {
            p->Xhci = MapPhys(XHCI_PHYS, XHCI_LEN);
            ULONG m = 0, n = 0, sc0 = 0;
            ParamSet(L"XhciGuard", 1, FALSE);
            BOOLEAN xok = XhciPorts(c, &m, &n, &sc0);
            ParamSet(L"XhciGuard", 0, TRUE);
            HxLog("USB: GDSCR=%08X MASTER=%08X -> %s; puertos=%u conectados=%X PORTSC0=%08X",
                  c->Gcc ? READ_REGISTER_ULONG((volatile ULONG *)(c->Gcc + GCC_USB30_GDSCR)) : 0,
                  c->Gcc ? READ_REGISTER_ULONG((volatile ULONG *)(c->Gcc + GCC_USB30_MASTER)) : 0,
                  xok ? "host activo" : "apagado o no es host", n, m, sc0);
            if (xok) usbMask = m;
        }
    }

    ULONG ms = ParamGet(L"PmicMs", 100);   /* 100 ms: lo bastante rápido para los botones */
    if (ms < 100) ms = 100;
    UCHAR prev[NWATCH], cur[NWATCH];
    RtlFillMemory(prev, sizeof(prev), 0xEE);
    ULONG ticks = 0, errs = 0;
    ULONG flaps = 0;
    ULONG state = ST_OTG, vbusErrN = 0, absentN = 0, sinceSwitch = 0, backoff = 0, notifyEvery = 0;
    /* % por contador de carga (coulombs): se ancla con la tensión al arrancar y luego se
     * integra la corriente del QG. Capacidad en mA·ms. */
    const LONGLONG fullMams = 7040LL * 3600LL * 1000LL;
    LONGLONG capMams = -1;
    LONG anchorSum = 0, anchorN = 0;
    ULONGLONG lastT = 0;
    ULONG rescanA = 0, rescanB = 0, cwTick = 0, cwErr = 0;
    LONG cwPct = -1;
    {
        UCHAR otg = 0xEE;
        if (SpmiRead(p, REG_OTG, &otg, 1) && otg != 0xEE && !(otg & 1)) {
            state = ST_CHARGER; sinceSwitch = 4000 / ms + 2;   /* ya estaba cargando */
            HxLog("PMIC: el OTG ya estaba apagado al arrancar");
        }
    }

    ULONG rtcTick = 0;
    for (;;) {
        BOOLEAN changed = FALSE;
        if (btnOn) {
            BOOLEAN bok = FALSE;
            UCHAR b = ReadButtons(p, &bok) & btnMask;
            if (bok && b != btnPrev) {
                HxLog("BTN: %s%s%s", (b & 1) ? "Vol+ " : "", (b & 2) ? "Vol- " : "", (b & 4) ? "Encendido" : (b ? "" : "soltados"));
                BtnHidSubmit(c, b, btnPrev);
                btnPrev = b;
            }
        }
        if ((++rtcTick % (60000 / ms + 1)) == 0) RtcSync(p, FALSE);
        for (ULONG k = 0; k < NWATCH; k++) {
            if (!SpmiRead(p, Watch[k], &cur[k], 1)) { cur[k] = 0xEE; errs++; }
            if (cur[k] != prev[k]) changed = TRUE;
        }
        BOOLEAN rdOk = cur[W_MISC] != 0xEE && cur[W_USBRT] != 0xEE && cur[W_OTG] != 0xEE;
        sinceSwitch++;
        if (backoff) backoff--;

        /* --- modo DRP: la tensión sigue a lo que diga el CC --- */
        if (usbMode == 1 && rdOk) {
            BOOLEAN att = (cur[W_MISC] & 0x01) != 0;
            BOOLEAN src = (cur[W_MISC] & 0x40) != 0;          /* SNK_SRC_MODE: la tablet da corriente */
            ULONG want = !att ? ST_IDLE : (src ? ST_OTG : ST_CHARGER);
            if (want == state) { absentN = 0; }
            else if (state == ST_OTG && want == ST_IDLE && sinceSwitch < 3000 / ms) {
                /* El periférico se desconecta justo al dar 5 V: si pasa 2 veces, volver al modo de la UEFI
                 * (5 V siempre) para no quedarse sin teclado. */
                if (++flaps >= 2) {
                    HxLog("PMIC: el periférico se desconecta al dar 5 V; se vuelve al modo de la UEFI (UsbMode=0)");
                    (VOID)SpmiWriteTypecMode(p, 0x02);
                    if (!(cur[W_OTG] & 1)) (VOID)SpmiWriteOtg(p, 1);
                    usbMode = 0; state = ST_OTG; sinceSwitch = 0; absentN = 0;
                    ParamSet(L"UsbModeFallo", 1, FALSE);
                } else {
                    HxLog("PMIC: el periférico se desconectó al dar 5 V (%u); se apagan y se reintenta", flaps);
                    (VOID)SpmiWriteOtg(p, 0); state = ST_IDLE; sinceSwitch = 0; absentN = 0;
                }
            }
            else if (++absentN >= ((want == ST_IDLE) ? 3u : 2u)) {   /* antirrebote */
                absentN = 0;
                BOOLEAN otg = (want == ST_OTG);
                HxLog("PMIC: USB-C %s -> %s", state == ST_OTG ? "periférico" : state == ST_CHARGER ? "cargador" : "nada",
                      want == ST_OTG ? "periférico (5 V encendidos)" : want == ST_CHARGER ? "cargador (carga)" : "nada (sin tensión)");
                if (((cur[W_OTG] & 1) != 0) != otg) (VOID)SpmiWriteOtg(p, otg ? 1 : 0);
                state = want; sinceSwitch = 0;
            }
        }
        /* --- modo UEFI (UsbMode=0): OTG siempre encendido salvo con cargador --- */
        else if (autoOtg && rdOk) {
            BOOLEAN vbusErr = (cur[W_MISC] & 0x10) != 0;
            BOOLEAN present = (cur[W_USBRT] & 0x10) || (cur[W_MISC] & 0x01);
            ULONG grace = 4000 / ms + 1;
            if (state == ST_OTG) {
                vbusErrN = vbusErr ? vbusErrN + 1 : 0;
                if (vbusErrN >= 2 && !backoff) {
                    HxLog("PMIC: cargador detectado (VBUS externo con OTG encendido) -> apagar OTG");
                    if (SpmiWriteOtg(p, 0)) { state = ST_CHARGER; sinceSwitch = 0; absentN = 0; }
                    vbusErrN = 0;
                }
            } else {
                absentN = present ? 0 : absentN + 1;
                if (sinceSwitch == grace && !present) {
                    HxLog("PMIC: tras apagar el OTG no aparece entrada; era falsa alarma -> encender OTG");
                    (VOID)SpmiWriteOtg(p, 1); state = ST_OTG; sinceSwitch = 0;
                    backoff = 60000 / ms;   /* no reintentar en 1 min */
                } else if (sinceSwitch > grace && absentN >= 3) {
                    HxLog("PMIC: cargador retirado -> encender OTG");
                    (VOID)SpmiWriteOtg(p, 1); state = ST_OTG; sinceSwitch = 0;
                    backoff = 3000 / ms;
                }
            }
        }

        /* --- reescaneo de PnP al cambiar el USB-C, el OTG o un puerto del xHCI --- */
        BOOLEAN portChange = FALSE;
        {
            ULONG m = 0, n = 0;
            if (XhciPorts(c, &m, &n, NULL)) {
                if (usbMask != 0xFFFFFFFF && m != usbMask) {
                    HxLog("USB: puertos conectados %X -> %X", usbMask, m);
                    portChange = TRUE;
                }
                usbMask = m;
            }
        }
        if (p->RescanEvent && portChange) {
            rescanA = 1000 / ms + 1;
            rescanB = 4000 / ms + 1;
        }
        if (p->RescanEvent && rdOk) {
            BOOLEAN usbChange = cur[W_OTG] != prev[W_OTG];
            for (ULONG k = 10; k <= 15; k++) if (cur[k] != prev[k]) usbChange = TRUE;
            if (usbChange && prev[W_OTG] != 0xEE) {
                rescanA = 1500 / ms + 1;     /* a los 1,5 s */
                rescanB = 5000 / ms + 1;     /* y otra vez a los 5 s */
            }
            if (rescanA && --rescanA == 0) { KeSetEvent(p->RescanEvent, IO_NO_INCREMENT, FALSE); HxLog("PMIC: reescaneo PnP pedido"); }
            if (rescanB && --rescanB == 0) { KeSetEvent(p->RescanEvent, IO_NO_INCREMENT, FALSE); HxLog("PMIC: reescaneo PnP pedido (2)"); }
        }

        /* --- CW2017: % real cada ~4 s --- */
        if (p->Cw.Ok && (cwTick++ % (4000 / ms + 1)) == 0) {
            LONG cp = 0, cmv = 0, ct = 0; UCHAR mode = 0;
            if (CwSample(c, &cp, &cmv, &ct, &mode) && mode == 0x00) {
                cwPct = cp; p->TempDc = ct; cwErr = 0;
            } else if (++cwErr >= 5) {
                HxLog("CW: 5 lecturas fallidas seguidas; se pasa a la estimación por tensión");
                p->Cw.Ok = FALSE; cwPct = -1; p->TempDc = -9999;
            }
        }

        /* --- batería para Windows --- */
        LONG mv = 0, ma = 0;
        LONG oldPct = p->Pct, oldOn = p->Online, oldCh = p->Charging, oldValid = p->BattValid;
        if (ReadVi(p, &mv, &ma)) {
            ULONGLONG now = KeQueryInterruptTime();             /* 100 ns */
            ULONG cs0 = cur[W_CHG1] & 7;
            if (capMams < 0) {
                /* Anclaje: media de 20 lecturas (10 s) de la tensión compensada (R ~ 170 mOhm). */
                anchorSum += mv + ma * 17 / 100; anchorN++;
                if (anchorN >= 20) {
                    LONG ocv = anchorSum / anchorN;
                    capMams = fullMams * OcvToPct(ocv) / 100;
                    HxLog("BAT: anclaje por tensión: OCV ~%ld mV -> %ld%%", ocv, OcvToPct(ocv));
                }
            } else {
                LONGLONG dtMs = (LONGLONG)((now - lastT) / 10000);
                if (dtMs > 0 && dtMs < 10000) capMams -= (LONGLONG)ma * dtMs;   /* ma > 0 = descarga */
                if (capMams > fullMams) capMams = fullMams;
                if (capMams < 0) capMams = 0;
                if (cs0 == 5 && state == ST_CHARGER) capMams = fullMams;    /* carga terminada */
                if (mv < 3450 && capMams > fullMams * 2 / 100) capMams = fullMams * 2 / 100;
            }
            lastT = now;
            p->Mv = mv; p->Ma = ma;
            if (cwPct >= 0) { p->Pct = cwPct; p->PctSrc = 1; }
            else if (capMams >= 0) { p->Pct = (LONG)((capMams * 100 + fullMams / 2) / fullMams); p->PctSrc = 0; }
            p->Online = (state == ST_CHARGER) && ((cur[W_USBRT] & 0x10) || (cur[W_MISC] & 1));
            ULONG cs = cur[W_CHG1] & 7;
            p->Charging = p->Online && cs >= 1 && cs <= 4;
            if (cwPct >= 0 || capMams >= 0) p->BattValid = 1;
        }
        /* --- cargador puesto pero sin cargar (20-dic) ---
         * A veces el PMIC deja de cargar con el cargador puesto (sobre todo con el aviso de humedad del Type-C,
         * 0x150B bit7) y vuelve al desenchufar y enchufar.  Si la carga está parada (estado 0 o 7) con entrada:
         * reconectar (quitar otra vez la protección 0x1572 bit4 y Type-C apagado 0,5 s) a los 2 s, luego a los
         * 5 s y a los 10 s.  Si sigue igual, NO se fuerza más: se avisa a Windows ("no carga", T500UsbC) y se
         * apunta SinCargaAviso=1 (2 si había aviso de humedad) hasta desenchufar. */
        if (rdOk && p->TypecRw) {
            static const ULONG espera[3] = { 2000, 5000, 10000 };
            static ULONG paradaN, intento, desconN;
            BOOLEAN conectado = (cur[W_USBRT] & 0x10) || (cur[W_MISC] & 0x01);
            BOOLEAN agua = (cur[W_MISC] & 0x80) != 0;
            ULONG cs = cur[W_CHG1] & 7;
            BOOLEAN parada = (cur[W_USBRT] & 0x10) && (cs == 0 || cs == 7);
            desconN = conectado ? 0 : desconN + 1;
            if (desconN >= 3000 / ms + 1 && (intento || g_SinCargaAviso)) {      /* desenchufado de verdad */
                if (g_SinCargaAviso) { HxLog("PMIC: desenchufado; se quita el aviso de no carga"); ParamSet(L"SinCargaAviso", 0, FALSE); }
                intento = 0; g_SinCargaAviso = 0; paradaN = 0;
            }
            if (!parada) {
                if (intento && !g_SinCargaAviso) HxLog("PMIC: vuelve a cargar tras %u reintento(s)", intento);
                if (!g_SinCargaAviso) intento = 0;
                paradaN = 0;
            } else if (!g_SinCargaAviso && ++paradaN * ms >= espera[intento < 3 ? intento : 2]) {
                paradaN = 0;
                if (intento < 3) {
                    intento++;
                    UCHAR wp = 0, modo = cur[W_MODE];
                    HxLog("PMIC: cargador puesto pero sin cargar (estado %u, 150B=%02X%s); reconexión %u/3",
                          cs, cur[W_MISC], agua ? ", aviso de humedad" : "", intento);
                    if (SpmiRead(p, 0x1572, &wp, 1) && (wp & 0x10)) (VOID)SpmiWriteTypec(p, 0x72, (UCHAR)(wp & ~0x10));
                    (VOID)SpmiWriteTypecMode(p, 0x01);                             /* TYPEC_DISABLE_CMD */
                    HxSleepMs(500);
                    (VOID)SpmiWriteTypecMode(p, (modo == 0xEE || (modo & 0x01)) ? 0x00 : modo);
                } else {
                    g_SinCargaAviso = agua ? 2 : 1;
                    HxLog("PMIC: sigue sin cargar tras 3 reconexiones%s: NO se fuerza; aviso a Windows",
                          agua ? " (aviso de humedad: secar o limpiar el conector)" : "");
                    ParamSet(L"SinCargaAviso", g_SinCargaAviso, FALSE);
                }
            }
        }
        if (tcOn && rdOk) TcPublish(p, cur, &tcLast);
        BOOLEAN battChanged = p->Pct != oldPct || p->Online != oldOn || p->Charging != oldCh || p->BattValid != oldValid;
        if (battChanged || (++notifyEvery % (30000 / ms + 1)) == 0) BattNotify(c);
        { static ULONG sdTick; if ((++sdTick % (30000 / ms + 1)) == 0) { if (ParamGet(L"SdDiag", 0)) SdDiag(p); if (ParamGet(L"BtDiag", 0)) BtDiag(p); } }

        if (changed) {
            HxLog("PMIC: 1006=%02X 1007=%02X 1010=%02X 110B=%02X 1110=%02X 1140=%02X 1210=%02X 1308=%02X 1310=%02X 1340=%02X",
                  cur[0], cur[1], cur[2], cur[3], cur[4], cur[5], cur[6], cur[7], cur[8], cur[9]);
            HxLog("PMIC: 1506=%02X 1508=%02X 1509=%02X 150B=%02X 150F=%02X 1510=%02X 1544=%02X 4808=%02X errores=%u",
                  cur[10], cur[11], cur[12], cur[13], cur[14], cur[15], cur[16], cur[17], errs);
            LogDecoded(p, cur, " CAMBIO");
            RtlCopyMemory(prev, cur, sizeof(prev));
        } else if (battChanged || (++ticks % (60000 / ms + 1)) == 0) {
            LogDecoded(p, cur, "");
        }
        due.QuadPart = -(LONGLONG)ms * 10000;
        if (KeWaitForSingleObject(&p->Stop, Executive, KernelMode, FALSE, &due) == STATUS_SUCCESS)
            break;
    }

out:
    TcClose();
    BtnHidDelete(c);
    if (p->RescanHandle) { ZwClose(p->RescanHandle); p->RescanHandle = NULL; p->RescanEvent = NULL; }
    Unmap(p);
    PsTerminateSystemThread(STATUS_SUCCESS);
}

NTSTATUS PmicStart(PDEVICE_CONTEXT c)
{
    PMIC_STATE *p = &c->Pmic;
    if (p->Running) return STATUS_SUCCESS;
    if (!ParamGet(L"PmicDiag", 1)) { HxLog("PMIC: desactivado (PmicDiag=0)"); return STATUS_SUCCESS; }
    if (T500OtroDuenoPmic()) {
        HxLog("PMIC: el HimaxSpiTouch antiguo sigue manejando el PMIC; no se arranca hasta reiniciar");
        return STATUS_SUCCESS;
    }

    KeInitializeEvent(&p->Stop, NotificationEvent, FALSE);
    HANDLE h;
    OBJECT_ATTRIBUTES oa;
    InitializeObjectAttributes(&oa, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
    NTSTATUS s = PsCreateSystemThread(&h, THREAD_ALL_ACCESS, &oa, NULL, NULL, PmicThread, c);
    if (!NT_SUCCESS(s)) { HxLog("PMIC: no se pudo crear el hilo (%08X)", s); return s; }
    s = ObReferenceObjectByHandle(h, THREAD_ALL_ACCESS, *PsThreadType, KernelMode,
                                  (PVOID *)&p->Thread, NULL);
    ZwClose(h);
    if (!NT_SUCCESS(s)) { p->Thread = NULL; return s; }
    p->Running = TRUE;
    return STATUS_SUCCESS;
}

VOID PmicStop(PDEVICE_CONTEXT c)
{
    PMIC_STATE *p = &c->Pmic;
    if (!p->Running) return;
    KeSetEvent(&p->Stop, IO_NO_INCREMENT, FALSE);
    if (p->Thread) {
        KeWaitForSingleObject(p->Thread, Executive, KernelMode, FALSE, NULL);
        ObDereferenceObject(p->Thread);
        p->Thread = NULL;
    }
    p->Running = FALSE;
}
