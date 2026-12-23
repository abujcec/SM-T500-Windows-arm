/*
 * T500Sd - ranura microSD (SDC2) del SM-T500, para que la use el driver SD de Windows (sdbus).
 *
 * El dispositivo que ve Windows es ACPI\QCOM24BF\1 (\_SB.SDC2, en uefi/acpi/t500-microsd.asl), pero solo "existe" cuando
 * este driver lo dice.  T500Sd (ACPI\SMTA0006, \_SB.TSDC):
 *   - vigila la bandeja (GPIO 88: 1 = dentro, aunque este vacia; pull-up, como en Android);
 *   - al meterla, da corriente (T500Rpm: L22 2,96 V tarjeta, L5 2,96 V senales, L7 1,256 V) y pone los pines activos;
 *     al sacarla, la quita;
 *   - y avisa a Windows con el metodo ACPI \_SB.TSDC.AVIS(1 / 0), que cambia el _STA de SDC2 y hace Notify: Windows
 *     anade o quita la ranura el solo, como con un pendrive.  No hacen falta tareas ni scripts.
 * Ademas:
 *   - atiende la interrupcion pwr_irq (GSIV 385): la controladora de Qualcomm pide permiso en cada cambio de
 *     alimentacion (sdhci_msm_handle_pwr_irq); sin el, un reset no termina.  Si la interrupcion no llega, sondea;
 *   - quita los modos de 1,8 V (UHS): nadie bajaria L5, y la tarjeta recibiria 2,96 V.  Si no puede, no la enciende;
 *   - corrige el reloj de base (dice 200 MHz y son 100): sin eso Windows pone la tarjeta a 25 MHz en vez de 50.
 * No lee ni escribe nunca en la tarjeta.  Registro: C:\Windows\T500Sd.log
 */
#include <ntddk.h>
#include <wdf.h>
#include <acpiioct.h>
#include <ntstrsafe.h>
#define T500_LOG L"\\SystemRoot\\T500Sd.log"
#include "../../common/t500log.h"
#include "../../common/t500rpm.h"

#define GCC_SDCC2   0x0141E000ull       /* GCC 0x01400000 + 0x1E000 */
#define CBCR_APPS   0x004
#define CBCR_AHB    0x008
#define SDC2_PADS   0x00973000ull       /* TLMM SOUTH */
#define GPIO88      0x00D58000ull       /* TLMM EAST */
#define SDC2_HC     0x04784000ull

static PUCHAR g_Gcc, g_Pads, g_Cd, g_Hc;
static BOOLEAN g_Relojes;               /* sin ellos, tocar la controladora colgaria la tablet */
static WDFDEVICE g_Dev;
static WDFINTERRUPT g_Int;
static KEVENT g_EvParar;
static volatile LONG g_Parar, g_NIsr, g_NAvisos, g_Vacias, g_Ultimo, g_Cerrojo, g_Dormida;
static PVOID g_HiloObj;

#define H32(o)     READ_REGISTER_ULONG((PULONG)(g_Hc + (o)))
#define HW32(o, v) WRITE_REGISTER_ULONG((PULONG)(g_Hc + (o)), (v))
#define H16(o)     READ_REGISTER_USHORT((PUSHORT)(g_Hc + (o)))
#define H8(o)      READ_REGISTER_UCHAR((PUCHAR)(g_Hc + (o)))
#define HW8(o, v)  WRITE_REGISTER_UCHAR((PUCHAR)(g_Hc + (o)), (UCHAR)(v))

static PUCHAR Mapa(ULONGLONG Dir)
{
    PHYSICAL_ADDRESS pa;
    pa.QuadPart = (LONGLONG)Dir;
    return (PUCHAR)MmMapIoSpaceEx(pa, 0x1000, PAGE_READWRITE | PAGE_NOCACHE);
}

static BOOLEAN Rama(ULONG Cbcr, PCSTR Nom)
{
    volatile ULONG *r = (volatile ULONG *)(g_Gcc + Cbcr);
    WRITE_REGISTER_ULONG(r, READ_REGISTER_ULONG(r) | 1);
    for (ULONG i = 0; i < 200; i++) {
        if (!(READ_REGISTER_ULONG(r) & 0x80000000u)) return TRUE;
        KeStallExecutionProcessor(5);
    }
    Log("el reloj %s no se enciende (CBCR %08X)", Nom, READ_REGISTER_ULONG(r));
    return FALSE;
}

/* ---------------- avisos de alimentacion ---------------- */
/* Bits 0-1: corriente fuera / dentro; 2-3: senales a 1,8 V / 3 V.  Las de 1,8 V se rechazan.  La usan la ISR y el
 * hilo (que sube a HIGH_LEVEL, para que la ISR no lo interrumpa en la misma CPU).  Cerrojo propio y no el de
 * WDFINTERRUPT, porque el hilo sigue atendiendo cuando la interrupcion esta desconectada (al apagar o hibernar). */
