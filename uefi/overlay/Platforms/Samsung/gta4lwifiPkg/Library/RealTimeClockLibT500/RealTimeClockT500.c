/**
  RealTimeClockLib del SM-T500: fecha de compilación de la UEFI + segundos desde el encendido.
  T500_BUILD_EPOCH lo pone el flujo de compilación en T500BuildEpoch.h (segundos Unix, UTC).
**/
#include <PiDxe.h>
#include <Library/ArmGenericTimerCounterLib.h>
#include <Library/RealTimeClockLib.h>
#include <Library/TimeBaseLib.h>
#include <Library/TimerLib.h>

#if defined (__has_include)
#if __has_include ("T500BuildEpoch.h")
#include "T500BuildEpoch.h"
#endif
#endif
#ifndef T500_BUILD_EPOCH
#define T500_BUILD_EPOCH  1797811200ULL   /* 2026-12-21 00:00 UTC */
#endif

STATIC INT64  mDesfase;   /* lo que ha pedido SetTime en este arranque */

STATIC
UINT64
Ahora (VOID)
{
  UINT64 Freq = ArmGenericTimerGetTimerFreq ();
  UINT64 Seg  = Freq ? GetPerformanceCounter () / Freq : 0;
  return (UINT64)((INT64)(T500_BUILD_EPOCH + Seg) + mDesfase);
}

EFI_STATUS
EFIAPI
LibGetTime (
  OUT EFI_TIME              *Time,
  OUT EFI_TIME_CAPABILITIES *Capabilities
  )
{
  if (Time == NULL) {
    return EFI_INVALID_PARAMETER;
  }
  if (Capabilities != NULL) {
    Capabilities->Accuracy   = 0;
    Capabilities->Resolution = 1;
    Capabilities->SetsToZero = FALSE;
  }
  EpochToEfiTime ((UINTN)Ahora (), Time);
  Time->Nanosecond = 0;
  Time->TimeZone   = EFI_UNSPECIFIED_TIMEZONE;
  Time->Daylight   = 0;
  return EFI_SUCCESS;
}

EFI_STATUS
EFIAPI
LibSetTime (
  IN EFI_TIME *Time
  )
{
  if (Time == NULL || Time->Year < 2000 || Time->Month < 1 || Time->Month > 12 || Time->Day < 1 || Time->Day > 31) {
    return EFI_INVALID_PARAMETER;
  }
  INT64 Quiere = (INT64)EfiTimeToEpoch (Time);
  if (Time->TimeZone != EFI_UNSPECIFIED_TIMEZONE) {
    Quiere += (INT64)Time->TimeZone * 60;   /* TimeZone = minutos respecto a UTC (UTC = local - TimeZone) */
  }
  mDesfase += Quiere - (INT64)Ahora ();
  return EFI_SUCCESS;
}

EFI_STATUS
EFIAPI
LibGetWakeupTime (
  OUT BOOLEAN  *Enabled,
  OUT BOOLEAN  *Pending,
  OUT EFI_TIME *Time
  )
{
  return EFI_UNSUPPORTED;
}

EFI_STATUS
EFIAPI
LibSetWakeupTime (
  IN  BOOLEAN   Enabled,
  OUT EFI_TIME *Time
  )
{
  return EFI_UNSUPPORTED;
}

EFI_STATUS
EFIAPI
LibRtcInitialize (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE *SystemTable
  )
{
  return EFI_SUCCESS;
}
