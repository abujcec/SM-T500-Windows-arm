/*
 * cpugov.c — "gobernador" de frecuencia de la CPU, como el schedutil de Linux, para el bloque
 * qcom,cpufreq-hw del SM6115 (ver CpuFreqReport en pmic.c para los registros).
 *
 * Sin el PEP de Qualcomm Windows no pide nunca otra frecuencia: la UEFI deja los Silver (0-3) en
 * 1305 MHz y los Gold (4-7) en 300 MHz, por eso con 8 núcleos iba más lento.  Cada 50 ms se mira
 * la carga de cada núcleo (tiempo en reposo de SystemProcessorPerformanceInformation) y se pide
 * para cada grupo el escalón más bajo que cubre 1,25 x la carga del núcleo más ocupado del grupo.
 * Sube al momento y baja tras 3 muestras seguidas por debajo.  Los límites térmicos (LMh) los
 * aplica el propio hardware.
 *
 * Parámetros: CpuGov (1 = activo, por defecto; 0 = no tocar), CpuGovMs (periodo, por defecto 50).
 *
 * Modos (20-dic), CpuModo, se relee cada 2 s sin reiniciar:
 *   0 = ahorro de batería: sube poco (margen 110 %, máximo con 95 % de carga, baja enseguida) y con techo:
 *       Silver hasta el 5.º escalón (~1,3 GHz), Gold hasta la mitad de su tabla; temperatura máx. 75 C.
 *   1 = normal (por defecto): margen 125 %, máximo con 90 % de carga, baja tras 3 muestras; 85 C.
 *   2 = rendimiento: margen 160 %, máximo con 75 %, baja tras 8 muestras (400 ms), Silver como mínimo en
 *       el 3.er escalón y Gold en el 2.º, subida brusca de 30 puntos -> al máximo, Gold acompaña a los
 *       Silver saturados; 85 C.
 *   3 = máximo rendimiento: los dos grupos siempre en el escalón más alto; 85 C.
 *   5 = automático (por defecto desde el 21-dic): con el cargador puesto, CpuAutoAC (3 = máximo); con batería,
 *       CpuAutoBat (1 = normal).  Windows avisa al cambiar (GUID_ACDC_POWER_SOURCE).
 *   Ahorro de batería de Windows activado (GUID_POWER_SAVING_STATUS): CpuAutoAhorro (0 = ahorro) en
 *   cualquier modo salvo el 4; CpuAhorroWin = 0 lo desactiva.
 *   Brillo por modo (21-dic): al cambiar de modo se pone en HKLM\SOFTWARE\T500Brillo\Brillo (lo que usa el
 *   regulador de la bandeja y aplica brillo.c) el brillo de ese modo, BrilloModoN (por defecto 30 / 50 /
 *   70 / 80 / 50 para los modos 0-4).  Si después lo cambias con el regulador, se guarda como el de ese modo.
 *   BrilloPorModo = 0 lo desactiva.
 *   4 = personalizado: cada valor se lee de su parámetro (si falta, el del modo normal):
 *       CpuMargen (%), CpuSatur (% de carga para ir al máximo), CpuBajada (muestras antes de bajar),
 *       CpuMin0 / CpuMin1 y CpuMax0 / CpuMax1 (escalón mínimo y máximo de Silver / Gold; 0 = el primero),
 *       CpuSalto (puntos de subida brusca que llevan al máximo, 0 = no), CpuArrastre (1 = Gold acompaña a
 *       Silver saturados), CpuHotC (temperatura de la CPU a la que empieza a bajar el techo, en C).
 * En TODOS los modos actúa el límite de temperatura: por encima de la temperatura del modo baja un escalón
 * cada 2 s (no por debajo del 4.º) y lo recupera al bajar 10 C.
 * Compatibilidad: sin CpuModo, CpuPerfil = 1 equivale al modo 2.  CpuPerf0 / CpuPerf1 (escalón fijo de un
 * grupo, para pruebas) siguen funcionando, ahora también con el límite de temperatura.
 */
#include <ntddk.h>
#include <wdf.h>
#include <ntstrsafe.h>
#include "plataforma.h"
#include "util.h"

typedef struct _SPPI {
    LARGE_INTEGER IdleTime, KernelTime, UserTime, DpcTime, InterruptTime;
    ULONG InterruptCount;
} SPPI;

NTSYSAPI NTSTATUS NTAPI ZwQuerySystemInformation(ULONG Class, PVOID Info, ULONG Len, PULONG Ret);
#define SystemProcessorPerformanceInformation 8

/* Temperaturas: TSENS (qcom,tsens24xx), TM en 0x04411000; estado del sensor n en TM + 0xA0 + 4n:
 * bits 11:0 temperatura en décimas de °C (con signo), bit 21 válido.  Sensores del DT de la tablet:
 * 0 mapss, 1 cdsp, 2 wlan, 3 cámara, 4 vídeo, 5 mdm1, 6-9 Gold (cpu-1-0..3), 10-12 Silver (cpuss-0..2),
 * 13 mdm0, 14 pantalla, 15 GPU.
 * Limitación térmica (además de la del propio hardware, LMh): con la CPU >= CpuHotC (85 °C) el tope
 * de los dos grupos baja un escalón cada 2 s; por debajo de CpuHotC - 10 vuelve a subir. */
#define TSENS_TM_PHYS 0x04411000ULL
#define NSENS 16
static PUCHAR g_Tsens;

static BOOLEAN ReadTemp(ULONG n, LONG *Dc)
{
    if (!g_Tsens) return FALSE;
    for (ULONG t = 0; t < 3; t++) {
        ULONG v = READ_REGISTER_ULONG((volatile ULONG *)(g_Tsens + 0xA0 + 4 * n));
        if (v & (1u << 21)) {
            LONG x = (LONG)(v & 0xFFF);
            if (x & 0x800) x |= ~0xFFF;
            *Dc = x;
            return TRUE;
        }
    }
    return FALSE;
}

#define MAXCPU 8
#define NIDX   12

static PETHREAD g_GovThread;
static KEVENT   g_GovStop;
static BOOLEAN  g_GovRunning;

static ULONG GovParam(PCWSTR Name, ULONG Default)
{
    ULONG value = Default; WDFKEY key = NULL; UNICODE_STRING name;
    RtlInitUnicodeString(&name, Name);
    if (NT_SUCCESS(WdfDriverOpenParametersRegistryKey(WdfGetDriver(), KEY_READ, WDF_NO_OBJECT_ATTRIBUTES, &key))) {
        ULONG v = 0;
        if (NT_SUCCESS(WdfRegistryQueryULong(key, &name, &v))) value = v;
        WdfRegistryClose(key);
    }
    return value;
}

