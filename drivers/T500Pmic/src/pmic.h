#pragma once
#include <ntddk.h>
#include <vhf.h>

/*
 * pmic — PMI632 (cargador, USB-C y medidor QG) por el árbitro SPMI v5
 * (0x01C40000), EE 0. Ver doc del proyecto claude/pmic-usb-c-carga.md.
 *
 * La UEFI deja el OTG (5 V de salida por el USB-C) siempre encendido y el
 * Type-C en solo SINK. Así el hub/teclado tiene corriente pero la tablet no
 * carga nunca. Este módulo:
 *   - Detecta un cargador (bit VBUS error de 0x150B: entra VBUS externo con el
 *     OTG encendido) -> apaga el OTG (0x1140 = 0) -> la tablet carga.
 *   - Al quitar el cargador (sin USBIN y sin CC) -> enciende el OTG otra vez.
 *   - Da a Windows una batería (clase de batería, battc.sys): % del medidor
 *     CW2017 de Samsung por I2C (0x63), o estimado por la tensión del QG si no
 *     contesta, y si está cargando.
 *   - Al cambiar algo del USB-C (o el OTG) señala el evento
 *     Global\HimaxUsbRescan: una tarea programada lo espera y lanza
 *     "pnputil /scan-devices" (el USB no detecta solo los dispositivos).
 * La única escritura al PMIC es 0x1140 (DCDC_CMD_OTG), como hace Linux.
 *
 * Valores en HKLM\SYSTEM\CurrentControlSet\Services\T500Pmic\Parameters:
 *   PmicDiag    (por defecto 1) 0 = no tocar el PMIC en absoluto.
 *   PmicAuto    (por defecto 1) 0 = solo leer (no cambia el OTG).
 *   UsbMode     (por defecto 1) 1 = Type-C en DRP: 5 V solo cuando hay un periférico (CC),
 *               nada conectado = sin tensión.  0 = como la UEFI: 5 V siempre (menos al cargar).
 *   PmicBattery (por defecto 1) 0 = no dar la batería a Windows.
 *   PmicMs      (por defecto 500) intervalo de sondeo.
 *   PmicRescan  (por defecto 1) 0 = no señalar el reescaneo.
 *   PmicXhci    (por defecto 1) leer PORTSC del xHCI (bit de conectado) para saber cuándo
 *               se enchufa algo; solo si el GDSC y el reloj del USB están encendidos.
 *               XhciGuard: como PmicGuard (si se cuelga, se desactiva solo).
 *   CwBus       (por defecto 0 = probar SE2 y luego SE1) 1 o 2 = solo ese. 9 = no usar el CW2017.
 *   CwGuard/CwBadBus  como AccelGuard: si arrancar el I2C de un bus reinicia la
 *               tablet, ese bus se apunta en CwBadBus y no se vuelve a tocar.
 *   PmicGuard   lo pone el driver antes del primer acceso y lo borra si sale bien.
 *               Si al arrancar sigue puesto, se desactiva solo (PmicDiag=0).
 */

/* Medidor de batería CW2017, por I2C por software (i2cbb.c) en el bus del SE2 (GPIO 6/7). */
typedef struct _CW_BUS {
    ULONG    Bus;
    UCHAR    Addr;        /* 0x63 */
    BOOLEAN  Ok;          /* contesta y da datos válidos */
} CW_BUS;

typedef struct _PMIC_STATE {
    PETHREAD Thread;
    KEVENT   Stop;
    BOOLEAN  Running;
    PUCHAR   Core;     /* 0x01C40000, 0x1100 */
    PUCHAR   Cnfg;     /* 0x01C0A000, 0x1000 */
    PUCHAR   Obsrvr;   /* 0x03E00000, 0x10000 (EE 0) */
    PUCHAR   DcdcRw;   /* canal de escritura del APID del DCDC (0x01E00000 + 0x10000*apid) */
    PUCHAR   TypecRw;  /* canal de escritura del APID del Type-C (solo 0x1544, modo DRP) */
    PUCHAR      ChgrRw, UsbinRw;   /* canales de escritura del cargador (0x10xx) y USBIN (0x13xx) */
    USHORT   Apid[16]; /* APID por periférico de la tabla PmicPeriphs; 0xFFFF = no hay */

    /* Batería para Windows (battery.c). La escribe el hilo y la leen las llamadas de battc. */
    PVOID    ClassHandle;
    KMUTEX   ClassLock;
    BOOLEAN  ClassLockInit;
    volatile LONG BattValid;  /* hay lecturas del QG */
    ULONG    BattTag;
    volatile LONG Mv;         /* tensión, mV */
    volatile LONG Ma;         /* corriente, mA (+ = descarga) */
    volatile LONG Pct;        /* % estimado */
    volatile LONG Online;     /* cargador conectado y OTG apagado */
    volatile LONG Charging;   /* el cargador está cargando */
    volatile LONG TempDc;     /* temperatura en décimas de °C (CW2017), o -9999 */
    volatile LONG PctSrc;     /* 1 = CW2017, 0 = estimado por tensión */
    CW_BUS   Cw;
    PUCHAR   Xhci;            /* controlador USB (dwc3/xHCI 0x04E00000), solo lectura de PORTSC */
    VHFHANDLE BtnVhf;         /* botones (buttons.c) */
    BOOLEAN  BtnStarted;
    PKEVENT  RescanEvent;     /* \BaseNamedObjects\HimaxUsbRescan: lo espera la tarea programada */
    HANDLE   RescanHandle;
} PMIC_STATE;

struct _DEVICE_CONTEXT;
NTSTATUS PmicStart(struct _DEVICE_CONTEXT *Ctx);
VOID     PmicStop (struct _DEVICE_CONTEXT *Ctx);

/* common/t500comun.c */
BOOLEAN T500OtroDuenoPmic(VOID);

/* buttons.c */
NTSTATUS BtnHidCreate(struct _DEVICE_CONTEXT *Ctx);
VOID     BtnHidDelete(struct _DEVICE_CONTEXT *Ctx);
VOID     BtnHidSubmit(struct _DEVICE_CONTEXT *Ctx, UCHAR Now, UCHAR Before);

/* battery.c */
NTSTATUS BattInit  (struct _DEVICE_CONTEXT *Ctx);   /* SelfManagedIoInit */
VOID     BattUnload(struct _DEVICE_CONTEXT *Ctx);   /* SelfManagedIoCleanup */
VOID     BattNotify(struct _DEVICE_CONTEXT *Ctx);   /* cambio de estado */
NTSTATUS BattIoctl (struct _DEVICE_CONTEXT *Ctx, PIRP Irp);  /* STATUS_NOT_SUPPORTED = no es de battc */
