/*
 * HalExtT500Timer: extensión del HAL del SM-T500 (SM6115) que registra el QTimer del SoC
 * (temporizador de memoria "arm,armv7-timer-mem", frame 0 en 0x0F121000, 19,2 MHz, SPI 8 = GSIV 40)
 * como temporizador SIEMPRE ENCENDIDO.  Es el papel que hace en Linux de broadcast timer: el
 * temporizador genérico de cada núcleo se para cuando el núcleo se apaga (power collapse) y Windows
 * necesita otro que le despierte.
 *
 * Se compila con la WDK (nthalext.h + halextlib.lib) en .github/workflows/build-halext.yml.
 * La UEFI (uefi/tools/csrt-t500.py, halext=si) publica el grupo CSRT VEN_SMTA&DEV_0001 con un descriptor
 * de tipo propio 0x7F00: el HAL no lo conoce (con el tipo 2 estándar Windows se colgaba) y solo lo lee
 * esta extensión.
 */
#include <ntddk.h>
#include <nthalext.h>

#define T500_RD_TYPE_QTIMER     0x7F00
#define T500_RD_SUBTYPE_QTIMER  0x0000

#ifndef TIMER_ALWAYS_ON
#define TIMER_ALWAYS_ON 0x00008000      /* NtHalExts: "8061 sets TIMER_ALWAYS_ON (0x8000)" */
#endif

/* Registros de un frame del temporizador de memoria (ARM ARM, "CNTBaseN") */
#define CNTPCT_LO   0x00
#define CNTPCT_HI   0x04
#define CNTP_CVAL_LO 0x20
#define CNTP_CVAL_HI 0x24
#define CNTP_CTL    0x2C
#define CTL_ENABLE  0x1
#define CTL_IMASK   0x2

/* Marco de control (CNTCTLBase), para dar acceso al frame 0 */
#define QTIMER_CTL_BASE 0x0F120000ull
#define CNTACR(n)   (0x40 + 4 * (n))
#define CNTACR_TODO 0x3F                 /* RPCT RVCT RFRQ RVOFF RWVT RWPT */

#pragma pack(push, 1)
typedef struct _T500_QTIMER_DESCRIPTOR {
    CSRT_RESOURCE_DESCRIPTOR_HEADER Header;
    UINT64 BaseAddress;
    UINT32 BaseSize;
    UINT32 Frequency;
    UINT32 Gsiv;
} T500_QTIMER_DESCRIPTOR, *PT500_QTIMER_DESCRIPTOR;
#pragma pack(pop)

typedef struct _T500_QTIMER_DATA {
    UINT64 BaseAddress;
    UINT32 BaseSize;
    volatile UCHAR *Base;
    volatile UCHAR *CtlBase;
} T500_QTIMER_DATA, *PT500_QTIMER_DATA;

static __forceinline ULONG Lee(volatile UCHAR *b, ULONG r) { return *(volatile ULONG *)(b + r); }
static __forceinline VOID Escribe(volatile UCHAR *b, ULONG r, ULONG v) { *(volatile ULONG *)(b + r) = v; }

static NTSTATUS QtInitialize(PVOID TimerData)
{
    PT500_QTIMER_DATA t = (PT500_QTIMER_DATA)TimerData;
    PHYSICAL_ADDRESS pa;

    if (t->Base == NULL) {
        pa.QuadPart = (LONGLONG)t->BaseAddress;
        t->Base = (volatile UCHAR *)HalMapIoSpace(pa, t->BaseSize, MmNonCached);
        if (t->Base == NULL) return STATUS_INSUFFICIENT_RESOURCES;
    }
    if (t->CtlBase == NULL) {
        pa.QuadPart = (LONGLONG)QTIMER_CTL_BASE;
        t->CtlBase = (volatile UCHAR *)HalMapIoSpace(pa, 0x1000, MmNonCached);
        /* Linux también abre el acceso del frame 0 en CNTACR (arch_timer_mem_find_best_frame) */
        if (t->CtlBase != NULL) Escribe(t->CtlBase, CNTACR(0), Lee(t->CtlBase, CNTACR(0)) | CNTACR_TODO);
    }
    Escribe(t->Base, CNTP_CTL, CTL_IMASK);      /* parado */
    return STATUS_SUCCESS;
}

