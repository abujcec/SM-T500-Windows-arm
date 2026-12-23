/*
 * T500Plataforma — lo que no es del táctil ni del PMIC, separado de HimaxSpiTouch:
 *   gobernador de la CPU (cpugov.c, qcom,cpufreq-hw) y brillo de la pantalla (brillo.c, DCS 0x51 por DSI).
 * Dispositivo ACPI\SMTA0002 (o raíz ROOT\T500Plataforma con UEFI antiguas), clase System.
 * Parámetros: Services\T500Plataforma\Parameters (CpuGov, CpuHotC, BrilloStage, Brillo...).
 * Log: C:\Windows\T500Plataforma.log
 */
#include <ntddk.h>
#include <wdf.h>
#include "plataforma.h"
#include "util.h"

static BOOLEAN g_Activo;

static NTSTATUS EvtD0Entry(WDFDEVICE Device, WDF_POWER_DEVICE_STATE Prev)
{
    UNREFERENCED_PARAMETER(Device); UNREFERENCED_PARAMETER(Prev);
    if (g_Activo) return STATUS_SUCCESS;
    if (T500OtroDuenoPmic()) {
        HxLog("El HimaxSpiTouch antiguo sigue llevando la CPU y el brillo; no se arranca hasta reiniciar");
        return STATUS_SUCCESS;
    }
    CpuFreqReport(TRUE);
    if (!g_CpufOff) CpuGovStart();
    BrilloStart();
    g_Activo = TRUE;
    HxLog("Gobernador de la CPU y brillo arrancados");
    return STATUS_SUCCESS;
}

static NTSTATUS EvtD0Exit(WDFDEVICE Device, WDF_POWER_DEVICE_STATE Target)
{
    UNREFERENCED_PARAMETER(Device); UNREFERENCED_PARAMETER(Target);
    if (!g_Activo) return STATUS_SUCCESS;
    CpuGovStop();
    BrilloStop();
    g_Activo = FALSE;
    HxLog("D0Exit: gobernador y brillo parados");
    return STATUS_SUCCESS;
}

static NTSTATUS EvtDeviceAdd(WDFDRIVER Driver, PWDFDEVICE_INIT Init)
{
    UNREFERENCED_PARAMETER(Driver);
    WDF_PNPPOWER_EVENT_CALLBACKS pnp;
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
    pnp.EvtDeviceD0Entry = EvtD0Entry;
    pnp.EvtDeviceD0Exit = EvtD0Exit;
    WdfDeviceInitSetPnpPowerEventCallbacks(Init, &pnp);
    WDFDEVICE dev;
    NTSTATUS s = WdfDeviceCreate(&Init, WDF_NO_OBJECT_ATTRIBUTES, &dev);
    HxLog("EvtDeviceAdd: WdfDeviceCreate = %08X", s);
    return s;
}

NTSTATUS DriverEntry(PDRIVER_OBJECT Drv, PUNICODE_STRING Reg)
{
    WDF_DRIVER_CONFIG cfg;
    WDF_DRIVER_CONFIG_INIT(&cfg, EvtDeviceAdd);
    HxLogInit(Reg);
    NTSTATUS s = WdfDriverCreate(Drv, Reg, WDF_NO_OBJECT_ATTRIBUTES, &cfg, WDF_NO_HANDLE);
    HxLog("T500Plataforma: DriverEntry = %08X", s);
    return s;
}