static VOID GovSet(PCWSTR Name, ULONG Value, BOOLEAN Remove)
{
    WDFKEY key = NULL; UNICODE_STRING name;
    RtlInitUnicodeString(&name, Name);
    if (NT_SUCCESS(WdfDriverOpenParametersRegistryKey(WdfGetDriver(), KEY_SET_VALUE | KEY_QUERY_VALUE,
                                                      WDF_NO_OBJECT_ATTRIBUTES, &key))) {
        if (Remove) (VOID)WdfRegistryRemoveValue(key, &name);
        else        (VOID)WdfRegistryAssignULong(key, &name, Value);
        (VOID)ZwFlushKey(WdfRegistryWdmGetHandle(key));
        WdfRegistryClose(key);
    }
}


/* ---- informe del bloque de frecuencia (antes en pmic.c) ---- */
static ULONG CfRd(PUCHAR b, ULONG o) { return READ_REGISTER_ULONG((volatile ULONG *)(b + o)); }
static PUCHAR CfMap(ULONGLONG Phys, SIZE_T Len)
{
    PHYSICAL_ADDRESS pa; pa.QuadPart = (LONGLONG)Phys;
    return (PUCHAR)MmMapIoSpaceEx(pa, Len, PAGE_READWRITE | PAGE_NOCACHE);
}

/* ---------- CPU: bloque de frecuencia por hardware (qcom,cpufreq-hw, linux qcom-cpufreq-hw.c) ----------
 * Dominio 0 = núcleos 0-3 (Silver, A53) en 0x0F521000; dominio 1 = núcleos 4-7 (Gold, A75) en 0x0F523000.
 * Registros: ENABLE 0x0, tabla de frecuencias 0x110 + 32*i (bits 7:0 lval, 18:16 núcleos, 31:30 fuente;
 * frecuencia = 19,2 MHz * lval si fuente != 0), tensión 0x114 + 32*i (bits 11:0 mV), PERF_STATE 0x920
 * (índice de la tabla que pide el sistema), contador de ciclos 0x9C0.
 * Sin el PEP de Qualcomm, Windows nunca escribe PERF_STATE: la CPU va al índice que dejó la UEFI.
 * Parámetros CpuPerf0 / CpuPerf1 (DWORD): índice a pedir al arrancar.  Sin valor = no se toca. */
static PUCHAR g_Cpuf[2];

BOOLEAN g_CpufOff;

VOID CpuFreqReport(BOOLEAN Full)
{
    if (g_CpufOff) return;
    if (Full) {
        /* Guarda: si leer el bloque reinicia la tablet, en el siguiente arranque no se vuelve a tocar. */
        if (GovParam(L"CpuGuard", 0) || GovParam(L"CpuReport", 1) == 0) {
            HxLog("CPU: informe desactivado (CpuGuard puesto o CpuReport=0)");
            if (GovParam(L"CpuGuard", 0)) { GovSet(L"CpuReport", 0, FALSE); GovSet(L"CpuGuard", 0, TRUE); }
            g_CpufOff = TRUE;
            return;
        }
        GovSet(L"CpuGuard", 1, FALSE);
    }
    static const ULONGLONG phys[2] = { 0x0F521000ULL, 0x0F523000ULL };
    static const char *name[2] = { "Silver 0-3", "Gold 4-7" };
    for (ULONG d = 0; d < 2; d++) {
        if (!g_Cpuf[d]) g_Cpuf[d] = CfMap(phys[d], 0x1000);
        PUCHAR b = g_Cpuf[d];
        if (!b) continue;
        if (Full) {
            HxLog("CPU: dominio %u (%s): ENABLE=%08X PERF_STATE=%u", d, name[d], CfRd(b, 0), CfRd(b, 0x920));
            ULONG last = 0;
            for (ULONG i = 0; i < 12; i++) {
                ULONG f = CfRd(b, 0x110 + 32 * i), v = CfRd(b, 0x114 + 32 * i);
                ULONG lval = f & 0xFF, src = f >> 30, cc = (f >> 16) & 7;
                ULONG mhz = src ? lval * 192 / 10 : 300;
                HxLog("CPU:   indice %2u: %4u MHz (lval=%u fuente=%u nucleos=%u) %u mV  [%08X %08X]",
                      i, mhz, lval, src, cc, v & 0xFFF, f, v);
                if (i && f == last) break;   /* la tabla se repite al final */
                last = f;
            }
        }
        ULONG c0 = CfRd(b, 0x9C0);
        HxSleepMs(200);
        ULONG c1 = CfRd(b, 0x9C0);
        HxLog("CPU: dominio %u (%s): PERF_STATE=%u, contador %u ciclos en 200 ms = %u MHz",
              d, name[d], CfRd(b, 0x920), c1 - c0, (c1 - c0) / 200000);
    }
    if (Full) GovSet(L"CpuGuard", 0, TRUE);
}


typedef struct {
    PUCHAR Base;
    ULONG  Mhz[NIDX];
    ULONG  N;          /* escalones distintos */
    ULONG  Cur;
    ULONG  Fixed;      /* 0xFFFFFFFF = gobernador */
    ULONG  Low;        /* muestras seguidas pidiendo menos */
    ULONG  Cap;        /* tope térmico (índice máximo permitido) */
} DOM;

static VOID SetIdx(DOM *d, ULONG i)
{
    if (i == d->Cur) return;
    WRITE_REGISTER_ULONG((volatile ULONG *)(d->Base + 0x920), i);
    d->Cur = i;
}

static PUCHAR mA, mB;   /* buffers de la prueba de copia del vigia */

/* 21-dic: origen de la energía y ahorro de batería de Windows, para el modo 5 (automático). */
static const GUID kGuidAcDc   = { 0x5d3e9a59, 0xe9d5, 0x4b00, { 0xa6, 0xbd, 0xff, 0x34, 0xff, 0x51, 0x65, 0x48 } };
static const GUID kGuidAhorro = { 0xe00958c0, 0xc213, 0x4ace, { 0xac, 0x77, 0xfe, 0xcc, 0xed, 0x2e, 0xee, 0xa5 } };
static volatile LONG g_EnCorriente = 1, g_AhorroWin = 0;
static PVOID g_PsAcDc, g_PsAhorro;

static NTSTATUS PowerSettingCb(LPCGUID Setting, PVOID Value, ULONG Length, PVOID Context)
{
    UNREFERENCED_PARAMETER(Context);
    if (!Value || Length < sizeof(ULONG)) return STATUS_SUCCESS;
    ULONG v = *(ULONG *)Value;
    if (RtlEqualMemory(Setting, &kGuidAcDc, sizeof(GUID)))   InterlockedExchange(&g_EnCorriente, v == 0);   /* 0 = PoAc */
    if (RtlEqualMemory(Setting, &kGuidAhorro, sizeof(GUID))) InterlockedExchange(&g_AhorroWin, v != 0);
    return STATUS_SUCCESS;
}