static ULONG Atender(VOID)
{
    ULONG st, ok = 0;
    KIRQL irql;
    KeRaiseIrql(HIGH_LEVEL, &irql);
    while (InterlockedCompareExchange(&g_Cerrojo, 1, 0)) YieldProcessor();
    st = H32(0x240) & 0xF;
    if (!st) goto fin;
    HW32(0x248, st);
    for (ULONG i = 0; i < 10 && (H32(0x240) & st); i++) { KeStallExecutionProcessor(10); HW32(0x248, st); }
    if (st & 3) ok |= 1;
    if (st & 4) ok |= 8;
    if (st & 8) ok |= 4;
    KeMemoryBarrier();
    HW32(0x24C, ok);
    InterlockedIncrement(&g_NAvisos);
    InterlockedExchange(&g_Ultimo, (LONG)st);
fin:
    InterlockedExchange(&g_Cerrojo, 0);
    KeLowerIrql(irql);
    return st;
}

static BOOLEAN EvtIsr(WDFINTERRUPT I, ULONG Msg)
{
    UNREFERENCED_PARAMETER(I); UNREFERENCED_PARAMETER(Msg);
    if (!g_Relojes) return FALSE;
    if (Atender()) { InterlockedIncrement(&g_NIsr); g_Vacias = 0; return TRUE; }
    if (InterlockedIncrement(&g_Vacias) == 1000) HW32(0x244, 0);    /* algo va mal: callarla y seguir sondeando */
    return FALSE;
}

/* ---------------- controladora ---------------- */
static BOOLEAN Preparar(VOID)
{
    ULONG c0, c1;
    BOOLEAN bien = FALSE;
    HW8(0x2F, 1);
    for (ULONG i = 0; i < 100 && !bien; i++) { Atender(); bien = !(H8(0x2F) & 1); if (!bien) Espera(1); }
    if (!bien) { Log("el reset de la controladora no termina"); return FALSE; }
    HW32(0x20C, 0xA9C);                                             /* CORE_VENDOR_SPEC_POR_VAL */
    c0 = H32(0x40); c1 = H32(0x44);
    HW32(0x21C, (c0 & ~((1u << 26) | 0xFF00u)) | (100u << 8));      /* sin 1,8 V; reloj de base 100 MHz */
    HW32(0x220, c1 & ~7u);                                          /* sin SDR50 / SDR104 / DDR50 */
    KeMemoryBarrier();
    bien = FALSE;
    HW8(0x2F, 1);                                                   /* tienen que aguantar el reset que hara Windows */
    for (ULONG i = 0; i < 100 && !bien; i++) { Atender(); bien = !(H8(0x2F) & 1); if (!bien) Espera(1); }
    HW32(0x244, 0xF);                                               /* pwr_irq */
    Log("controladora %08X: CAPS %08X/%08X -> %08X/%08X", H32(0x318), c0, c1, H32(0x40), H32(0x44));
    return bien && !(H32(0x44) & 7) && !(H32(0x40) & (1u << 26));
}

/* Activos: clk 16 mA sin pull, cmd 10 mA y datos 16 mA con pull-up.  En reposo: 2, 2 y 4 mA (DT de la tablet). */
static VOID Pines(BOOLEAN On)
{
    ULONG v = (3u << 11) | (3u << 9) | (On ? ((7u << 6) | (4u << 3) | 7u) : 1u);
    WRITE_REGISTER_ULONG((PULONG)g_Pads, (READ_REGISTER_ULONG((PULONG)g_Pads) & ~0xFFFFu) | v);
}

static BOOLEAN Corriente(BOOLEAN On, ULONG Seg)
{
    NTSTATUS st;
    if (!On) {
        Pines(FALSE);
        RpmLdo(5, FALSE, 0, 0);
        return RpmLdo(22, FALSE, 0, 0) == STATUS_SUCCESS;
    }
    st = RpmLdoEspera(7, TRUE, 1256000, 6, Seg, &g_Parar);
    if (st == STATUS_SUCCESS) st = RpmLdo(22, TRUE, 2960000, 800);
    if (st == STATUS_SUCCESS) st = RpmLdo(5, TRUE, 2960000, 22);
    if (st != STATUS_SUCCESS) { Log("no hay corriente: %08X (mira T500Rpm.log)", st); return FALSE; }
    Espera(50);
    Pines(TRUE);
    return TRUE;
}

