/*
 * T500Pep — "Platform Extension Plug-in" (PEP) propio del Galaxy Tab A7 SM-T500 (SM6115).
 *
 * En Windows para ARM la gestión de energía del procesador (reposo de los núcleos y
 * velocidad) la hace un PEP del fabricante.  Para este chip no existe, así que los núcleos
 * nunca entran en reposo profundo y la velocidad la lleva el gobernador de T500Plataforma.
 *
 * FASE 1 (esta): solo OBSERVA.  Se registra en el gestor de energía (PoFx) con los manejadores
 * de dispositivos (DPM) y de procesadores (PPM) y apunta qué le pide Windows, sin aceptar nada:
 * devuelve FALSE ("no lo gestiono") a todo, así que Windows sigue como sin PEP.
 * El resultado va a C:\Windows\T500Pep.log (se escribe cuando el disco ya está disponible).
 *
 * Instalación: servicio de arranque (Start=0, Type=1) en el grupo "Boot Bus Extender" (en "Core Platform Extensions"
 * winload lo rechaza: 0xc0430007), sin dispositivo: el registro con PoFx se hace en DriverEntry, como la muestra de Microsoft.
 * Para desactivarlo desde la torre: Services\T500Pep\Start = 4 (o Parameters\Enable = 0).
 */
#include <ntddk.h>
#include <ntpoapi.h>
#include <pepfx.h>
#include <ntstrsafe.h>

DRIVER_INITIALIZE DriverEntry;
static KSTART_ROUTINE LogThread;

#define MAXN    0x100
#define MAXDEV  200
#define IDLEN   120

static volatile LONG g_DpmCount[MAXN];
static volatile LONG g_PpmCount[MAXN];
static volatile LONG g_AcpiCount[MAXN];
static volatile LONG g_DpmOther, g_PpmOther;
static volatile LONG g_DevN;
static WCHAR g_DevId[MAXDEV][IDLEN];
static ULONG g_DevVer[MAXDEV];
static PEP_KERNEL_INFORMATION g_Kernel;
static NTSTATUS g_RegStatus = STATUS_PENDING;
static LARGE_INTEGER g_T0;
static ULONG g_Modo = 1;
static ULONG g_HotC = 85;
/* Parameters\Log (0 = sin log, por defecto), PerfFbk (contador de rendimiento: 0 ninguno, 1 relativo por grupo
 * (el de antes), 2 relativo leído en cada núcleo, 3 instantáneo: MHz actuales), PerfDisc (1 = escalones discretos, 0 = rango continuo con PERF_SET). */
static ULONG g_Log = 0, g_PerfFbk = 0, g_PerfDisc = 1, g_PerfPark = 0;   /* PerfPark=1: el PEP dice que gestiona el aparcamiento de núcleos */
static volatile LONG g_ParkSel, g_ParkMask;
/* último valor pedido por Windows en cada notificación de velocidad (para el log) */
static volatile LONG g_LastSetState = -1, g_LastSetPerf = -1, g_LastMinPerf = -1, g_LastMaxPerf = -1, g_Constraints, g_PerfCheck;
static PUCHAR g_Tsens;

/* ---- Fase 2a: procesadores (Modo bit3 = 8, requiere también bit1 = 2) ----
 * Se aceptan \_SB.CPU0..7 y se ofrece UN estado de reposo: WFI (lo mismo que hace
 * Windows hoy sin PEP).  No ahorra nada todavía: sirve para validar el protocolo.
 * Después (2b) se añadirá el apagado del núcleo con PSCI CPU_SUSPEND. */
#define NCPU 8
typedef struct _CPUCTX { ULONG Index; POHANDLE Kernel; volatile LONG Idle; volatile LONG Exec; } CPUCTX;
static CPUCTX g_Cpu[NCPU];
static volatile LONG g_CpuAccepted;
static volatile LONG g_PpmUnhandled[MAXN];
static volatile LONG g_LpiCountIn = -1, g_LpiCountOut = -1;

/* ---- Fase 2b: estados LPI con entrada FFH = PSCI CPU_SUSPEND (Modo bit5 = 32) ----
 * Windows ejecuta él mismo la llamada PSCI (y guarda/restaura el contexto si el estado
 * lo pierde); el PEP solo describe los estados.  Datos de qcom,lpm-levels (DTB Android):
 *   cpu "wfi": psci-cpu-mode 1; cpu "pc": psci-cpu-mode 3 (is-reset), entrada 290 µs,
 *   salida 376 µs, residencia mínima 1182 µs.
 * power_state PSCI (formato original, como msm lpm-levels): bits 3:0 modo de núcleo,
 * bit 30 = power-down, bits 25:24 = nivel de afinidad.  0xFFFFFFFF = WFI (convención FFH).
 * Modo bit6 = 64: añadir el apagado del núcleo (core power collapse, 0x40000003). */
#define FFH_SPACE 0x7F

/* ---- Fase 2c: velocidad (Modo bit7 = 128) ----
 * qcom,cpufreq-hw: dominio 0 (Silver, CPU0-3) 0x0F521000, dominio 1 (Gold, CPU4-7) 0x0F523000.
 * Tabla LUT en +0x110 + 32*i (bits 31:30 fuente; si != 0, bits 7:0 = multiplicador de 19,2 MHz;
 * si 0, 300 MHz).  Escalón pedido en +0x920.  Los estados se dan a Windows de MAYOR a menor
 * (como _PSS): estado Windows k = escalón LUT N-1-k.  Con esto activo, poner CpuGov=0 en
 * HimaxSpiTouch para que no haya dos gobernadores. */