static ULONGLONG QtQueryCounter(PVOID TimerData)
{
    PT500_QTIMER_DATA t = (PT500_QTIMER_DATA)TimerData;
    ULONG hi, lo, hi2;
    do {
        hi = Lee(t->Base, CNTPCT_HI);
        lo = Lee(t->Base, CNTPCT_LO);
        hi2 = Lee(t->Base, CNTPCT_HI);
    } while (hi != hi2);
    return ((ULONGLONG)hi << 32) | lo;
}

static NTSTATUS QtArmTimer(PVOID TimerData, TIMER_MODE Mode, ULONGLONG TickCount)
{
    PT500_QTIMER_DATA t = (PT500_QTIMER_DATA)TimerData;
    ULONGLONG cval;

    if (Mode != TimerModeOneShot) return STATUS_NOT_SUPPORTED;
    Escribe(t->Base, CNTP_CTL, CTL_IMASK);
    cval = QtQueryCounter(TimerData) + TickCount;
    Escribe(t->Base, CNTP_CVAL_LO, (ULONG)cval);
    Escribe(t->Base, CNTP_CVAL_HI, (ULONG)(cval >> 32));
    Escribe(t->Base, CNTP_CTL, CTL_ENABLE);
    return STATUS_SUCCESS;
}

static VOID QtAcknowledgeInterrupt(PVOID TimerData)
{
    /* one-shot: al desactivarlo baja la línea de interrupción (nivel) */
    Escribe(((PT500_QTIMER_DATA)TimerData)->Base, CNTP_CTL, CTL_IMASK);
}

static VOID QtStop(PVOID TimerData)
{
    Escribe(((PT500_QTIMER_DATA)TimerData)->Base, CNTP_CTL, CTL_IMASK);
}

NTSTATUS AddResourceGroup(_In_ ULONG Handle, _In_ PCSRT_RESOURCE_GROUP_HEADER ResourceGroup)
{
    PT500_QTIMER_DESCRIPTOR d;
    T500_QTIMER_DATA data;
    TIMER_INITIALIZATION_BLOCK nt;
    CSRT_RESOURCE_DESCRIPTOR_HEADER h;
    PHYSICAL_ADDRESS pa;
    NTSTATUS st;

    d = (PT500_QTIMER_DESCRIPTOR)GetNextResourceDescriptor(Handle, ResourceGroup, NULL,
            T500_RD_TYPE_QTIMER, T500_RD_SUBTYPE_QTIMER, CSRT_RD_UID_ANY);
    if (d == NULL || d->Header.Length < sizeof(*d)) return STATUS_SUCCESS;   /* nada que registrar */

    pa.QuadPart = (LONGLONG)d->BaseAddress;
    st = HalRegisterPermanentAddressUsage(pa, d->BaseSize);
    if (!NT_SUCCESS(st)) return st;
    pa.QuadPart = (LONGLONG)QTIMER_CTL_BASE;
    HalRegisterPermanentAddressUsage(pa, 0x1000);

    RtlZeroMemory(&data, sizeof(data));
    data.BaseAddress = d->BaseAddress;
    data.BaseSize = d->BaseSize;

    RtlZeroMemory(&nt, sizeof(nt));
    INITIALIZE_TIMER_HEADER(&nt);
    nt.InternalData = &data;
    nt.InternalDataSize = sizeof(data);
    nt.CounterBitWidth = 56;
    nt.CounterFrequency = d->Frequency;
    nt.MaxDivisor = 1;
    nt.KnownType = TimerUnknown;
    nt.Identifier = 0;
    nt.Capabilities = TIMER_COUNTER_READABLE | TIMER_ONE_SHOT_CAPABLE |
                      TIMER_GENERATES_LINE_BASED_INTERRUPTS | TIMER_ALWAYS_ON;
    nt.Interrupt.Gsi = d->Gsiv;
    nt.Interrupt.Mode = LevelSensitive;
    nt.Interrupt.Polarity = InterruptActiveHigh;
    nt.FunctionTable.Initialize = QtInitialize;
    nt.FunctionTable.QueryCounter = QtQueryCounter;
    nt.FunctionTable.ArmTimer = QtArmTimer;
    nt.FunctionTable.AcknowledgeInterrupt = QtAcknowledgeInterrupt;
    nt.FunctionTable.Stop = QtStop;

    h.Type = CSRT_RD_TYPE_TIMER;
    h.Subtype = CSRT_RD_SUBTYPE_TIMER;
    h.Length = sizeof(h);
    h.Uid = d->Header.Uid;
    return RegisterResourceDescriptor(Handle, ResourceGroup, &h, &nt);
}