/* ---------- Vigía de la pantalla (21-dic) ----------
 * A veces la imagen se queda congelada y se va borrando (el panel deja de recibir fotogramas), aunque Windows
 * sigue vivo y el panel obedece dormir/despertar.  La pantalla la deja funcionando el cargador de arranque
 * (MDSS + DSI0, "continuous splash"); Windows solo escribe en el framebuffer.  Aquí se leen (solo lecturas):
 *   DISPCC MDSS_GDSC (0x05F03000): bit 31 = alimentado.  Si no lo está, no se toca nada más.
 *   MDP (0x05E01000): INTR_STATUS 0x010 (bit 26 underrun del INTF_1, bit 27 vsync).
 *   INTF_1 (0x05E6B800): TIMING_ENGINE_EN 0x06C, FRAME_COUNT 0x0AC, LINE_COUNT 0x0B0, STATUS 0x26C.
 *   DSI0 (0x05E94000): CTRL 0x004, STATUS 0x008, FIFO 0x00C, VIDEO_MODE_CTRL 0x010, INT_CTRL 0x110.
 * Cada segundo mira si FRAME_COUNT avanza; si deja de avanzar lo apunta con todo el estado ("PANTALLA:
 * PARADA"), y otra línea si vuelve.  Cada minuto, una línea de resumen (fotogramas/s).
 * Parámetros (T500Plataforma\Parameters): PantallaVigia (1 = activo, por defecto).  PantallaGuard: lo pone
 * antes de la primera lectura y lo quita después; si al arrancar sigue puesto (la lectura colgó la tablet),
 * el vigía no se activa en ese arranque y se borra. */
static PUCHAR g_PvCc, g_PvMdp, g_PvIntf, g_PvDsi;
static ULONG  g_PvFrame, g_PvParado, g_PvTick, g_PvFrame60;
static BOOLEAN g_PvOff;

static ULONG PvRd(PUCHAR b, ULONG o) { return READ_REGISTER_ULONG((volatile ULONG *)(b + o)); }

static VOID PantallaEstado(const char *Que)
{
    ULONG gdsc = PvRd(g_PvCc, 0x000);
    if (!(gdsc & 0x80000000)) { HxLog("PANTALLA: %s | MDSS_GDSC %08X: SIN ALIMENTACION", Que, gdsc); return; }
    HxLog("PANTALLA: %s | GDSC %08X | INTR %08X | TE_EN %08X FRAME %u LINE %u ST %08X | DSI CTRL %08X ST %08X FIFO %08X VIDEO %08X INT %08X",
          Que, gdsc, PvRd(g_PvMdp, 0x010), PvRd(g_PvIntf, 0x06C), PvRd(g_PvIntf, 0x0AC), PvRd(g_PvIntf, 0x0B0),
          PvRd(g_PvIntf, 0x26C), PvRd(g_PvDsi, 0x004), PvRd(g_PvDsi, 0x008), PvRd(g_PvDsi, 0x00C),
          PvRd(g_PvDsi, 0x010), PvRd(g_PvDsi, 0x110));
}

static PUCHAR PvMap(ULONGLONG Phys)
{
    PHYSICAL_ADDRESS pa; pa.QuadPart = Phys;
    return (PUCHAR)MmMapIoSpaceEx(pa, 0x1000, PAGE_READWRITE | PAGE_NOCACHE);
}

/* Cada segundo desde el hilo del gobernador. */
static VOID PantallaVigiar(VOID)
{
    if (g_PvOff) return;
    if (!g_PvCc) {
        if (!GovParam(L"PantallaVigia", 1)) { g_PvOff = TRUE; return; }
        if (GovParam(L"PantallaGuard", 0)) {
            HxLog("PANTALLA: la lectura anterior colgo la tablet (PantallaGuard); vigia desactivado en este arranque");
            GovSet(L"PantallaGuard", 0, TRUE); g_PvOff = TRUE; return;
        }
        g_PvCc = PvMap(0x05F03000ULL); g_PvMdp = PvMap(0x05E01000ULL);
        g_PvIntf = PvMap(0x05E6B000ULL); g_PvDsi = PvMap(0x05E94000ULL);
        if (!g_PvCc || !g_PvMdp || !g_PvIntf || !g_PvDsi) { HxLog("PANTALLA: no se pueden mapear los registros"); g_PvOff = TRUE; return; }
        g_PvIntf += 0x800;                                    /* INTF_1 = 0x05E6B800 */
        GovSet(L"PantallaGuard", 1, FALSE);
        PantallaEstado("inicio");
        GovSet(L"PantallaGuard", 0, TRUE);
        g_PvFrame = g_PvFrame60 = PvRd(g_PvIntf, 0x0AC);
        return;
    }
    if (!(PvRd(g_PvCc, 0x000) & 0x80000000)) {               /* MDSS sin alimentación: no leer el MDP */
        if (g_PvParado++ == 1) PantallaEstado("PARADA");
        return;
    }
    ULONG f = PvRd(g_PvIntf, 0x0AC);
    if (f == g_PvFrame) {
        if (++g_PvParado == 2) PantallaEstado("PARADA (el contador de fotogramas no avanza)");
    } else {
        if (g_PvParado >= 2) { HxLog("PANTALLA: vuelve tras %u s parada", g_PvParado); PantallaEstado("vuelve"); }
        g_PvParado = 0;
    }
    g_PvFrame = f;
    if (++g_PvTick % 60 == 0) {
        HxLog("PANTALLA: %u fotogramas/s, INTR %08X", (f - g_PvFrame60) / 60, PvRd(g_PvMdp, 0x010));
        g_PvFrame60 = f;
    }
}

static VOID PantallaFin(VOID)
{
    if (g_PvCc)   { MmUnmapIoSpace(g_PvCc, 0x1000);   g_PvCc = NULL; }
    if (g_PvMdp)  { MmUnmapIoSpace(g_PvMdp, 0x1000);  g_PvMdp = NULL; }
    if (g_PvIntf) { MmUnmapIoSpace(g_PvIntf - 0x800, 0x1000); g_PvIntf = NULL; }
    if (g_PvDsi)  { MmUnmapIoSpace(g_PvDsi, 0x1000);  g_PvDsi = NULL; }
}