#define NDOM 2
#define NLUT 12
typedef struct _PDOM {
    PUCHAR Base; ULONG N; ULONG Mhz[NLUT];
    volatile LONG Sets; volatile LONG Last; volatile LONG Hist[NLUT];
    volatile LONG Req;   /* escalón pedido por Windows */
    volatile LONG Cap;   /* tope térmico */
} PDOM;
static PDOM g_Dom[NDOM];
static PEP_PROCESSOR_PERF_STATE g_PerfStates[NDOM][NLUT];
static volatile LONG g_PerfSetRange;

static VOID PerfInit(VOID)
{
    static const ULONGLONG phys[NDOM] = { 0x0F521000ULL, 0x0F523000ULL };
    for (ULONG d = 0; d < NDOM; d++) {
        PHYSICAL_ADDRESS pa; pa.QuadPart = (LONGLONG)phys[d];
        g_Dom[d].Base = (PUCHAR)MmMapIoSpaceEx(pa, 0x1000, PAGE_READWRITE | PAGE_NOCACHE);
        if (!g_Dom[d].Base) continue;
        ULONG last = 0xFFFFFFFF;
        for (ULONG i = 0; i < NLUT; i++) {
            ULONG f = READ_REGISTER_ULONG((volatile ULONG *)(g_Dom[d].Base + 0x110 + 32 * i));
            if (f == last) break;
            last = f;
            g_Dom[d].Mhz[i] = (f >> 30) ? (f & 0xFF) * 192 / 10 : 300;
            g_Dom[d].N = i + 1;
        }
        for (ULONG k = 0; k < g_Dom[d].N; k++) {
            ULONG mhz = g_Dom[d].Mhz[g_Dom[d].N - 1 - k];
            g_PerfStates[d][k].Performance = mhz;
            g_PerfStates[d][k].Frequency = mhz;
        }
        g_Dom[d].Last = (LONG)READ_REGISTER_ULONG((volatile ULONG *)(g_Dom[d].Base + 0x920));
        g_Dom[d].Req = g_Dom[d].Last;
        g_Dom[d].Cap = (LONG)g_Dom[d].N - 1;
    }
    PHYSICAL_ADDRESS tp; tp.QuadPart = 0x04411000LL;
    g_Tsens = (PUCHAR)MmMapIoSpaceEx(tp, 0x200, PAGE_READWRITE | PAGE_NOCACHE);
}
/* Contador de "rendimiento real" por grupo (Windows lo usa para decidir la velocidad):
 * se integra el tiempo (KeQueryPerformanceCounter) por la frecuencia actual del grupo.
 * Relativo: Actual/Nominal = MHz actuales / MHz máximos. */
typedef struct { volatile LONG Lock; ULONG64 LastQpc; ULONG64 Nominal; ULONG64 Actual; } FBK;
static FBK g_Fbk[NDOM];
static ULONG64 g_QpcHz;
static volatile LONG g_FbkReads;
static VOID FbkRead(ULONG d, ULONG64 *Nom, ULONG64 *Act)
{
    FBK *f = &g_Fbk[d]; PDOM *p = &g_Dom[d];
    while (InterlockedCompareExchange(&f->Lock, 1, 0)) YieldProcessor();
    ULONG64 now = (ULONG64)KeQueryPerformanceCounter(NULL).QuadPart;
    if (f->LastQpc && now > f->LastQpc && g_QpcHz && p->N) {
        ULONG64 dt = now - f->LastQpc;                     /* ticks de QPC */
        ULONG cur = ((ULONG)p->Last < p->N) ? p->Mhz[p->Last] : p->Mhz[p->N - 1];
        f->Nominal += dt * p->Mhz[p->N - 1];
        f->Actual  += dt * cur;
    }
    f->LastQpc = now;
    *Nom = f->Nominal; *Act = f->Actual;
    InterlockedExchange(&f->Lock, 0);
}
static ULONG CpuDom(CPUCTX *c) { return (c && c->Index >= 4) ? 1 : 0; }
static VOID PerfApply(PDOM *p)
{
    LONG lut = p->Req;
    if (lut > p->Cap) lut = p->Cap;
    if (lut < 0) lut = 0;
    if (p->Last == lut) return;
    WRITE_REGISTER_ULONG((volatile ULONG *)(p->Base + 0x920), (ULONG)lut);
    p->Last = lut;
}
static VOID PerfSetLut(ULONG d, ULONG lut)
{
    PDOM *p = &g_Dom[d];
    if (!p->Base || !p->N) return;
    if (lut >= p->N) lut = p->N - 1;
    InterlockedIncrement(&p->Sets);
    InterlockedIncrement(&p->Hist[lut]);
    p->Req = (LONG)lut;
    PerfApply(p);
}

/* ---- Temperatura (con la velocidad por PEP; sustituye a la de cpugov) ----
 * TSENS en 0x04411000, sensor n en +0xA0+4n (bits 11:0 décimas de °C con signo, bit 21 válido).
 * Sensores 6-9 Gold, 10-12 Silver.  Con la CPU >= CpuHotC (85 °C) el tope de los dos grupos
 * baja un escalón cada 2 s (mínimo el 4.º); por debajo de CpuHotC-10 vuelve a subir.
 * Se publica en Services\T500Pep\Parameters: TempCpu, TempMax, TempCpuPico (décimas de °C). */
