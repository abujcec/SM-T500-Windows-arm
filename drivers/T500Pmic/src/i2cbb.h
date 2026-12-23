#pragma once
#include "device.h"
/* I2C por software en los pines de un SE: 1 = GPIO4/5, 2 = GPIO6/7, 4 = GPIO12/13, 5 = GPIO14/15. */
#define BB_MAX_BUS 5
NTSTATUS BbInit (PDEVICE_CONTEXT Ctx, ULONG Bus);
NTSTATUS BbRead (PDEVICE_CONTEXT Ctx, ULONG Bus, UCHAR Addr, UCHAR Reg, UCHAR *Data, ULONG Len);
NTSTATUS BbWrite(PDEVICE_CONTEXT Ctx, ULONG Bus, UCHAR Addr, UCHAR Reg, const UCHAR *Data, ULONG Len);
BOOLEAN  BbProbe(PDEVICE_CONTEXT Ctx, ULONG Bus, UCHAR Addr);
VOID     BbScan (PDEVICE_CONTEXT Ctx, ULONG Bus);
