#pragma once
#include <ntddk.h>
#include <wdf.h>
#include "pmic.h"

/* Contexto del dispositivo T500Pmic. */
typedef struct _DEVICE_CONTEXT {
    WDFDEVICE   Device;
    PUCHAR      Tlmm;      SIZE_T TlmmLen;        /* 0x00500000 (GPIO del bloque oeste), para el I2C por software */
    PUCHAR      Gcc;       SIZE_T GccLen;         /* 0x01400000, para comprobar los relojes del USB */
    PMIC_STATE  Pmic;                             /* pmic.c, battery.c, buttons.c */
    KMUTEX      BbLock;                           /* I2C por software (i2cbb.c) */
} DEVICE_CONTEXT, *PDEVICE_CONTEXT;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(DEVICE_CONTEXT, GetDeviceContext)
