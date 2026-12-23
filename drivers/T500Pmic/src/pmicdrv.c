/*
 * T500Pmic — todo lo que habla con el PMIC del SM-T500 (PM6125 + PMI632), separado del táctil:
 *   batería para Windows (battc), carga y USB-C en DRP, estado del Type-C para T500UsbC,
 *   botones de volumen y encendido (HID por VHF), hora (RTC) y temperatura (CW2017).
 *   pmic.c     árbitro SPMI, carga, USB-C, hora y bucle principal
 *   battery.c  batería para Windows (battc)
 *   buttons.c  botones (HID virtual)
 *   i2cbb.c    I2C por software para el medidor CW2017
 * Dispositivo ACPI\SMTA0001 (o raíz ROOT\T500Pmic con UEFI antiguas), clase Battery.
 *
 * Parámetros: Services\T500Pmic\Parameters.
 * Log: C:\Windows\T500Pmic.log
 */
#include <ntddk.h>
#include <wdf.h>
#include "device.h"
#include "pmic.h"
#include "util.h"

#define PHYS_TLMM  0x00500000ULL
#define PHYS_GCC   0x01400000ULL

static PUCHAR MapFisica(ULONGLONG Phys, SIZE_T Len)
{
    PHYSICAL_ADDRESS pa; pa.QuadPart = (LONGLONG)Phys;
    return (PUCHAR)MmMapIoSpaceEx(pa, Len, PAGE_READWRITE | PAGE_NOCACHE);
}

static NTSTATUS EvtD0Entry(WDFDEVICE Device, WDF_POWER_DEVICE_STATE Prev)
{
    UNREFERENCED_PARAMETER(Prev);
    PDEVICE_CONTEXT c = GetDeviceContext(Device);
    if (!c->Tlmm) { c->Tlmm = MapFisica(PHYS_TLMM, 0x80000); c->TlmmLen = 0x80000; }
    if (!c->Gcc)  { c->Gcc  = MapFisica(PHYS_GCC, 0x1F0000); c->GccLen = 0x1F0000; }
    HxLog("D0Entry: TLMM=%p GCC=%p", c->Tlmm, c->Gcc);
    (VOID)PmicStart(c);          /* nunca falla el dispositivo: sin PMIC solo se pierde la batería */
    return STATUS_SUCCESS;
}

static NTSTATUS EvtD0Exit(WDFDEVICE Device, WDF_POWER_DEVICE_STATE Target)
{
    UNREFERENCED_PARAMETER(Target);
    HxLog("D0Exit");
    PmicStop(GetDeviceContext(Device));
    return STATUS_SUCCESS;
}

static VOID EvtCleanup(WDFOBJECT Device)
{
    PDEVICE_CONTEXT c = GetDeviceContext((WDFDEVICE)Device);
    if (c->Tlmm) { MmUnmapIoSpace(c->Tlmm, c->TlmmLen); c->Tlmm = NULL; }
    if (c->Gcc)  { MmUnmapIoSpace(c->Gcc, c->GccLen);   c->Gcc = NULL; }
}

static NTSTATUS EvtSelfManagedIoInit(WDFDEVICE Device)
{
    return BattInit(GetDeviceContext(Device));
}

static VOID EvtSelfManagedIoCleanup(WDFDEVICE Device)
{
    BattUnload(GetDeviceContext(Device));
}

static NTSTATUS EvtPreprocessDeviceControl(WDFDEVICE Device, PIRP Irp)
{
    NTSTATUS s = BattIoctl(GetDeviceContext(Device), Irp);
    if (s == STATUS_NOT_SUPPORTED) {
        IoSkipCurrentIrpStackLocation(Irp);
        s = WdfDeviceWdmDispatchPreprocessedIrp(Device, Irp);
    }
    return s;
}

static NTSTATUS EvtDeviceAdd(WDFDRIVER Driver, PWDFDEVICE_INIT Init)
{
    UNREFERENCED_PARAMETER(Driver);
    WDF_PNPPOWER_EVENT_CALLBACKS pnp;
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
    pnp.EvtDeviceD0Entry = EvtD0Entry;
    pnp.EvtDeviceD0Exit = EvtD0Exit;
    pnp.EvtDeviceSelfManagedIoInit = EvtSelfManagedIoInit;
    pnp.EvtDeviceSelfManagedIoCleanup = EvtSelfManagedIoCleanup;
    WdfDeviceInitSetPnpPowerEventCallbacks(Init, &pnp);

    NTSTATUS s = WdfDeviceInitAssignWdmIrpPreprocessCallback(Init, EvtPreprocessDeviceControl,
                                                             IRP_MJ_DEVICE_CONTROL, NULL, 0);
    if (!NT_SUCCESS(s)) { HxLog("preproceso IOCTL = %08X", s); return s; }

    WDF_OBJECT_ATTRIBUTES at;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&at, DEVICE_CONTEXT);
    at.EvtCleanupCallback = EvtCleanup;
    WDFDEVICE dev;
    s = WdfDeviceCreate(&Init, &at, &dev);
    HxLog("EvtDeviceAdd: WdfDeviceCreate = %08X", s);
    if (!NT_SUCCESS(s)) return s;

    PDEVICE_CONTEXT c = GetDeviceContext(dev);
    RtlZeroMemory(c, sizeof(*c));
    c->Device = dev;
    KeInitializeMutex(&c->Pmic.ClassLock, 0);
    c->Pmic.ClassLockInit = TRUE;
    KeInitializeMutex(&c->BbLock, 0);
    return STATUS_SUCCESS;
}

NTSTATUS DriverEntry(PDRIVER_OBJECT Drv, PUNICODE_STRING Reg)
{
    WDF_DRIVER_CONFIG cfg;
    WDF_DRIVER_CONFIG_INIT(&cfg, EvtDeviceAdd);
    HxLogInit(Reg);
    NTSTATUS s = WdfDriverCreate(Drv, Reg, WDF_NO_OBJECT_ATTRIBUTES, &cfg, WDF_NO_HANDLE);
    HxLog("T500Pmic: DriverEntry = %08X", s);
    return s;
}
