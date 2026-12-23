/*
 * battery.c — batería para Windows (miniclass de batc.sys), como la muestra
 * simbatt de Microsoft. Los datos los pone el hilo de pmic.c.
 */
#include <ntddk.h>
#include <wdf.h>

/* HX_BATTERY = 1 enlaza con battc.sys (clase de batería; está en System32\\drivers de la imagen 22631).
 * Sin battc.sys un driver que lo importe no cargaría (ni el táctil): HX_BATTERY=0 lo quita. */
#ifndef HX_BATTERY
#define HX_BATTERY 1
#endif

#if HX_BATTERY
#include <batclass.h>
#include <ntstrsafe.h>
#include "device.h"
#include "pmic.h"
#include "util.h"

#define BATT_DESIGN_MWH   27104u   /* 7040 mAh x 3,85 V */

static BCLASS_QUERY_TAG_CALLBACK            BqQueryTag;
static BCLASS_QUERY_INFORMATION_CALLBACK    BqQueryInformation;
static BCLASS_SET_INFORMATION_CALLBACK      BqSetInformation;
static BCLASS_QUERY_STATUS_CALLBACK         BqQueryStatus;
static BCLASS_SET_STATUS_NOTIFY_CALLBACK    BqSetStatusNotify;
static BCLASS_DISABLE_STATUS_NOTIFY_CALLBACK BqDisableStatusNotify;

static ULONG ParamGetB(PCWSTR Name, ULONG Default)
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

static NTSTATUS BqQueryTag(PVOID Context, PULONG BatteryTag)
{
    PMIC_STATE *p = (PMIC_STATE *)Context;
    if (!p->BattValid) { *BatteryTag = BATTERY_TAG_INVALID; return STATUS_NO_SUCH_DEVICE; }
    *BatteryTag = p->BattTag;
    return STATUS_SUCCESS;
}

static NTSTATUS CopyOut(const VOID *Src, ULONG Len, PVOID Buffer, ULONG BufferLength, PULONG ReturnedLength)
{
    *ReturnedLength = Len;
    if (Len > BufferLength) return STATUS_BUFFER_TOO_SMALL;
    if (Buffer && Len) RtlCopyMemory(Buffer, Src, Len);
    return STATUS_SUCCESS;
}

static NTSTATUS BqQueryInformation(PVOID Context, ULONG BatteryTag, BATTERY_QUERY_INFORMATION_LEVEL Level,
                                   LONG AtRate, PVOID Buffer, ULONG BufferLength, PULONG ReturnedLength)
{
    PMIC_STATE *p = (PMIC_STATE *)Context;
    UNREFERENCED_PARAMETER(AtRate);
    *ReturnedLength = 0;
    if (!p->BattValid || BatteryTag != p->BattTag) return STATUS_NO_SUCH_DEVICE;

    switch (Level) {
    case BatteryInformation: {
        BATTERY_INFORMATION bi;
        RtlZeroMemory(&bi, sizeof(bi));
        bi.Capabilities = BATTERY_SYSTEM_BATTERY;
        bi.Technology = 1;                         /* recargable */
        bi.Chemistry[0] = 'L'; bi.Chemistry[1] = 'I'; bi.Chemistry[2] = 'O'; bi.Chemistry[3] = 'N';
        bi.DesignedCapacity = BATT_DESIGN_MWH;
        bi.FullChargedCapacity = BATT_DESIGN_MWH;
        bi.DefaultAlert1 = BATT_DESIGN_MWH * 7 / 100;   /* aviso: 7 % */
        bi.DefaultAlert2 = BATT_DESIGN_MWH * 4 / 100;   /* crítico: 4 % */
        bi.CriticalBias = 0;
        bi.CycleCount = 0;
        return CopyOut(&bi, sizeof(bi), Buffer, BufferLength, ReturnedLength);
    }
    case BatteryGranularityInformation: {
        BATTERY_REPORTING_SCALE s;
        s.Granularity = BATT_DESIGN_MWH / 100;
        s.Capacity = BATT_DESIGN_MWH;
        return CopyOut(&s, sizeof(s), Buffer, BufferLength, ReturnedLength);
    }
    case BatteryEstimatedTime: {
        ULONG t = BATTERY_UNKNOWN_TIME;
        LONG ma = p->Ma, mv = p->Mv, pct = p->Pct;
        if (!p->Online && ma > 50 && mv > 0) {
            ULONGLONG mwh = (ULONGLONG)BATT_DESIGN_MWH * (ULONG)pct / 100;
            ULONGLONG mw = (ULONGLONG)mv * (ULONG)ma / 1000;
            if (mw) t = (ULONG)(mwh * 3600 / mw);   /* segundos */
        }
        return CopyOut(&t, sizeof(t), Buffer, BufferLength, ReturnedLength);
    }
    case BatteryTemperature: {
        LONG t = p->TempDc;
        if (t == -9999) return STATUS_INVALID_DEVICE_REQUEST;
        ULONG k = (ULONG)(t + 2732);   /* décimas de kelvin */
        return CopyOut(&k, sizeof(k), Buffer, BufferLength, ReturnedLength);
    }
    case BatteryDeviceName: {
        static const WCHAR n[] = L"Bateria SM-T500";
        return CopyOut(n, sizeof(n), Buffer, BufferLength, ReturnedLength);
    }
    case BatteryManufactureName: {
        static const WCHAR n[] = L"Samsung";
        return CopyOut(n, sizeof(n), Buffer, BufferLength, ReturnedLength);
    }
    case BatteryUniqueID: {
        static const WCHAR n[] = L"SMT500-BATT-1";
        return CopyOut(n, sizeof(n), Buffer, BufferLength, ReturnedLength);
    }
    case BatterySerialNumber: {
        static const WCHAR n[] = L"1";
        return CopyOut(n, sizeof(n), Buffer, BufferLength, ReturnedLength);
    }
    default:
        return STATUS_INVALID_DEVICE_REQUEST;
    }
}

