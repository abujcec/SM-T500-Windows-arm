/*
 * accel_bus_bb.c — transporte del acelerómetro con el I2C por software (i2cbb.c), en lugar
 * del SE GENI de accel_bus.c (que en el SE2 se cuelga).  Misma interfaz que accel.h.
 */
#include <ntddk.h>
#include <wdf.h>
#include "device.h"
#include "accel.h"
#include "i2cbb.h"
#include "util.h"

NTSTATUS AccelBusClocks(PDEVICE_CONTEXT c) { UNREFERENCED_PARAMETER(c); return STATUS_SUCCESS; }  /* no hacen falta */
NTSTATUS AccelBusIdent (PDEVICE_CONTEXT c) { UNREFERENCED_PARAMETER(c); return STATUS_SUCCESS; }

NTSTATUS AccelBusPins(PDEVICE_CONTEXT c, BOOLEAN PullUp)
{
    UNREFERENCED_PARAMETER(PullUp);
    return BbInit(c, c->Accel.Bus);
}

NTSTATUS AccelBusInit(PDEVICE_CONTEXT c, ULONG Khz) { UNREFERENCED_PARAMETER(c); UNREFERENCED_PARAMETER(Khz); return STATUS_SUCCESS; }

VOID AccelBusScan(PDEVICE_CONTEXT c) { BbScan(c, c->Accel.Bus); }

NTSTATUS AccelRegWrite(PDEVICE_CONTEXT c, UCHAR Reg, const UCHAR *Data, ULONG Len)
{
    return BbWrite(c, c->Accel.Bus, c->Accel.Addr, Reg, Data, Len);
}

NTSTATUS AccelRegRead(PDEVICE_CONTEXT c, UCHAR Reg, UCHAR *Data, ULONG Len)
{
    return BbRead(c, c->Accel.Bus, c->Accel.Addr, Reg, Data, Len);
}