/* Brillo por modo: HKLM\SOFTWARE\T500Brillo\Brillo (0-100). */
static ULONG BrUsuario(ULONG Def)
{
    UNICODE_STRING path = RTL_CONSTANT_STRING(L"\\Registry\\Machine\\SOFTWARE\\T500Brillo"), name = RTL_CONSTANT_STRING(L"Brillo");
    OBJECT_ATTRIBUTES oa; HANDLE h; ULONG v = Def, len = 0;
    UCHAR buf[sizeof(KEY_VALUE_PARTIAL_INFORMATION) + 8];
    InitializeObjectAttributes(&oa, &path, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (NT_SUCCESS(ZwOpenKey(&h, KEY_QUERY_VALUE, &oa))) {
        PKEY_VALUE_PARTIAL_INFORMATION i = (PKEY_VALUE_PARTIAL_INFORMATION)buf;
        if (NT_SUCCESS(ZwQueryValueKey(h, &name, KeyValuePartialInformation, i, sizeof(buf), &len)) &&
            i->Type == REG_DWORD && i->DataLength == 4) v = *(ULONG *)i->Data;
        ZwClose(h);
    }
    return v;
}

static VOID BrPonerUsuario(ULONG v)
{
    UNICODE_STRING path = RTL_CONSTANT_STRING(L"\\Registry\\Machine\\SOFTWARE\\T500Brillo"), name = RTL_CONSTANT_STRING(L"Brillo");
    OBJECT_ATTRIBUTES oa; HANDLE h;
    InitializeObjectAttributes(&oa, &path, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (NT_SUCCESS(ZwOpenKey(&h, KEY_SET_VALUE, &oa))) {   /* solo si está instalado el regulador */
        (VOID)ZwSetValueKey(h, &name, 0, REG_DWORD, &v, sizeof(v));
        ZwClose(h);
    }
}


/* ---------- Búsqueda del sensor de la funda (21-dic, prueba) ----------
 * Con GpioScan = 1 lee cada 200 ms la entrada de las 113 patillas del TLMM (solo lectura, registro IO + 4,
 * bit 0) y apunta las que cambian: se pasa un imán por los bordes y la patilla del sensor Hall aparece en
 * el log ("GPIO n: 0 -> 1").  Tiles del SM6115 (pinctrl-sm6115.c): WEST 0x00500000, SOUTH 0x00900000,
 * EAST 0x00D00000.  Va en su propio hilo (21-dic: leer la 17 dejó colgado el hilo del gobernador y la tablet
 * lenta).  Se saltan siempre 0-3 y 14-17 (reservadas para TrustZone en el SM6115: la 15 reinicia y la 17
 * cuelga) y las de GpioSaltar0..3 (máscaras).  Guarda: antes de la primera lectura de cada patilla se apunta en GpioScanPin; si la
 * tablet se reinicia leyéndola, en el siguiente arranque esa patilla pasa a GpioMalas0..3 y no se lee. */
#define NGPIO 113
static PUCHAR g_Tile[3];
static UCHAR  g_GpioTile[NGPIO], g_GpioVal[NGPIO], g_GpioOk[NGPIO];
static ULONG  g_GpioMalas[4];
static BOOLEAN g_GpioOn, g_GpioListo;

static VOID GpioTiles(VOID)
{
    /* 0 = WEST, 1 = SOUTH, 2 = EAST */
    static const struct { UCHAR a, z, t; } r[] = { {0,7,0}, {8,11,2}, {12,17,0}, {18,64,2}, {65,71,0}, {72,79,1},
        {80,86,0}, {87,88,2}, {89,89,0}, {90,91,2}, {92,97,0}, {98,112,1} };
    for (ULONG i = 0; i < sizeof(r) / sizeof(r[0]); i++)
        for (ULONG n = r[i].a; n <= r[i].z; n++) g_GpioTile[n] = r[i].t;
}

static VOID GpioEscanear(VOID)
{
    if (!g_GpioListo) {
        g_GpioListo = TRUE;
        if (!GovParam(L"GpioScan", 0)) return;
        static const PCWSTR mal[4] = { L"GpioMalas0", L"GpioMalas1", L"GpioMalas2", L"GpioMalas3" };
        static const PCWSTR sal[4] = { L"GpioSaltar0", L"GpioSaltar1", L"GpioSaltar2", L"GpioSaltar3" };
        for (ULONG i = 0; i < 4; i++) g_GpioMalas[i] = GovParam(mal[i], 0) | GovParam(sal[i], 0);
        g_GpioMalas[0] |= 0x0003C00F;                          /* 0-3 y 14-17 */
        ULONG pin = GovParam(L"GpioScanPin", 0xFFFF);
        if (pin < NGPIO) {
            g_GpioMalas[pin / 32] |= 1u << (pin % 32);
            GovSet(mal[pin / 32], g_GpioMalas[pin / 32], FALSE);
            HxLog("GPIO: la lectura de la patilla %u reinicio la tablet; se marca y no se vuelve a leer", pin);
        }
        GovSet(L"GpioScanPin", 0, TRUE);
        static const ULONGLONG base[3] = { 0x00500000ULL, 0x00900000ULL, 0x00D00000ULL };
        for (ULONG t = 0; t < 3; t++) {
            PHYSICAL_ADDRESS pa; pa.QuadPart = base[t];
            g_Tile[t] = (PUCHAR)MmMapIoSpaceEx(pa, 0x100000, PAGE_READWRITE | PAGE_NOCACHE);
            if (!g_Tile[t]) { HxLog("GPIO: no se puede mapear el tile %u", t); return; }
        }
        GpioTiles();
        g_GpioOn = TRUE;
        HxLog("GPIO: busqueda activa (pasa un iman por los bordes); malas %08X %08X %08X %08X",
              g_GpioMalas[0], g_GpioMalas[1], g_GpioMalas[2], g_GpioMalas[3]);
        return;
    }
    if (!g_GpioOn) return;
    for (ULONG n = 0; n < NGPIO; n++) {
        if (g_GpioMalas[n / 32] & (1u << (n % 32))) continue;
        if (!g_GpioOk[n]) GovSet(L"GpioScanPin", n, FALSE);           /* guarda de la primera lectura */
        ULONG v = READ_REGISTER_ULONG((volatile ULONG *)(g_Tile[g_GpioTile[n]] + 0x1000 * n + 4)) & 1;
        if (!g_GpioOk[n]) {
            g_GpioOk[n] = 1; g_GpioVal[n] = (UCHAR)v;
            if (n == NGPIO - 1) {
                GovSet(L"GpioScanPin", 0, TRUE);
                char s[NGPIO + 1];
                for (ULONG k = 0; k < NGPIO; k++) s[k] = (g_GpioMalas[k / 32] & (1u << (k % 32))) ? 'x' : (char)('0' + g_GpioVal[k]);
                s[NGPIO] = 0;
                HxLog("GPIO: estado inicial 0..112: %s", s);
            }
        } else if (v != g_GpioVal[n]) {
            HxLog("GPIO: patilla %u: %u -> %u", n, g_GpioVal[n], v);
            g_GpioVal[n] = (UCHAR)v;
        }
    }
}

static PETHREAD g_GpioThread;
static VOID GpioThread(PVOID Ctx)
{
    UNREFERENCED_PARAMETER(Ctx);
    LARGE_INTEGER t; t.QuadPart = -200LL * 10000;
    do GpioEscanear(); while (g_GpioOn && KeWaitForSingleObject(&g_GovStop, Executive, KernelMode, FALSE, &t) == STATUS_TIMEOUT);
    for (ULONG k = 0; k < 3; k++) if (g_Tile[k]) { MmUnmapIoSpace(g_Tile[k], 0x100000); g_Tile[k] = NULL; }
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static VOID GovThread(PVOID Ctx)
{
    UNREFERENCED_PARAMETER(Ctx);
    static const ULONGLONG phys[2] = { 0x0F521000ULL, 0x0F523000ULL };
    DOM dom[2];
    RtlZeroMemory(dom, sizeof(dom));
    /* Guarda: si cambiar la frecuencia colgara o reiniciara la tablet, no seguir haciéndolo.  20-dic: antes,
     * UN arranque cortado (p. ej. apagar antes de 30 s) dejaba CpuGov=0 para siempre y la tablet lenta sin
     * avisar.  Ahora CpuGovGuard cuenta los arranques cortados seguidos: con 2, ESTE arranque va sin
     * gobernador y el siguiente lo vuelve a intentar (CpuGov no se toca). */
    ULONG guard = GovParam(L"CpuGovGuard", 0);
    if (guard >= 2) {
        HxLog("GOV: los %u arranques anteriores se cortaron con el gobernador activo; este arranque va sin el "
              "(el siguiente lo vuelve a intentar)", guard);
        GovSet(L"CpuGovGuard", 0, TRUE);
        goto out;
    }
    if (guard) HxLog("GOV: el arranque anterior se cortó antes de 30 s (CpuGovGuard=%u); se sigue", guard);
    GovSet(L"CpuGovGuard", guard + 1, FALSE);
    for (ULONG d = 0; d < 2; d++) {
        PHYSICAL_ADDRESS pa; pa.QuadPart = (LONGLONG)phys[d];
        dom[d].Base = (PUCHAR)MmMapIoSpaceEx(pa, 0x1000, PAGE_READWRITE | PAGE_NOCACHE);
        if (!dom[d].Base) { HxLog("GOV: no se pudo mapear el dominio %u", d); goto out; }
        ULONG last = 0xFFFFFFFF;
        for (ULONG i = 0; i < NIDX; i++) {
            ULONG f = READ_REGISTER_ULONG((volatile ULONG *)(dom[d].Base + 0x110 + 32 * i));
            if (f == last) break;
            last = f;
            dom[d].Mhz[i] = (f >> 30) ? (f & 0xFF) * 192 / 10 : 300;
            dom[d].N = i + 1;
        }
        dom[d].Cur = READ_REGISTER_ULONG((volatile ULONG *)(dom[d].Base + 0x920));
        dom[d].Fixed = GovParam(d ? L"CpuPerf1" : L"CpuPerf0", 0xFFFFFFFF);
        if (dom[d].Fixed != 0xFFFFFFFF && dom[d].Fixed < dom[d].N) {
            dom[d].Cur = 0xFFFFFFFF; SetIdx(&dom[d], dom[d].Fixed);
        }
        HxLog("GOV: dominio %u: %u escalones, %u-%u MHz, %s", d, dom[d].N, dom[d].Mhz[0],
              dom[d].Mhz[dom[d].N ? dom[d].N - 1 : 0],
              dom[d].Fixed < dom[d].N ? "fijo (CpuPerf, con limite de temperatura)" : "gobernador");
    }

    for (ULONG d = 0; d < 2; d++) dom[d].Cap = dom[d].N ? dom[d].N - 1 : 0;
    {
        PHYSICAL_ADDRESS pa; pa.QuadPart = (LONGLONG)TSENS_TM_PHYS;
        g_Tsens = (PUCHAR)MmMapIoSpaceEx(pa, 0x200, PAGE_READWRITE | PAGE_NOCACHE);
        LONG t6 = 0, t10 = 0, t15 = 0;
        BOOLEAN ok = ReadTemp(6, &t6) && ReadTemp(10, &t10);
        (VOID)ReadTemp(15, &t15);
        HxLog("GOV: TSENS %s: Gold %ld.%ld C, Silver %ld.%ld C, GPU %ld.%ld C", ok ? "OK" : "sin datos",
              t6 / 10, t6 % 10, t10 / 10, t10 % 10, t15 / 10, t15 % 10);
        if (!ok && g_Tsens) { MmUnmapIoSpace(g_Tsens, 0x200); g_Tsens = NULL; }
    }
    LONG hot = 850;
    ULONG thermTick = 0, maxSeen = 0;

    ULONG ms = GovParam(L"CpuGovMs", 50);
    if (ms < 10) ms = 10;
    ULONG ncpu = KeQueryActiveProcessorCountEx(ALL_PROCESSOR_GROUPS);
    if (ncpu > MAXCPU) ncpu = MAXCPU;
    HxLog("GOV: activo con %u procesadores, cada %u ms", ncpu, ms);

    SPPI prev[MAXCPU], cur[MAXCPU];
    ULONG ret = 0;
    if (!NT_SUCCESS(ZwQuerySystemInformation(SystemProcessorPerformanceInformation, prev, sizeof(prev), &ret))) {
        HxLog("GOV: no se puede leer la carga de la CPU");
        goto out;
    }
    ULONG tick = 0, upSum[2] = { 0 }, changes[2] = { 0 };
    ULONG margen = 125, satur = 90, bajada = 3, minIdx[2] = { 0, 0 }, maxIdx[2] = { 0xFF, 0xFF }, ajTick = 0;
    ULONG salto = 0, arrastre = 0, prevLoad[2] = { 0, 0 }, modo = 1, modoAnt = 0xFF;
    /* Vigía (17-dic): para encontrar la lentitud que acaba en bloqueo.  Cada 10 s una línea con la carga de
     * cada núcleo, interrupciones/s, % en DPC y en interrupciones, frecuencias y temperatura; y al momento
     * si este hilo (prioridad normal) tarda en despertar mucho más de lo pedido. */
    static SPPI v0[8];
    ULONGLONG vT0 = KeQueryInterruptTime(), last = vT0, peorRetraso = 0;
    BOOLEAN vOk = NT_SUCCESS(ZwQuerySystemInformation(SystemProcessorPerformanceInformation, v0, sizeof(v0), &ret));
    for (;;) {
        LARGE_INTEGER due; due.QuadPart = -(LONGLONG)ms * 10000;
        if (KeWaitForSingleObject(&g_GovStop, Executive, KernelMode, FALSE, &due) == STATUS_SUCCESS) break;
        {
            ULONGLONG now = KeQueryInterruptTime(), gap = (now - last) / 10000;
            last = now;
            if (gap > peorRetraso) peorRetraso = gap;
            if (gap > (ULONGLONG)ms * 6) HxLog("VIGIA: el hilo tardó %llu ms en despertar (pedidos %u)", gap, ms);
        }
        if (!NT_SUCCESS(ZwQuerySystemInformation(SystemProcessorPerformanceInformation, cur, sizeof(cur), &ret)))
            continue;
        if (vOk && KeQueryInterruptTime() - vT0 >= 10ULL * 10000000) {
            ULONGLONG dt = KeQueryInterruptTime() - vT0;            /* 100 ns */
            ULONG nn = ret / sizeof(SPPI); if (nn > 8) nn = 8;
            CHAR linea[200]; ULONG pos = 0; ULONGLONG ints = 0, dpc = 0, isr = 0;
            for (ULONG i = 0; i < nn; i++) {
                LONGLONG idle = cur[i].IdleTime.QuadPart - v0[i].IdleTime.QuadPart;
                LONGLONG tot = (cur[i].KernelTime.QuadPart - v0[i].KernelTime.QuadPart) + (cur[i].UserTime.QuadPart - v0[i].UserTime.QuadPart);
                ULONG l = tot > 0 ? (ULONG)(100 - idle * 100 / tot) : 0; if (l > 100) l = 100;
                ints += cur[i].InterruptCount - v0[i].InterruptCount;
                dpc += cur[i].DpcTime.QuadPart - v0[i].DpcTime.QuadPart;
                isr += cur[i].InterruptTime.QuadPart - v0[i].InterruptTime.QuadPart;
                if (pos < sizeof(linea) - 8) { NTSTATUS e = RtlStringCbPrintfA(linea + pos, sizeof(linea) - pos, "%u ", l); if (NT_SUCCESS(e)) { size_t k; RtlStringCbLengthA(linea + pos, sizeof(linea) - pos, &k); pos += (ULONG)k; } }
                v0[i] = cur[i];
            }
            ULONGLONG tt = dt * (nn ? nn : 1);
            LONG tc = -1000; (VOID)ReadTemp(6, &tc);
            {   /* 20-dic: velocidad de copia de memoria cada minuto (solo con Log=1 y MemTest=1, por defecto), para
                 * pillar la lentitud intermitente.  Copia 4 veces 8 MB en los Gold: unos 10-30 ms por minuto. */
                static ULONG memTick; static BOOLEAN mNo;
                if (!mNo && HxLogOn() && (memTick++ % 6) == 0) {
                    const SIZE_T T = 8 * 1024 * 1024;
                    if (!mA) {
                        if (!GovParam(L"MemTest", 1)) mNo = TRUE;
                        else {
                            mA = (PUCHAR)ExAllocatePool2(POOL_FLAG_PAGED, T, 'mT5T');
                            mB = (PUCHAR)ExAllocatePool2(POOL_FLAG_PAGED, T, 'mT5T');
                            if (!mA || !mB) { HxLog("VIGIA: sin memoria para la prueba de copia"); mNo = TRUE; }
                            else RtlFillMemory(mA, T, 0x5A);
                        }
                    }
                    if (mA && mB) {
                        GROUP_AFFINITY ga = { 0 }, old;
                        ga.Mask = 0xF0;
                        KeSetSystemGroupAffinityThread(&ga, &old);
                        RtlCopyMemory(mB, mA, T);                     /* calentar */
                        LARGE_INTEGER f, t0 = KeQueryPerformanceCounter(&f);
                        for (int k = 0; k < 4; k++) RtlCopyMemory(k & 1 ? mA : mB, k & 1 ? mB : mA, T);
                        LARGE_INTEGER t1 = KeQueryPerformanceCounter(NULL);
                        KeRevertToUserGroupAffinityThread(&old);
                        ULONGLONG us = (ULONGLONG)(t1.QuadPart - t0.QuadPart) * 1000000ULL / (ULONGLONG)f.QuadPart;
                        ULONGLONG mbs = us ? (4ULL * 8 * 1000000ULL) / us : 0;   /* MB copiados por s, como la prueba de PowerShell */
                        HxLog("VIGIA: copia de memoria %llu.%02llu GB/s (%llu us) | %u/%u MHz",
                              mbs / 1000, (mbs % 1000) / 10, us,
                              dom[0].Mhz[dom[0].Cur < dom[0].N ? dom[0].Cur : 0], dom[1].Mhz[dom[1].Cur < dom[1].N ? dom[1].Cur : 0]);
                    }
                }
            }
            {   /* 20-dic: periodo del reloj de la DDR (ps) en la direccion DdrDir (0x447D220 en el SM-T500, la que
                 * da RamRapidaDxe).  Solo para diagnosticar: probado que la DDR sigue a 1555 MHz en Windows. */
                static volatile ULONG *ddr; static BOOLEAN ddrHecho;
                if (!ddrHecho) {
                    ddrHecho = TRUE;
                    ULONG dir = GovParam(L"DdrDir", 0);
                    if (dir) { PHYSICAL_ADDRESS pa; pa.QuadPart = dir; ddr = (volatile ULONG *)MmMapIoSpaceEx(pa, 4, PAGE_READWRITE | PAGE_NOCACHE); HxLog("VIGIA: DdrDir 0x%lx -> %p", dir, (PVOID)ddr); }
                }
                if (ddr) { ULONG v = *ddr; HxLog("VIGIA: DDR periodo %lu -> %lu MHz", v, v ? 1000000UL / v : 0); }
            }
            HxLog("VIGIA: carga%% %s| int/s %llu | DPC %llu%% ISR %llu%% | %u/%u MHz | %ld C | peor despertar %llu ms",
                  linea, ints * 10000000 / dt, dpc * 100 / tt, isr * 100 / tt,
                  dom[0].Mhz[dom[0].Cur < dom[0].N ? dom[0].Cur : 0], dom[1].Mhz[dom[1].Cur < dom[1].N ? dom[1].Cur : 0],
                  tc / 10, peorRetraso);
            vT0 = KeQueryInterruptTime(); peorRetraso = 0;
        }
        if ((tick % (1000 / ms + 1)) == 0) PantallaVigiar();   /* vigía de la pantalla, cada segundo */
        if ((ajTick++ % (2000 / ms + 1)) == 0) {   /* ajustes, cada 2 s */
            ULONG pedido = GovParam(L"CpuModo", GovParam(L"CpuPerfil", 0) ? 2 : 5);
            modo = pedido;
            if (modo == 5) modo = g_EnCorriente ? GovParam(L"CpuAutoAC", 3) : GovParam(L"CpuAutoBat", 1);
            if (g_AhorroWin && pedido != 4 && GovParam(L"CpuAhorroWin", 1)) modo = GovParam(L"CpuAutoAhorro", 0);
            if (modo > 4) modo = 1;
            if (modo == 3 && !g_Tsens) modo = 2;   /* sin sensores de temperatura no se deja al máximo fijo */
            /* valores del modo normal */
            margen = 125; satur = 90; bajada = 3; minIdx[0] = minIdx[1] = 0; maxIdx[0] = maxIdx[1] = 0xFF;
            salto = 0; arrastre = 0; hot = 850;
            if (modo == 0) {                       /* ahorro de batería */
                margen = 110; satur = 95; bajada = 2; hot = 750;
                maxIdx[0] = 4; maxIdx[1] = dom[1].N ? (dom[1].N - 1) / 2 : 0;
            } else if (modo == 2) {                /* rendimiento */
                margen = 160; satur = 75; bajada = 8; minIdx[0] = 2; minIdx[1] = 1; salto = 30; arrastre = 1;
            } else if (modo == 3) {                /* máximo rendimiento */
                minIdx[0] = minIdx[1] = 0xFF;      /* = el último escalón */
            } else if (modo == 4) {                /* personalizado */
                margen = GovParam(L"CpuMargen", margen);
                satur = GovParam(L"CpuSatur", satur);
                bajada = GovParam(L"CpuBajada", bajada);
                minIdx[0] = GovParam(L"CpuMin0", 0);  minIdx[1] = GovParam(L"CpuMin1", 0);
                maxIdx[0] = GovParam(L"CpuMax0", 0xFF); maxIdx[1] = GovParam(L"CpuMax1", 0xFF);
                salto = GovParam(L"CpuSalto", 0);
                arrastre = GovParam(L"CpuArrastre", 0);
                hot = (LONG)GovParam(L"CpuHotC", 85) * 10;
            }
            if (hot < 500) hot = 500;
            if (hot > 1000) hot = 1000;            /* nunca por encima de 100 C */
            {   /* brillo por modo */
                static ULONG brPuesto = 0xFFFFFFFF, brModo = 0xFF;
                static const ULONG brDef[5] = { 30, 50, 70, 80, 50 };
                static const PCWSTR brNom[5] = { L"BrilloModo0", L"BrilloModo1", L"BrilloModo2", L"BrilloModo3", L"BrilloModo4" };
                if (GovParam(L"BrilloPorModo", 1)) {
                    ULONG ahora = BrUsuario(0xFFFFFFFF);
                    if (modo == brModo) {
                        if (ahora != 0xFFFFFFFF && brPuesto != 0xFFFFFFFF && ahora != brPuesto && ahora <= 100) {
                            GovSet(brNom[modo], ahora, FALSE);              /* lo ha cambiado el usuario */
                            HxLog("GOV: brillo del modo %u = %u %% (cambiado por el usuario)", modo, ahora);
                            brPuesto = ahora;
                        }
                    } else if (ahora != 0xFFFFFFFF) {
                        ULONG v = GovParam(brNom[modo], brDef[modo]);
                        if (v > 100) v = 100;
                        if (v != ahora) { BrPonerUsuario(v); HxLog("GOV: brillo del modo %u: %u %%", modo, v); }
                        brPuesto = v; brModo = modo;
                    }
                }
            }
            if (modo != modoAnt) {
                static const char *nom[] = { "ahorro", "normal", "rendimiento", "maximo", "personalizado" };
                if (pedido == 5 || g_AhorroWin)
                    HxLog("GOV: CpuModo %u: %s%s -> modo %u", pedido, g_EnCorriente ? "con cargador" : "con bateria",
                          g_AhorroWin ? ", ahorro de bateria de Windows" : "", modo);
                HxLog("GOV: modo %u (%s): margen %u, satur %u, bajada %u, min %u/%u, max %u/%u, salto %u, arrastre %u, %ld C",
                      modo, nom[modo], margen, satur, bajada, minIdx[0], minIdx[1], maxIdx[0], maxIdx[1], salto, arrastre, hot / 10);
                modoAnt = modo;
            }
            if (margen < 100) margen = 100;
            if (satur < 30) satur = 30;
            if (bajada < 1) bajada = 1;
        }
        ULONG n = ret / sizeof(SPPI); if (n > ncpu) n = ncpu;
        ULONG load[2] = { 0, 0 };     /* carga máxima (%) de cada grupo */
        for (ULONG i = 0; i < n; i++) {
            LONGLONG idle = cur[i].IdleTime.QuadPart - prev[i].IdleTime.QuadPart;
            LONGLONG tot  = (cur[i].KernelTime.QuadPart - prev[i].KernelTime.QuadPart)
                          + (cur[i].UserTime.QuadPart - prev[i].UserTime.QuadPart);   /* Kernel incluye el reposo */
            ULONG l = (tot > 0) ? (ULONG)(100 - (idle * 100) / tot) : 0;
            if (l > 100) l = 100;
            ULONG d = (i < 4) ? 0 : 1;
            if (l > load[d]) load[d] = l;
            prev[i] = cur[i];
        }
        /* --- temperatura: cada ~1 s --- */
        if (g_Tsens && (++thermTick % (1000 / ms + 1)) == 0) {
            LONG tmax = -1000, tcpu = -1000;
            for (ULONG sn = 0; sn < NSENS; sn++) {
                LONG t;
                if (!ReadTemp(sn, &t)) continue;
                if (t > tmax) tmax = t;
                if (sn >= 6 && sn <= 12 && t > tcpu) tcpu = t;
            }
            if ((ULONG)(tmax > 0 ? tmax : 0) > maxSeen) maxSeen = (ULONG)tmax;
            static ULONG hotTick = 0;
            if (tcpu >= hot) {
                if ((++hotTick % 2) == 0)
                    for (ULONG d = 0; d < 2; d++) if (dom[d].Cap > 3) {
                        dom[d].Cap--;
                        HxLog("GOV: CPU a %ld.%ld C: tope del dominio %u -> %u MHz", tcpu / 10, tcpu % 10, d, dom[d].Mhz[dom[d].Cap]);
                    }
            } else if (tcpu < hot - 100) {
                hotTick = 0;
                for (ULONG d = 0; d < 2; d++) if (dom[d].N && dom[d].Cap < dom[d].N - 1) dom[d].Cap++;
            }
            for (ULONG d = 0; d < 2; d++) if (dom[d].Cur > dom[d].Cap && dom[d].Cur < dom[d].N) SetIdx(&dom[d], dom[d].Cap);
            /* Para consultarlo desde Windows: reg query ...\T500Plataforma\Parameters /v TempCpu */
            if (HxLogOn() && (thermTick % (10 * (1000 / ms + 1))) == 0) {
                GovSet(L"TempCpu", (ULONG)tcpu, FALSE);
                GovSet(L"TempMax", (ULONG)tmax, FALSE);
            }
        }

        for (ULONG d = 0; d < 2; d++) {
            DOM *x = &dom[d];
            if (!x->N) continue;
            /* objetivo: frecuencia actual * carga * margen */
            ULONG curMhz = x->Mhz[x->Cur < x->N ? x->Cur : x->N - 1];
            ULONG target = curMhz * load[d] * margen / 10000;
            ULONG want = x->N - 1;
            for (ULONG i = 0; i < x->N; i++) if (x->Mhz[i] >= target) { want = i; break; }
            if (load[d] >= satur) want = x->N - 1;                    /* saturado: al máximo */
            if (salto && load[d] >= prevLoad[d] + salto) want = x->N - 1;   /* subida brusca: al máximo */
            if (d == 1 && arrastre && load[0] >= satur && want < x->N / 2) want = x->N / 2;   /* Silver saturados */
            ULONG mn = minIdx[d] < x->N ? minIdx[d] : x->N - 1;
            ULONG mx = maxIdx[d] < x->N ? maxIdx[d] : x->N - 1;
            if (mx < mn) mx = mn;
            if (want < mn) want = mn;                                  /* escalón mínimo */
            if (want > mx) want = mx;                                  /* escalón máximo del modo */
            if (x->Fixed < x->N) want = x->Fixed;                      /* CpuPerf0/1: fijo (pruebas) */
            if (want > x->Cap) want = x->Cap;                          /* tope térmico: siempre */
            if (want > x->Cur || x->Cur >= x->N) { SetIdx(x, want); x->Low = 0; changes[d]++; }
            else if (want < x->Cur) { if (++x->Low >= bajada) { SetIdx(x, want); x->Low = 0; changes[d]++; } }
            else x->Low = 0;
            upSum[d] += x->Cur;
        }
        prevLoad[0] = load[0]; prevLoad[1] = load[1];
        if (++tick == 30000 / ms) { GovSet(L"CpuGovGuard", 0, TRUE); HxLog("GOV: 30 s sin problemas"); }
        if ((tick % (60000 / ms)) == 0) {   /* resumen cada minuto */
            ULONG t = 60000 / ms;
            HxLog("GOV: último minuto: Silver escalón medio %u.%u (ahora %u MHz, %u cambios), Gold escalón medio %u.%u (ahora %u MHz, %u cambios)",
                  upSum[0] / t, (upSum[0] * 10 / t) % 10, dom[0].Mhz[dom[0].Cur < dom[0].N ? dom[0].Cur : 0], changes[0],
                  upSum[1] / t, (upSum[1] * 10 / t) % 10, dom[1].Mhz[dom[1].Cur < dom[1].N ? dom[1].Cur : 0], changes[1]);
            upSum[0] = upSum[1] = changes[0] = changes[1] = 0;
            if (g_Tsens) {
                LONG a = 0, b = 0, g = 0, sk = 0;
                (VOID)ReadTemp(6, &a); (VOID)ReadTemp(10, &b); (VOID)ReadTemp(15, &g); (VOID)ReadTemp(14, &sk);
                HxLog("GOV: temperaturas: Gold %ld.%ld C, Silver %ld.%ld C, GPU %ld.%ld C, pantalla %ld.%ld C (máx. del minuto %lu.%lu C)",
                      a / 10, a % 10, b / 10, b % 10, g / 10, g % 10, sk / 10, sk % 10, maxSeen / 10, maxSeen % 10);
                maxSeen = 0;
            }
        }
    }
out:
    PantallaFin();
    if (mA) { ExFreePoolWithTag(mA, 'mT5T'); mA = NULL; }
    if (mB) { ExFreePoolWithTag(mB, 'mT5T'); mB = NULL; }
    for (ULONG d = 0; d < 2; d++) if (dom[d].Base) MmUnmapIoSpace(dom[d].Base, 0x1000);
    if (g_Tsens) { MmUnmapIoSpace(g_Tsens, 0x200); g_Tsens = NULL; }
    PsTerminateSystemThread(STATUS_SUCCESS);
}

VOID CpuGovStart(VOID)
{
    if (g_GovRunning) return;
    if (GovParam(L"CpuGov", 1) == 0 || GovParam(L"CpuReport", 1) == 0) { HxLog("GOV: desactivado"); return; }
    KeInitializeEvent(&g_GovStop, NotificationEvent, FALSE);
    if (!g_PsAcDc)   (VOID)PoRegisterPowerSettingCallback(NULL, &kGuidAcDc, PowerSettingCb, NULL, &g_PsAcDc);
    if (!g_PsAhorro) (VOID)PoRegisterPowerSettingCallback(NULL, &kGuidAhorro, PowerSettingCb, NULL, &g_PsAhorro);
    HANDLE h; OBJECT_ATTRIBUTES oa;
    InitializeObjectAttributes(&oa, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
    if (!NT_SUCCESS(PsCreateSystemThread(&h, THREAD_ALL_ACCESS, &oa, NULL, NULL, GovThread, NULL))) return;
    if (NT_SUCCESS(ObReferenceObjectByHandle(h, THREAD_ALL_ACCESS, *PsThreadType, KernelMode, (PVOID *)&g_GovThread, NULL)))
        g_GovRunning = TRUE;
    ZwClose(h);
    if (GovParam(L"GpioScan", 0) && NT_SUCCESS(PsCreateSystemThread(&h, THREAD_ALL_ACCESS, &oa, NULL, NULL, GpioThread, NULL))) {
        if (!NT_SUCCESS(ObReferenceObjectByHandle(h, THREAD_ALL_ACCESS, *PsThreadType, KernelMode, (PVOID *)&g_GpioThread, NULL)))
            g_GpioThread = NULL;
        ZwClose(h);
    }
}

VOID CpuGovStop(VOID)
{
    if (!g_GovRunning) return;
    KeSetEvent(&g_GovStop, IO_NO_INCREMENT, FALSE);
    KeWaitForSingleObject(g_GovThread, Executive, KernelMode, FALSE, NULL);
    if (g_GpioThread) {   /* si se ha colgado leyendo una patilla no se espera más de 1 s */
        LARGE_INTEGER t1; t1.QuadPart = -10000000LL;
        if (KeWaitForSingleObject(g_GpioThread, Executive, KernelMode, FALSE, &t1) == STATUS_SUCCESS) ObDereferenceObject(g_GpioThread);
        g_GpioThread = NULL;
    }
    ObDereferenceObject(g_GovThread);
    g_GovThread = NULL;
    g_GovRunning = FALSE;
    if (g_PsAcDc)   { (VOID)PoUnregisterPowerSettingCallback(g_PsAcDc);   g_PsAcDc = NULL; }
    if (g_PsAhorro) { (VOID)PoUnregisterPowerSettingCallback(g_PsAhorro); g_PsAhorro = NULL; }
}