static NTSTATUS BqQueryStatus(PVOID Context, ULONG BatteryTag, PBATTERY_STATUS BatteryStatus)
{
    PMIC_STATE *p = (PMIC_STATE *)Context;
    if (!p->BattValid || BatteryTag != p->BattTag) return STATUS_NO_SUCH_DEVICE;
    LONG mv = p->Mv, ma = p->Ma, pct = p->Pct;
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    ULONG st = 0;
    if (p->Online) st |= BATTERY_POWER_ON_LINE;
    if (p->Charging) st |= BATTERY_CHARGING;
    else if (ma > 20) st |= BATTERY_DISCHARGING;
    if (pct <= 4 && !p->Online) st |= BATTERY_CRITICAL;
    BatteryStatus->PowerState = st;
    BatteryStatus->Capacity = BATT_DESIGN_MWH * (ULONG)pct / 100;
    BatteryStatus->Voltage = (ULONG)(mv > 0 ? mv : 0);
    /* mW: negativo al descargar, positivo al cargar */
    BatteryStatus->Rate = (LONG)(-(LONGLONG)mv * ma / 1000);
    return STATUS_SUCCESS;
}

static NTSTATUS BqSetStatusNotify(PVOID Context, ULONG BatteryTag, PBATTERY_NOTIFY BatteryNotify)
{
    PMIC_STATE *p = (PMIC_STATE *)Context;
    UNREFERENCED_PARAMETER(BatteryNotify);
    if (!p->BattValid || BatteryTag != p->BattTag) return STATUS_NO_SUCH_DEVICE;
    return STATUS_SUCCESS;   /* el hilo avisa con BatteryClassStatusNotify en cada cambio */
}

static NTSTATUS BqDisableStatusNotify(PVOID Context)
{
    UNREFERENCED_PARAMETER(Context);
    return STATUS_SUCCESS;
}

static NTSTATUS BqSetInformation(PVOID Context, ULONG BatteryTag, BATTERY_SET_INFORMATION_LEVEL Level, PVOID Buffer)
{
    UNREFERENCED_PARAMETER(Context); UNREFERENCED_PARAMETER(BatteryTag);
    UNREFERENCED_PARAMETER(Level); UNREFERENCED_PARAMETER(Buffer);
    return STATUS_NOT_SUPPORTED;
}

