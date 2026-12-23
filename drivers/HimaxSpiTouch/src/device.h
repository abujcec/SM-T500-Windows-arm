#pragma once
#include <ntddk.h>
#include <wdf.h>
#include <vhf.h>

#define TOUCH_MAX_X        1200   /* FIX_HX_X_RES del driver Android */
#define TOUCH_MAX_Y        2000   /* FIX_HX_Y_RES */
#define TOUCH_MAX_CONTACTS 10     /* FIX_HX_MAX_PT */

/* Bloque máximo que se escribe de una vez (HX_MAX_WRITE_SZ - 4 en Android) */
#define HX_MAX_WRITE_CHUNK (64 * 1024)
/* F2 + cmd + 4 bytes de dirección + datos */
#define HX_TX_BUFFER_SIZE  (HX_MAX_WRITE_CHUNK + 8)

typedef struct _DEVICE_CONTEXT {
    WDFDEVICE   Device;

    /* MMIO (orden de recursos en el SSDT) */
    PUCHAR      GeniSe0;   SIZE_T GeniSe0Len;     /* 0: 0x04A80000 */
    PUCHAR      Tlmm;      SIZE_T TlmmLen;        /* 0x00500000, mínimo 0x80000 */
    PUCHAR      Gcc;       SIZE_T GccLen;         /* 2: 0x01400000 */
    PUCHAR      QupWrap;   SIZE_T QupWrapLen;     /* 3: 0x04AC0000 */

    /* SPI GENI */
    ULONG       SeClkHz;
    ULONG       ClkSel;
    ULONG       TxFifoDepth;      /* en palabras */
    ULONG       FifoWidthBits;
    ULONG       Oversampling;
    KMUTEX      SpiLock;          /* una transacción Himax a la vez */
    PUCHAR      TxBuffer;         /* HX_TX_BUFFER_SIZE, no paginado */

    /* Hilo de trabajo (arranque del táctil + sondeo) */
    PETHREAD    WorkerThread;
    KEVENT      StopEvent;
    /* Interrupción real (desde 2026-12-15): resumen del TLMM, GIC SPI 227, en el _CRS de TSC1 */
    WDFINTERRUPT Interrupt;                     /* NULL = no hay recurso de interrupción: sondeo */
    KEVENT      IrqEvent;                       /* lo señala la DPC cuando GPIO80 tiene flanco */
    volatile LONG IrqCount, IrqAjenas;
    /* Doble toque para despertar (desde 2026-12-17) */
    PVOID       DisplayCb;                      /* PoRegisterPowerSettingCallback (estado de la pantalla) */
    volatile LONG DisplayOff;                   /* 1 = pantalla apagada */
    BOOLEAN     DtEnabled, DtDown, DtTapOk;
    ULONGLONG   DtDownTime, DtUpTime, DtLastRead, DtWakeTime;
    ULONG       SuspModo;      /* Parameters\Suspension: 0 táctil normal + doble toque por software,
                                  1 táctil apagado (sense off) y panel dormido, 2 doble toque nativo (SMWP),
                                  3 = 1 con el ahorro de batería activado y 2 sin él (por defecto) */
    ULONG       SuspAplicado;  /* lo que se ha hecho al apagarse la pantalla (0 = nada) */
    PVOID       AhorroCb;      /* aviso del ahorro de batería (GUID_POWER_SAVING_STATUS) */
    volatile LONG Ahorro;      /* 1 = ahorro de batería activado */
    USHORT      DtX, DtY;
    KEVENT      InitEvent;
    NTSTATUS    InitStatus;

    /* Firmware */
    PUCHAR      Firmware;
    ULONG       FirmwareSize;

    /* HID */
    VHFHANDLE   VhfHandle;
    BOOLEAN     VhfStarted;

    /* Estado */
    BOOLEAN     ChipDetected;
    volatile LONG Orphaned;   /* el hilo de arranque no terminó a tiempo */
    ULONG       Stage;
    ULONG       ResetGpio;    /* Parameters\ResetGpio (por defecto 31) */        /* Parameters\Stage: hasta qué paso llega el arranque */
    BOOLEAN     FirmwareLoaded;
    BOOLEAN     PrevDown[TOUCH_MAX_CONTACTS];
    USHORT      PrevX[TOUCH_MAX_CONTACTS];
    USHORT      PrevY[TOUCH_MAX_CONTACTS];
    UCHAR       UpCount[TOUCH_MAX_CONTACTS];   /* lecturas seguidas sin el dedo (report.c) */
    ULONGLONG   LastReport;                     /* KeQueryInterruptTime del último informe */
    LARGE_INTEGER QpcFreq;
} DEVICE_CONTEXT, *PDEVICE_CONTEXT;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(DEVICE_CONTEXT, GetDeviceContext)
