#include <ntddk.h>
#include <wdf.h>

#define T500GPU_TAG 'upGT'

static VOID ReadGuardSettings(WDFDRIVER Driver)
{
    WDFKEY key = NULL;
    DECLARE_CONST_UNICODE_STRING(stageName, L"AccelStage");
    DECLARE_CONST_UNICODE_STRING(guardName, L"AccelGuard");
    ULONG stage = 0;
    ULONG guard = 1;

    if (NT_SUCCESS(WdfDriverOpenParametersRegistryKey(Driver, KEY_READ, WDF_NO_OBJECT_ATTRIBUTES, &key))) {
        WdfRegistryQueryULong(key, &stageName, &stage);
        WdfRegistryQueryULong(key, &guardName, &guard);
        WdfRegistryClose(key);
    }

    KdPrintEx((DPFLTR_IHVDRIVER_ID, DPFLTR_INFO_LEVEL,
        "[T500Gpu] Read-only bring-up loaded. AccelStage=%lu AccelGuard=%lu\n",
        stage, guard));
}

static NTSTATUS T500GpuEvtDeviceAdd(
    _In_ WDFDRIVER Driver,
    _Inout_ PWDFDEVICE_INIT DeviceInit)
{
    UNREFERENCED_PARAMETER(Driver);

    WDFDEVICE device;
    NTSTATUS status = WdfDeviceCreate(&DeviceInit, WDF_NO_OBJECT_ATTRIBUTES, &device);
    if (!NT_SUCCESS(status)) {
        KdPrintEx((DPFLTR_IHVDRIVER_ID, DPFLTR_ERROR_LEVEL,
            "[T500Gpu] WdfDeviceCreate failed: 0x%08X\n", status));
        return status;
    }

    KdPrintEx((DPFLTR_IHVDRIVER_ID, DPFLTR_INFO_LEVEL,
        "[T500Gpu] Device added (read-only mode, no MMIO writes).\n"));
    return STATUS_SUCCESS;
}

NTSTATUS DriverEntry(
    _In_ PDRIVER_OBJECT DriverObject,
    _In_ PUNICODE_STRING RegistryPath)
{
    WDF_DRIVER_CONFIG config;
    WDFDRIVER driver;

    WDF_DRIVER_CONFIG_INIT(&config, T500GpuEvtDeviceAdd);
    NTSTATUS status = WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES, &config, &driver);
    if (!NT_SUCCESS(status)) {
        KdPrintEx((DPFLTR_IHVDRIVER_ID, DPFLTR_ERROR_LEVEL,
            "[T500Gpu] WdfDriverCreate failed: 0x%08X\n", status));
        return status;
    }

    ReadGuardSettings(driver);
    return STATUS_SUCCESS;
}