NTSTATUS BattInit(PDEVICE_CONTEXT c)
{
    PMIC_STATE *p = &c->Pmic;
    if (!p->ClassLockInit) { KeInitializeMutex(&p->ClassLock, 0); p->ClassLockInit = TRUE; }
    if (!ParamGetB(L"PmicDiag", 1) || !ParamGetB(L"PmicBattery", 1)) {
        HxLog("BAT: batería para Windows desactivada");
        return STATUS_SUCCESS;
    }
    if (p->ClassHandle) return STATUS_SUCCESS;

    BATTERY_MINIPORT_INFO_V1_1 bi;
    RtlZeroMemory(&bi, sizeof(bi));
    bi.MajorVersion = BATTERY_CLASS_MAJOR_VERSION;
    bi.MinorVersion = BATTERY_CLASS_MINOR_VERSION_1;
    bi.Context = p;
    bi.QueryTag = BqQueryTag;
    bi.QueryInformation = BqQueryInformation;
    bi.SetInformation = BqSetInformation;
    bi.QueryStatus = BqQueryStatus;
    bi.SetStatusNotify = BqSetStatusNotify;
    bi.DisableStatusNotify = BqDisableStatusNotify;
    bi.Pdo = WdfDeviceWdmGetPhysicalDevice(c->Device);
    bi.DeviceName = NULL;
    bi.Fdo = WdfDeviceWdmGetDeviceObject(c->Device);
    p->BattTag = 1;

    KeWaitForSingleObject(&p->ClassLock, Executive, KernelMode, FALSE, NULL);
    NTSTATUS s = BatteryClassInitializeDevice((PBATTERY_MINIPORT_INFO)&bi, &p->ClassHandle);
    if (!NT_SUCCESS(s)) p->ClassHandle = NULL;
    KeReleaseMutex(&p->ClassLock, FALSE);
    HxLog("BAT: BatteryClassInitializeDevice = %08X", s);
    return STATUS_SUCCESS;   /* nunca hace fallar al táctil */
}

VOID BattUnload(PDEVICE_CONTEXT c)
{
    PMIC_STATE *p = &c->Pmic;
    if (!p->ClassLockInit) return;
    KeWaitForSingleObject(&p->ClassLock, Executive, KernelMode, FALSE, NULL);
    if (p->ClassHandle) {
        BatteryClassUnload(p->ClassHandle);
        p->ClassHandle = NULL;
    }
    KeReleaseMutex(&p->ClassLock, FALSE);
}

VOID BattNotify(PDEVICE_CONTEXT c)
{
    PMIC_STATE *p = &c->Pmic;
    if (!p->ClassLockInit) return;
    KeWaitForSingleObject(&p->ClassLock, Executive, KernelMode, FALSE, NULL);
    if (p->ClassHandle) BatteryClassStatusNotify(p->ClassHandle);
    KeReleaseMutex(&p->ClassLock, FALSE);
}

NTSTATUS BattIoctl(PDEVICE_CONTEXT c, PIRP Irp)
{
    PMIC_STATE *p = &c->Pmic;
    NTSTATUS s = STATUS_NOT_SUPPORTED;
    if (!p->ClassLockInit) return s;
    KeWaitForSingleObject(&p->ClassLock, Executive, KernelMode, FALSE, NULL);
    if (p->ClassHandle) s = BatteryClassIoctl(p->ClassHandle, Irp);
    KeReleaseMutex(&p->ClassLock, FALSE);
    return s;
}

#else  /* !HX_BATTERY: sin clase de batería; el % y el estado solo van al log */
#include "device.h"
#include "pmic.h"
#include "util.h"
NTSTATUS BattInit(PDEVICE_CONTEXT c) { UNREFERENCED_PARAMETER(c); HxLog("BAT: compilado sin battc.sys (sin icono de batería)"); return STATUS_SUCCESS; }
VOID BattUnload(PDEVICE_CONTEXT c) { UNREFERENCED_PARAMETER(c); }
VOID BattNotify(PDEVICE_CONTEXT c) { UNREFERENCED_PARAMETER(c); }
NTSTATUS BattIoctl(PDEVICE_CONTEXT c, PIRP Irp) { UNREFERENCED_PARAMETER(c); UNREFERENCED_PARAMETER(Irp); return STATUS_NOT_SUPPORTED; }
#endif