/* \_SB.TSDC.AVIS(Hay): cambia el _STA de \_SB.SDC2 y avisa a Windows. */
static VOID Avisar(BOOLEAN Hay)
{
    ACPI_EVAL_INPUT_BUFFER_SIMPLE_INTEGER in;
    WDF_MEMORY_DESCRIPTOR mi;
    NTSTATUS st;
    RtlZeroMemory(&in, sizeof(in));
    in.Signature = ACPI_EVAL_INPUT_BUFFER_SIMPLE_INTEGER_SIGNATURE;
    RtlCopyMemory(in.MethodName, "AVIS", 4);
    in.IntegerArgument = Hay ? 1 : 0;
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&mi, &in, sizeof(in));
    st = WdfIoTargetSendIoctlSynchronously(WdfDeviceGetIoTarget(g_Dev), NULL, IOCTL_ACPI_EVAL_METHOD, &mi, NULL, NULL, NULL);
    Log("aviso a Windows: ranura %s -> %08X", Hay ? "presente" : "ausente", st);
}

static VOID Estado(VOID)
{
    Log("estado: PRESENT %08X HOST/POWER %08X CLOCK %04X CMD %04X; avisos %d (interrupciones %d, ultimo %X)",
        H32(0x24), H32(0x28), H16(0x2C), H16(0x0E), g_NAvisos, g_NIsr, g_Ultimo);
}

static ULONG Bandeja(VOID) { return READ_REGISTER_ULONG((PULONG)(g_Cd + 4)) & 1; }

static VOID Hilo(PVOID Ctx)
{
    BOOLEAN puesta = FALSE, segura;
    ULONG nivel, iguales = 0;
    ULONGLONG ultima = 0, estado = 0;
    UNREFERENCED_PARAMETER(Ctx);
    Log("---- T500Sd ----");
    WRITE_REGISTER_ULONG((PULONG)g_Cd, 3);              /* GPIO 88: entrada, pull-up, 2 mA */
    if (!Corriente(TRUE, 60)) goto fin;
    segura = Preparar();
    if (!segura) {
        Log("no se pueden quitar los modos de 1,8 V: por seguridad no se enciende la ranura");
        Corriente(FALSE, 0);
        goto fin;
    }
    nivel = Bandeja();
    if (nivel) { puesta = TRUE; Avisar(TRUE); estado = KeQueryInterruptTime() / 10000 + 5000; }
    else Corriente(FALSE, 0);
    Log("bandeja %s", nivel ? "dentro" : "fuera");

    while (!g_Parar) {
        LARGE_INTEGER d;
        ULONGLONG ahora;
        /* con la interrupcion funcionando basta con mirar la bandeja; si no, hay que atender los avisos sondeando */
        d.QuadPart = ((g_NIsr > 0 && !g_Dormida) || !puesta) ? -300 * 10000 : -10 * 10000;
        KeWaitForSingleObject(&g_EvParar, Executive, KernelMode, FALSE, &d);
        if (g_Parar) break;
        Atender();
        ahora = KeQueryInterruptTime() / 10000;
        if (estado && ahora >= estado) { estado = 0; Estado(); }
        if (ahora - ultima < 280) continue;
        ultima = ahora;
        {
            ULONG v = Bandeja();
            if (v != nivel) { nivel = v; iguales = 0; continue; }
            if (iguales < 100) iguales++;
        }
        if (!nivel && puesta && iguales >= 1) {
            Log("bandeja fuera");
            puesta = FALSE;
            Avisar(FALSE);
            Corriente(FALSE, 0);
        } else if (nivel && !puesta && iguales == 3) {      /* cerca de 1 s quieta */
            Log("bandeja dentro");
            if (Corriente(TRUE, 1)) {
                Espera(200);
                puesta = TRUE;
                Avisar(TRUE);
                estado = KeQueryInterruptTime() / 10000 + 5000;
            }
        }
    }
    if (puesta) { Avisar(FALSE); Corriente(FALSE, 0); }
    RpmLdo(7, FALSE, 0, 0);
fin:
    Log("---- T500Sd: fin ----");
    PsTerminateSystemThread(STATUS_SUCCESS);
}

/* ---------------- KMDF ---------------- */
static NTSTATUS EvtPrepare(WDFDEVICE D, WDFCMRESLIST Raw, WDFCMRESLIST Tr)
{
    UNREFERENCED_PARAMETER(D); UNREFERENCED_PARAMETER(Raw); UNREFERENCED_PARAMETER(Tr);
    g_Gcc = Mapa(GCC_SDCC2);
    g_Pads = Mapa(SDC2_PADS);
    g_Cd = Mapa(GPIO88);
    g_Hc = Mapa(SDC2_HC);
    if (!g_Gcc || !g_Pads || !g_Cd || !g_Hc) return STATUS_INSUFFICIENT_RESOURCES;
    if (!Rama(CBCR_AHB, "AHB") || !Rama(CBCR_APPS, "APPS")) return STATUS_DEVICE_HARDWARE_ERROR;
    g_Relojes = TRUE;
    return STATUS_SUCCESS;
}