static WCHAR g_ParamPath[260];
static volatile LONG g_TempCpu = -1000, g_TempMax = -1000, g_TempPeak = -1000, g_ThermCuts;
static BOOLEAN ReadTemp(ULONG n, LONG *Dc)
{
    for (ULONG t = 0; t < 3; t++) {
        ULONG v = READ_REGISTER_ULONG((volatile ULONG *)(g_Tsens + 0xA0 + 4 * n));
        if (v & (1u << 21)) { LONG x = (LONG)(v & 0xFFF); if (x & 0x800) x |= ~0xFFF; *Dc = x; return TRUE; }
    }
    return FALSE;
}
static VOID SetParam(PCWSTR Name, LONG Value)
{
    UNICODE_STRING path, name; OBJECT_ATTRIBUTES oa; HANDLE k;
    RtlInitUnicodeString(&path, g_ParamPath); RtlInitUnicodeString(&name, Name);
    InitializeObjectAttributes(&oa, &path, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (NT_SUCCESS(ZwCreateKey(&k, KEY_SET_VALUE, &oa, 0, NULL, 0, NULL))) {
        (VOID)ZwSetValueKey(k, &name, 0, REG_DWORD, &Value, sizeof(Value));
        ZwClose(k);
    }
}
static VOID ThermThread(PVOID Ctx)
{
    LONG hot = (LONG)(ULONG_PTR)Ctx * 10;
    ULONG tick = 0;
    LARGE_INTEGER d; d.QuadPart = -10000000;   /* 1 s */
    for (;;) {
        KeDelayExecutionThread(KernelMode, FALSE, &d);
        LONG tmax = -1000, tcpu = -1000, t;
        for (ULONG n = 0; n < 16; n++) {
            if (!ReadTemp(n, &t)) continue;
            if (t > tmax) tmax = t;
            if (n >= 6 && n <= 12 && t > tcpu) tcpu = t;
        }
        g_TempCpu = tcpu; g_TempMax = tmax;
        if (tcpu > g_TempPeak) g_TempPeak = tcpu;
        ++tick;
        for (ULONG i = 0; i < NDOM; i++) {
            PDOM *p = &g_Dom[i];
            if (!p->N) continue;
            if (tcpu >= hot) {
                if ((tick % 2) == 0 && p->Cap > 3) { p->Cap--; InterlockedIncrement(&g_ThermCuts); PerfApply(p); }
            } else if (tcpu < hot - 100 && p->Cap < (LONG)p->N - 1) {
                if ((tick % 2) == 0) { p->Cap++; PerfApply(p); }
            }
        }
        if (g_Log && (tick % 5) == 0) { SetParam(L"TempCpu", tcpu); SetParam(L"TempMax", tmax); SetParam(L"TempCpuPico", g_TempPeak); }
    }
}
static WCHAR g_NameWfi[] = L"WFI";
static WCHAR g_NamePc[]  = L"Core PC";
static VOID LpiFfh(PEP_PPM_LPI_REGISTER *r, ULONG64 v)
{
    RtlZeroMemory(r, sizeof(*r));
    r->AddressSpaceID = FFH_SPACE;
    r->BitWidth = 64;
    r->Address.QuadPart = (LONGLONG)v;
}

/* "\_SB.CPUn" -> n, o -1 */
static LONG CpuIndex(PCUNICODE_STRING Id)
{
    static const WCHAR pre[] = L"\\_SB.CPU";
    ULONG n = Id && Id->Buffer ? Id->Length / sizeof(WCHAR) : 0;
    if (n != 9) return -1;
    if (RtlCompareMemory(Id->Buffer, pre, 8 * sizeof(WCHAR)) != 8 * sizeof(WCHAR)) return -1;
    WCHAR c = Id->Buffer[8];
    if (c < L'0' || c > L'7') return -1;
    return c - L'0';
}

static volatile LONG g_SaveLock;
static VOID SaveDeviceId(PCUNICODE_STRING Id, ULONG Ver)
{
    if (!Id || !Id->Buffer) return;
    ULONG n = Id->Length / sizeof(WCHAR);
    if (n >= IDLEN) n = IDLEN - 1;
    /* Los volúmenes (STORAGE\Volume) son decenas y no interesan: solo se cuentan. */
    static const WCHAR vol[] = L"STORAGE\\Volume";
    if (n >= 14 && RtlCompareMemory(Id->Buffer, vol, 14 * sizeof(WCHAR)) == 14 * sizeof(WCHAR)) return;
    while (InterlockedCompareExchange(&g_SaveLock, 1, 0)) { }
    LONG cnt = g_DevN; if (cnt > MAXDEV) cnt = MAXDEV;
    for (LONG k = 0; k < cnt; k++) {                     /* sin repetidos */
        if (wcslen(g_DevId[k]) == n && RtlCompareMemory(g_DevId[k], Id->Buffer, n * sizeof(WCHAR)) == n * sizeof(WCHAR)) {
            InterlockedExchange(&g_SaveLock, 0); return;
        }
    }
    LONG i = g_DevN++;
    if (i < MAXDEV) {
        RtlCopyMemory(g_DevId[i], Id->Buffer, n * sizeof(WCHAR));
        g_DevId[i][n] = 0;
        g_DevVer[i] = Ver;
    }
    InterlockedExchange(&g_SaveLock, 0);
}

/* Dispositivos: Windows pregunta por cada dispositivo con PEP_DPM_PREPARE_DEVICE (1).
 * Esa notificación es OBLIGATORIA: hay que devolver TRUE ("la he procesado") y decir que no
 * se acepta con DeviceAccepted = FALSE.  Devolver FALSE provoca INTERNAL_POWER_ERROR 0x605
 * (parámetro 2 = id de la notificación).  Lo mismo con ABANDON (2) y REGISTER (3). */
static BOOLEAN PepDpmNotify(ULONG Notification, PVOID Data)
{
    if (Notification < MAXN) InterlockedIncrement(&g_DpmCount[Notification]); else InterlockedIncrement(&g_DpmOther);
    if (!Data) return FALSE;
    switch (Notification) {
    case PEP_DPM_PREPARE_DEVICE: {
        PPEP_PREPARE_DEVICE r = (PPEP_PREPARE_DEVICE)Data;
        if (KeGetCurrentIrql() <= DISPATCH_LEVEL) SaveDeviceId(r->DeviceId, 1);
        r->DeviceAccepted = ((g_Modo & 10) == 10 && CpuIndex(r->DeviceId) >= 0) ? TRUE : FALSE;
        return TRUE;
    }
    case PEP_DPM_ABANDON_DEVICE: {
        PPEP_ABANDON_DEVICE a = (PPEP_ABANDON_DEVICE)Data;
        a->DeviceAccepted = ((g_Modo & 10) == 10 && CpuIndex(a->DeviceId) >= 0) ? TRUE : FALSE;
        return TRUE;
    }
    case PEP_DPM_REGISTER_DEVICE: {
        PPEP_REGISTER_DEVICE_V2 r = (PPEP_REGISTER_DEVICE_V2)Data;
        LONG c = ((g_Modo & 10) == 10) ? CpuIndex(r->DeviceId) : -1;
        if (c >= 0) {
            g_Cpu[c].Index = (ULONG)c;
            g_Cpu[c].Kernel = r->KernelHandle;
            r->DeviceHandle = (PEPHANDLE)&g_Cpu[c];
            r->DeviceAccepted = PepDeviceAccepted;
            InterlockedIncrement(&g_CpuAccepted);
        } else {
            r->DeviceAccepted = PepDeviceNotAccepted;
        }
        return TRUE;
    }
    default:
        return FALSE;   /* el resto solo llega para dispositivos aceptados */
    }
}

/* Procesadores (solo si se aceptaron arriba). */
static BOOLEAN PepPpmNotify(PEPHANDLE Handle, ULONG Notification, PVOID Data)
{
    if (Notification < MAXN) InterlockedIncrement(&g_PpmCount[Notification]); else InterlockedIncrement(&g_PpmOther);
    CPUCTX *cpu = (CPUCTX *)Handle;
    switch (Notification) {
    case PEP_NOTIFY_PPM_QUERY_CAPABILITIES: {
        PPEP_PPM_QUERY_CAPABILITIES q = (PPEP_PPM_QUERY_CAPABILITIES)Data;
        q->FeedbackCounterCount = ((g_Modo & 128) && g_PerfFbk && g_Dom[CpuDom(cpu)].N) ? 1 : 0;
        q->IdleStateCount = (g_Modo & 32) ? 0 : 1;   /* modo LPI: los estados van por LPI_PROCESSOR_STATES */
        {
            ULONG d = CpuDom(cpu);
            BOOLEAN perf = (g_Modo & 128) && g_Dom[d].Base && g_Dom[d].N;
            q->PerformanceStatesSupported = perf;    /* sin bit7 la velocidad la lleva cpugov */
            q->DiscretePerformanceStateCount = (perf && g_PerfDisc) ? (UCHAR)g_Dom[d].N : 0;
        }
        q->ParkingSupported = (g_PerfPark && (g_Modo & 128)) ? TRUE : FALSE;
        return TRUE;
    }
    case PEP_NOTIFY_PPM_QUERY_IDLE_STATES_V2: {
        PPEP_PPM_QUERY_IDLE_STATES_V2 q = (PPEP_PPM_QUERY_IDLE_STATES_V2)Data;
        if (q->Count < 1) return TRUE;
        RtlZeroMemory(&q->IdleStates[0], sizeof(q->IdleStates[0]));
        q->IdleStates[0].Interruptible = 1;
        q->IdleStates[0].CacheCoherent = 1;
        q->IdleStates[0].ThreadContextRetained = 1;
        q->IdleStates[0].CStateType = 0;          /* 0 = estado propio del PEP: con 1 (C1 ACPI) Windows hace el WFI él solo y no llama a IDLE_EXECUTE */
        q->IdleStates[0].Latency = 1;             /* µs */
        q->IdleStates[0].BreakEvenDuration = 1;
        return TRUE;
    }
    case PEP_NOTIFY_PPM_QUERY_PERF_CAPABILITIES: {
        PPEP_PPM_QUERY_PERF_CAPABILITIES q = (PPEP_PPM_QUERY_PERF_CAPABILITIES)Data;
        PDOM *p = &g_Dom[CpuDom(cpu)];
        if (!p->N) return FALSE;
        q->HighestPerformance = p->Mhz[p->N - 1];
        q->NominalPerformance = p->Mhz[p->N - 1];
        q->LowestNonlinearPerformance = p->Mhz[0];
        q->LowestPerformance = p->Mhz[0];
        q->DomainId = CpuDom(cpu);
        q->DomainMembers = 4;
        return TRUE;
    }
    case PEP_NOTIFY_PPM_QUERY_DISCRETE_PERF_STATES: {
        PPEP_PPM_QUERY_DISCRETE_PERF_STATES q = (PPEP_PPM_QUERY_DISCRETE_PERF_STATES)Data;
        ULONG d = CpuDom(cpu);
        ULONG n = g_Dom[d].N;
        if (!n || !q->States) return FALSE;
        if (q->Count < n) n = q->Count;
        RtlCopyMemory(q->States, g_PerfStates[d], n * sizeof(PEP_PROCESSOR_PERF_STATE));
        q->Count = n;
        return TRUE;
    }
    case PEP_NOTIFY_PPM_QUERY_DOMAIN_INFO: {
        PPEP_PPM_QUERY_DOMAIN_INFO q = (PPEP_PPM_QUERY_DOMAIN_INFO)Data;
        q->CoordinationType = 0xFD;            /* SW_ANY: cualquier núcleo fija la velocidad del grupo */
        q->IdleProcessorsDiscounted = TRUE;
        q->SchedulerDirectedTransitionsSupported = FALSE;
        q->WorstCaseTransitionLatency = 100;   /* µs */
        q->WorstCaseTransitionOverhead = 10;
        return TRUE;
    }
    case PEP_NOTIFY_PPM_PERF_CONSTRAINTS: {
        PPEP_PPM_PERF_CONSTRAINTS q = (PPEP_PPM_PERF_CONSTRAINTS)Data;
        PDOM *p = &g_Dom[CpuDom(cpu)];
        q->GuaranteedPerformanceLimit = p->N ? p->Mhz[p->N - 1] : 0;
        q->LimitReasons = 0;
        InterlockedIncrement(&g_Constraints);
        return TRUE;
    }
    case PEP_NOTIFY_PPM_PERF_SET_STATE: {
        PPEP_PPM_PERF_SET_STATE q = (PPEP_PPM_PERF_SET_STATE)Data;
        ULONG d = CpuDom(cpu);
        ULONG n = g_Dom[d].N;
        if (!n) return FALSE;
        ULONG k = q->DesiredPerformanceState;
        InterlockedExchange(&g_LastSetState, (LONG)k);
        if (k >= n) k = n - 1;
        PerfSetLut(d, n - 1 - k);
        return TRUE;
    }
    case PEP_NOTIFY_PPM_PERF_SET: {
        PPEP_PPM_PERF_SET q = (PPEP_PPM_PERF_SET)Data;
        ULONG d = CpuDom(cpu);
        PDOM *p = &g_Dom[d];
        if (!p->N) return FALSE;
        InterlockedIncrement(&g_PerfSetRange);
        InterlockedExchange(&g_LastSetPerf, (LONG)q->DesiredPerformance);
        InterlockedExchange(&g_LastMinPerf, (LONG)q->MinimumPerformance);
        InterlockedExchange(&g_LastMaxPerf, (LONG)q->MaximumPerformance);
        ULONG lut = p->N - 1;
        for (ULONG i = 0; i < p->N; i++) if (p->Mhz[i] >= q->DesiredPerformance) { lut = i; break; }
        PerfSetLut(d, lut);
        return TRUE;
    }
    case PEP_NOTIFY_PPM_QUERY_FEEDBACK_COUNTERS: {
        PPEP_PPM_QUERY_FEEDBACK_COUNTERS q = (PPEP_PPM_QUERY_FEEDBACK_COUNTERS)Data;
        if (q->Count < 1) return TRUE;
        RtlZeroMemory(&q->Counters[0], sizeof(q->Counters[0]));
        q->Counters[0].Affinitized = (g_PerfFbk == 2) ? 1 : 0;
        q->Counters[0].Type = (g_PerfFbk == 3) ? PROCESSOR_FEEDBACK_TYPE_INSTANTANEOUS : PROCESSOR_FEEDBACK_TYPE_RELATIVE;
        q->Counters[0].Counter = PROCESSOR_FEEDBACK_COUNTER_FREQUENCY;
        q->Counters[0].DiscountIdle = 0;
        { PDOM *p = &g_Dom[CpuDom(cpu)]; q->Counters[0].NominalRate = p->N ? p->Mhz[p->N - 1] : 0; }
        q->Count = 1;
        return TRUE;
    }
    case PEP_NOTIFY_PPM_FEEDBACK_READ: {
        PPEP_PPM_FEEDBACK_READ q = (PPEP_PPM_FEEDBACK_READ)Data;
        ULONG64 nom, act;
        InterlockedIncrement(&g_FbkReads);
        if (g_PerfFbk == 3) {   /* instantáneo: MHz actuales del grupo */
            PDOM *p = &g_Dom[CpuDom(cpu)];
            q->InstantaneousValue = (p->N && (ULONG)p->Last < p->N) ? p->Mhz[p->Last] : 0;
            return TRUE;
        }
        FbkRead(CpuDom(cpu), &nom, &act);
        q->NominalCount = nom;
        q->ActualCount = act;
        return TRUE;
    }
    case 0x2C:   /* PEP_NOTIFY_PPM_QUERY_PERF_EPP_SUPPORT: sin preferencia energía/rendimiento */
        *(BOOLEAN *)Data = FALSE;
        return TRUE;
    case 0x2F:   /* PEP_NOTIFY_PPM_QUERY_AUTONOMOUS_SUPPORT: el hardware no decide solo la velocidad */
        *(UCHAR *)Data = 0;   /* PROCESSOR_AUTONOMOUS_CAPABILITY_UNSUPPORTED */
        return TRUE;
    case PEP_NOTIFY_PPM_PARK_SELECTION_V2: {
        /* Se acepta lo que propone Windows: la preferencia del PEP = la del sistema. */
        PPEP_PPM_PARK_SELECTION_V2 q = (PPEP_PPM_PARK_SELECTION_V2)Data;
        InterlockedIncrement(&g_ParkSel);
        for (ULONG i = 0; q->Processors && i < q->Count; i++) q->Processors[i].PepPreference = q->Processors[i].PoPreference;
        return TRUE;
    }
    case PEP_NOTIFY_PPM_PARK_SELECTION: {
        PPEP_PPM_PARK_SELECTION q = (PPEP_PPM_PARK_SELECTION)Data;
        InterlockedIncrement(&g_ParkSel);
        for (ULONG i = 0; q->Processors && i < q->Count; i++) q->Processors[i].PepPreference = q->Processors[i].PoPreference;
        return TRUE;
    }
    case PEP_NOTIFY_PPM_PARK_MASK:
        InterlockedIncrement(&g_ParkMask);
        return TRUE;
    case PEP_NOTIFY_PPM_PERF_CHECK_COMPLETE:
        InterlockedIncrement(&g_PerfCheck);
        return TRUE;
    case PEP_NOTIFY_PPM_LPI_PROCESSOR_STATES: {
        PPEP_PPM_LPI_PROCESSOR_STATES q = (PPEP_PPM_LPI_PROCESSOR_STATES)Data;
        ULONG want = (g_Modo & 64) ? 2 : 1;
        InterlockedExchange(&g_LpiCountIn, (LONG)q->Count);
        if (q->Count < want) { q->Count = want; InterlockedExchange(&g_LpiCountOut, (LONG)want); return TRUE; }
        RtlZeroMemory(&q->LpiStates[0], want * sizeof(q->LpiStates[0]));
        q->LpiStates[0].MinResidency = 1;
        q->LpiStates[0].WakeupLatency = 1;
        q->LpiStates[0].Flags.Enabled = 1;
        LpiFfh(&q->LpiStates[0].EntryMethod, 0xFFFFFFFF);
        q->LpiStates[0].StateName = g_NameWfi;
        if (want > 1) {
            q->LpiStates[1].MinResidency = 1182;
            q->LpiStates[1].WakeupLatency = 290 + 376;
            q->LpiStates[1].Flags.Enabled = 1;
            q->LpiStates[1].ArchContextFlags.Arm.CoreContextLost = 1;
            LpiFfh(&q->LpiStates[1].EntryMethod, 0x40000003);
            q->LpiStates[1].StateName = g_NamePc;
        }
        q->Count = want;
        InterlockedExchange(&g_LpiCountOut, (LONG)want);
        return TRUE;
    }
    case PEP_NOTIFY_PPM_LPI_COORDINATED_STATES:
        ((PPEP_PPM_LPI_COORDINATED_STATES)Data)->Count = 0;
        return TRUE;
    case PEP_NOTIFY_PPM_LPI_PRE_EXECUTE:
        ((PPEP_PPM_LPI_PRE_EXECUTE)Data)->Status = STATUS_SUCCESS;
        return TRUE;
    case PEP_NOTIFY_PPM_LPI_COMPLETE:
        return TRUE;
    case PEP_NOTIFY_PPM_QUERY_PLATFORM_STATES:
        ((PPEP_PPM_QUERY_PLATFORM_STATES)Data)->PlatformStateCount = 0;
        return TRUE;
    case PEP_NOTIFY_PPM_QUERY_COORDINATED_STATES:
        ((PPEP_PPM_QUERY_COORDINATED_STATES)Data)->Count = 0;
        return TRUE;
    case PEP_NOTIFY_PPM_TEST_IDLE_STATE:
        ((PPEP_PPM_TEST_IDLE_STATE)Data)->VetoReason = 0;
        return TRUE;
    case PEP_NOTIFY_PPM_QUERY_VETO_REASONS: {
        PPEP_PPM_QUERY_VETO_REASONS v = (PPEP_PPM_QUERY_VETO_REASONS)Data;
        v->VetoReasonCount = 0;
        return TRUE;
    }
    case PEP_NOTIFY_PPM_IDLE_PRE_EXECUTE:
        return TRUE;
    case PEP_NOTIFY_PPM_IDLE_EXECUTE: {
        /* Llamado con interrupciones enmascaradas: WFI despierta igualmente al llegar una. */
        PPEP_PPM_IDLE_EXECUTE_V2 e = (PPEP_PPM_IDLE_EXECUTE_V2)Data;
        if (cpu) InterlockedIncrement(&cpu->Exec);
        __dsb(_ARM64_BARRIER_SY);
        __wfi();
        e->Status = STATUS_SUCCESS;
        return TRUE;
    }
    case PEP_NOTIFY_PPM_IDLE_COMPLETE:
        return TRUE;
    case PEP_NOTIFY_PPM_IS_PROCESSOR_HALTED:
        ((PPEP_PPM_IS_PROCESSOR_HALTED)Data)->Halted = FALSE;
        return TRUE;
    case PEP_NOTIFY_PPM_INITIATE_WAKE:
        ((PPEP_PPM_INITIATE_WAKE)Data)->NeedInterruptForCompletion = TRUE;
        return TRUE;
    case PEP_NOTIFY_PPM_LPI_SUPPORTED:
        /* TRUE: usar los estados de este PEP en vez de _LPI del ACPI (el DSDT no tiene _LPI).
         * Con FALSE Windows aceptaba los procesadores pero nunca llamaba a IDLE_EXECUTE. */
        ((PPEP_PPM_LPI_SUPPORTED)Data)->OverrideLpiStates = (g_Modo & 16) ? FALSE : TRUE;
        return TRUE;
    default:
        if (Notification < MAXN) InterlockedIncrement(&g_PpmUnhandled[Notification]);
        return FALSE;
    }
}

static BOOLEAN PepAcpiNotify(ULONG Notification, PVOID Data)
{
    if (Notification < MAXN) InterlockedIncrement(&g_AcpiCount[Notification]);
    if (!Data) return FALSE;
    if (Notification == PEP_NOTIFY_ACPI_PREPARE_DEVICE) { ((PPEP_ACPI_PREPARE_DEVICE)Data)->DeviceAccepted = FALSE; return TRUE; }
    if (Notification == PEP_NOTIFY_ACPI_ABANDON_DEVICE) { ((PPEP_ACPI_ABANDON_DEVICE)Data)->DeviceAccepted = FALSE; return TRUE; }
    return FALSE;
}

/* ---------- log ---------- */
static HANDLE OpenLog(VOID)
{
    UNICODE_STRING name = RTL_CONSTANT_STRING(L"\\SystemRoot\\T500Pep.log");
    OBJECT_ATTRIBUTES oa; IO_STATUS_BLOCK io; HANDLE h = NULL;
    InitializeObjectAttributes(&oa, &name, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    NTSTATUS s = ZwCreateFile(&h, FILE_APPEND_DATA | SYNCHRONIZE, &oa, &io, NULL, FILE_ATTRIBUTE_NORMAL,
                              FILE_SHARE_READ, FILE_OVERWRITE_IF, FILE_SYNCHRONOUS_IO_NONALERT, NULL, 0);
    return NT_SUCCESS(s) ? h : NULL;
}

static VOID W(HANDLE h, PCSTR Fmt, ...)
{
    char buf[512]; va_list ap; IO_STATUS_BLOCK io; size_t len = 0;
    va_start(ap, Fmt);
    if (NT_SUCCESS(RtlStringCbVPrintfA(buf, sizeof(buf) - 2, Fmt, ap)) &&
        NT_SUCCESS(RtlStringCbLengthA(buf, sizeof(buf), &len))) {
        buf[len++] = '\r'; buf[len++] = '\n';
        (VOID)ZwWriteFile(h, NULL, NULL, NULL, &io, buf, (ULONG)len, NULL, NULL);
    }
    va_end(ap);
}

static VOID Dump(HANDLE h, ULONG Pass)
{
    LARGE_INTEGER now; KeQuerySystemTime(&now);
    W(h, "=== T500Pep fase 2c — volcado %u, %I64d s desde el arranque del driver ===",
      Pass, (now.QuadPart - g_T0.QuadPart) / 10000000);
    W(h, "PoFxRegisterPlugin = %08X  (Modo=%u)", g_RegStatus, g_Modo);
    for (ULONG i = 0; i < MAXN; i++) if (g_DpmCount[i])  W(h, "DPM  notificacion %3u (0x%02X): %d veces", i, i, g_DpmCount[i]);
    for (ULONG i = 0; i < MAXN; i++) if (g_PpmCount[i])  W(h, "PPM  notificacion %3u (0x%02X): %d veces", i, i, g_PpmCount[i]);
    for (ULONG i = 0; i < MAXN; i++) if (g_AcpiCount[i]) W(h, "ACPI notificacion %3u (0x%02X): %d veces", i, i, g_AcpiCount[i]);
    for (ULONG i = 0; i < MAXN; i++) if (g_PpmUnhandled[i]) W(h, "PPM  sin gestionar %u (0x%02X): %d veces", i, i, g_PpmUnhandled[i]);
    W(h, "Procesadores aceptados: %d", g_CpuAccepted);
    for (ULONG d = 0; d < NDOM; d++) {
        PDOM *p = &g_Dom[d];
        W(h, "Velocidad dominio %u: %u escalones %u-%u MHz, cambios pedidos %d, actual %u MHz (PERF_SET por rango: %d)",
          d, p->N, p->N ? p->Mhz[0] : 0, p->N ? p->Mhz[p->N - 1] : 0, p->Sets,
          (p->N && (ULONG)p->Last < p->N) ? p->Mhz[p->Last] : 0, g_PerfSetRange);
        for (ULONG i = 0; i < p->N; i++) if (p->Hist[i]) W(h, "    %4u MHz: %d veces", p->Mhz[i], p->Hist[i]);
    }
    W(h, "Lecturas del contador de rendimiento (FEEDBACK_READ): %d  (PerfFbk=%u PerfDisc=%u)", g_FbkReads, g_PerfFbk, g_PerfDisc);
    W(h, "Aparcamiento: PerfPark=%u, PARK_SELECTION %d, PARK_MASK %d", g_PerfPark, g_ParkSel, g_ParkMask);
    W(h, "PERF_CONSTRAINTS: %d  PERF_CHECK_COMPLETE: %d  último PERF_SET_STATE: %d  último PERF_SET: deseado %d (min %d, max %d)",
      g_Constraints, g_PerfCheck, g_LastSetState, g_LastSetPerf, g_LastMinPerf, g_LastMaxPerf);
    if (g_Tsens) W(h, "Temperatura CPU %ld.%ld C (pico %ld.%ld C), máxima de todos los sensores %ld.%ld C, recortes térmicos %d, topes %u/%u MHz",
        g_TempCpu / 10, g_TempCpu % 10, g_TempPeak / 10, g_TempPeak % 10, g_TempMax / 10, g_TempMax % 10, g_ThermCuts,
        g_Dom[0].N ? g_Dom[0].Mhz[g_Dom[0].Cap] : 0, g_Dom[1].N ? g_Dom[1].Mhz[g_Dom[1].Cap] : 0);
    W(h, "LPI_PROCESSOR_STATES: Count de entrada %d, estados devueltos %d", g_LpiCountIn, g_LpiCountOut);
    for (ULONG i = 0; i < NCPU; i++) if (g_Cpu[i].Kernel) W(h, "  CPU%u: reposos WFI ejecutados %d", i, g_Cpu[i].Exec);
    if (g_DpmOther || g_PpmOther) W(h, "otras: DPM %d, PPM %d", g_DpmOther, g_PpmOther);
    LONG n = g_DevN; if (n > MAXDEV) n = MAXDEV;
    W(h, "Dispositivos distintos ofrecidos al PEP (PEP_DPM_PREPARE_DEVICE, sin volúmenes): %d", g_DevN);
    for (LONG i = 0; i < n; i++) W(h, "  %2d: %ws", i, g_DevId[i]);
    W(h, "DPM_REGISTER_DEVICE=%u PPM_QUERY_CAPABILITIES=%u PPM_QUERY_IDLE_STATES_V2=%u PPM_IDLE_EXECUTE=%u PPM_PERF_SET=%u",
      PEP_DPM_REGISTER_DEVICE, PEP_NOTIFY_PPM_QUERY_CAPABILITIES, PEP_NOTIFY_PPM_QUERY_IDLE_STATES_V2,
      PEP_NOTIFY_PPM_IDLE_EXECUTE, PEP_NOTIFY_PPM_PERF_SET);
}

static VOID LogThread(PVOID Ctx)
{
    UNREFERENCED_PARAMETER(Ctx);
    LARGE_INTEGER d;
    /* Esperar a que el disco esté disponible (el driver arranca antes que el sistema de archivos). */
    for (ULONG pass = 0; pass < 40; ) {
        d.QuadPart = -(LONGLONG)(pass == 0 ? 5 : 30) * 10000000;
        KeDelayExecutionThread(KernelMode, FALSE, &d);
        HANDLE h = OpenLog();
        if (!h) continue;          /* todavía no: reintentar */
        Dump(h, pass++);
        ZwClose(h);
    }
    PsTerminateSystemThread(STATUS_SUCCESS);
}

/* Parameters\Modo: bit0 = interfaz de dispositivos (DPM), bit1 = procesadores (PPM),
 * bit2 = ACPI, bit3 = ACEPTAR los procesadores (fase 2c; usar Modo=11 = 1+2+8).  Por defecto 1 (solo DPM): con PPM+ACPI registrados y sin aceptar nada,
 * Windows paraba con INTERNAL_POWER_ERROR (0xA0). */
static ULONG ReadEnable(PUNICODE_STRING RegPath)
{
    ULONG en = 1;
    WCHAR path[260];
    if (!NT_SUCCESS(RtlStringCbPrintfW(path, sizeof(path), L"%wZ\\Parameters", RegPath))) return en;
    (VOID)RtlStringCbCopyW(g_ParamPath, sizeof(g_ParamPath), path);
    RTL_QUERY_REGISTRY_TABLE q[8];
    RtlZeroMemory(q, sizeof(q));
    ULONG def = 1;
    q[1].Flags = RTL_QUERY_REGISTRY_DIRECT | RTL_QUERY_REGISTRY_TYPECHECK;
    q[1].Name = L"Modo"; q[1].EntryContext = &g_Modo;
    q[1].DefaultType = (REG_DWORD << RTL_QUERY_REGISTRY_TYPECHECK_SHIFT) | REG_DWORD;
    q[1].DefaultData = &def; q[1].DefaultLength = sizeof(ULONG);
    static ULONG defHot = 85;
    q[2].Flags = RTL_QUERY_REGISTRY_DIRECT | RTL_QUERY_REGISTRY_TYPECHECK;
    q[2].Name = L"CpuHotC"; q[2].EntryContext = &g_HotC;
    q[2].DefaultType = (REG_DWORD << RTL_QUERY_REGISTRY_TYPECHECK_SHIFT) | REG_DWORD;
    q[2].DefaultData = &defHot; q[2].DefaultLength = sizeof(ULONG);
    static ULONG def0 = 0, def1 = 1;
    PCWSTR nm[4] = { L"Log", L"PerfFbk", L"PerfDisc", L"PerfPark" };
    PULONG vv[4] = { &g_Log, &g_PerfFbk, &g_PerfDisc, &g_PerfPark };
    PULONG dd[4] = { &def0, &def0, &def1, &def0 };
    for (ULONG i = 0; i < 4; i++) {
        q[3 + i].Flags = RTL_QUERY_REGISTRY_DIRECT | RTL_QUERY_REGISTRY_TYPECHECK;
        q[3 + i].Name = (PWSTR)nm[i]; q[3 + i].EntryContext = vv[i];
        q[3 + i].DefaultType = (REG_DWORD << RTL_QUERY_REGISTRY_TYPECHECK_SHIFT) | REG_DWORD;
        q[3 + i].DefaultData = dd[i]; q[3 + i].DefaultLength = sizeof(ULONG);
    }
    q[0].Flags = RTL_QUERY_REGISTRY_DIRECT | RTL_QUERY_REGISTRY_TYPECHECK;
    q[0].Name = L"Enable"; q[0].EntryContext = &en;
    q[0].DefaultType = (REG_DWORD << RTL_QUERY_REGISTRY_TYPECHECK_SHIFT) | REG_DWORD;
    q[0].DefaultData = &def; q[0].DefaultLength = sizeof(ULONG);
    (VOID)RtlQueryRegistryValues(RTL_REGISTRY_ABSOLUTE, path, q, NULL, NULL);
    return en;
}

NTSTATUS DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath)
{
    UNREFERENCED_PARAMETER(DriverObject);
    KeQuerySystemTime(&g_T0);
    if (ReadEnable(RegistryPath) == 0) return STATUS_SUCCESS;   /* desactivado: no hace nada */

    PEP_INFORMATION info;
    RtlZeroMemory(&info, sizeof(info));
    info.Version = PEP_INFORMATION_VERSION;
    info.Size = sizeof(info);
    if (g_Modo & 1) info.AcceptDeviceNotification = PepDpmNotify;
    if (g_Modo & 2) info.AcceptProcessorNotification = PepPpmNotify;
    if (g_Modo & 4) info.AcceptAcpiNotification = PepAcpiNotify;
    RtlZeroMemory(&g_Kernel, sizeof(g_Kernel));
    g_Kernel.Version = PEP_KERNEL_INFORMATION_V3;
    g_Kernel.Size = sizeof(g_Kernel);
    if (g_Modo & 128) {
        LARGE_INTEGER fq; (VOID)KeQueryPerformanceCounter(&fq); g_QpcHz = (ULONG64)fq.QuadPart;
        PerfInit();
    }
    g_RegStatus = PoFxRegisterPlugin(&info, &g_Kernel);

    HANDLE t; OBJECT_ATTRIBUTES oa;
    InitializeObjectAttributes(&oa, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
    if (g_Log && NT_SUCCESS(PsCreateSystemThread(&t, THREAD_ALL_ACCESS, &oa, NULL, NULL, LogThread, NULL))) ZwClose(t);
    if ((g_Modo & 128) && g_Tsens &&
        NT_SUCCESS(PsCreateSystemThread(&t, THREAD_ALL_ACCESS, &oa, NULL, NULL, ThermThread, (PVOID)(ULONG_PTR)g_HotC))) ZwClose(t);
    return STATUS_SUCCESS;   /* el driver se queda cargado (sin DriverUnload) */
}
