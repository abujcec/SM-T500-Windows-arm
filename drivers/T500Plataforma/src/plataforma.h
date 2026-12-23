#pragma once
#include <ntddk.h>
#include <wdf.h>

/* cpugov.c - gobernador de la CPU */
VOID CpuGovStart(VOID);
VOID CpuGovStop(VOID);
VOID CpuFreqReport(BOOLEAN Full);
extern BOOLEAN g_CpufOff;

/* brillo.c - brillo de la pantalla (DCS por DSI) */
VOID BrilloStart(VOID);
VOID BrilloStop(VOID);

/* common/t500comun.c */
BOOLEAN T500OtroDuenoPmic(VOID);