static NTSTATUS EvtRelease(WDFDEVICE D, WDFCMRESLIST Tr)
{
    UNREFERENCED_PARAMETER(D); UNREFERENCED_PARAMETER(Tr);
    g_Relojes = FALSE;
    if (g_Hc) { MmUnmapIoSpace(g_Hc, 0x1000); g_Hc = NULL; }
    if (g_Cd) { MmUnmapIoSpace(g_Cd, 0x1000); g_Cd = NULL; }
    if (g_Pads) { MmUnmapIoSpace(g_Pads, 0x1000); g_Pads = NULL; }
    if (g_Gcc) { MmUnmapIoSpace(g_Gcc, 0x1000); g_Gcc = NULL; }
    return STATUS_SUCCESS;
}

static NTSTATUS EvtSmInit(WDFDEVICE D)
{
    HANDLE h;
    NTSTATUS st;
    UNREFERENCED_PARAMETER(D);
    InterlockedExchange(&g_Parar, 0);
    InterlockedExchange(&g_Dormida, 0);
    KeClearEvent(&g_EvParar);
    st = PsCreateSystemThread(&h, THREAD_ALL_ACCESS, NULL, NULL, NULL, Hilo, NULL);
    if (!NT_SUCCESS(st)) return st;
    st = ObReferenceObjectByHandle(h, SYNCHRONIZE, *PsThreadType, KernelMode, &g_HiloObj, NULL);
    if (!NT_SUCCESS(st)) g_HiloObj = NULL;
    ZwClose(h);
    return STATUS_SUCCESS;
}

/* Se llama antes de ReleaseHardware.  Si es el sistema el que se apaga o duerme, el hilo sigue: Windows puede estar
 * guardando aun en la tarjeta y necesita los avisos de alimentacion.  Si se quita o desactiva el dispositivo, se para. */
static NTSTATUS EvtSmSuspend(WDFDEVICE D)
{
    if (WdfDeviceGetSystemPowerAction(D) != PowerActionNone) { InterlockedExchange(&g_Dormida, 1); return STATUS_SUCCESS; }
    InterlockedExchange(&g_Parar, 1);
    KeSetEvent(&g_EvParar, IO_NO_INCREMENT, FALSE);
    if (g_HiloObj) {
        KeWaitForSingleObject(g_HiloObj, Executive, KernelMode, FALSE, NULL);
        ObDereferenceObject(g_HiloObj);
        g_HiloObj = NULL;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS EvtSmRestart(WDFDEVICE D)
{
    InterlockedExchange(&g_Dormida, 0);
    return g_HiloObj ? STATUS_SUCCESS : EvtSmInit(D);
}

static NTSTATUS EvtDeviceAdd(WDFDRIVER Driver, PWDFDEVICE_INIT Init)
{
    WDF_PNPPOWER_EVENT_CALLBACKS pp;
    WDF_INTERRUPT_CONFIG ic;
    NTSTATUS st;
    UNREFERENCED_PARAMETER(Driver);
    if (g_Dev) return STATUS_DEVICE_ALREADY_ATTACHED;
    KeInitializeEvent(&g_EvParar, NotificationEvent, FALSE);
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pp);
    pp.EvtDevicePrepareHardware = EvtPrepare;
    pp.EvtDeviceReleaseHardware = EvtRelease;
    pp.EvtDeviceSelfManagedIoInit = EvtSmInit;
    pp.EvtDeviceSelfManagedIoSuspend = EvtSmSuspend;
    pp.EvtDeviceSelfManagedIoRestart = EvtSmRestart;
    WdfDeviceInitSetPnpPowerEventCallbacks(Init, &pp);
    st = WdfDeviceCreate(&Init, WDF_NO_OBJECT_ATTRIBUTES, &g_Dev);
    if (!NT_SUCCESS(st)) return st;
    WDF_INTERRUPT_CONFIG_INIT(&ic, EvtIsr, NULL);
    st = WdfInterruptCreate(g_Dev, &ic, WDF_NO_OBJECT_ATTRIBUTES, &g_Int);
    if (!NT_SUCCESS(st)) { Log("sin interrupcion (%08X): se sondea", st); g_Int = NULL; }
    return STATUS_SUCCESS;
}

NTSTATUS DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath)
{
    WDF_DRIVER_CONFIG cfg;
    WDF_DRIVER_CONFIG_INIT(&cfg, EvtDeviceAdd);
    return WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES, &cfg, WDF_NO_HANDLE);
}
