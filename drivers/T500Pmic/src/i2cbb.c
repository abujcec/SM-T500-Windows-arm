/*
 * i2cbb.c — I2C por software (bit-bang) en los pines de los SE1/SE2 del QUP.
 *   bus 1: GPIO4 = SDA, GPIO5 = SCL      bus 2: GPIO6 = SDA, GPIO7 = SCL
 * Drenador abierto: nivel bajo = OE=1 con salida 0; alto = OE=0 (pull-ups de la placa).
 *
 * Por qué no el SE GENI: el SE2 en modo FIFO se cuelga (en Android usa DMA GPI).  Con los pines
 * como GPIO el medidor CW2017 (0x63, bus 2) contesta bien.  Lo usan el CW2017 (pmic.c) y el
 * acelerómetro (accel_bus_bb.c); c->BbLock serializa los dos hilos.
 */
#include <ntddk.h>
#include <wdf.h>
#include "device.h"
#include "i2cbb.h"
#include "gpio.h"
#include "util.h"

#define BB_US 5   /* medio periodo: ~100 kHz */

typedef struct { ULONG Sda, Scl; ULONG Ctl[2]; BOOLEAN Ready; } BB_BUS;
/* Pares SDA/SCL de los SE del QUP con pines en el bloque WEST del TLMM (pinctrl-bengal.c).
 * El SE3 (GPIO 8/9) está en el bloque EAST, que no está mapeado: no se usa. */
/* SE4 (GPIO12/13) es la UART de depuración y SE5 (GPIO14/15) reinicia la tablet al tocarlo: no se usan. */
static BB_BUS g_Bus[BB_MAX_BUS + 1] = { { 0, 0 }, { 4, 5 }, { 6, 7 }, { 0, 0 }, { 0, 0 }, { 0, 0 } };

static VOID Lo(PDEVICE_CONTEXT c, BB_BUS *b, ULONG i)
{
    WRITE_REGISTER_ULONG((volatile ULONG *)(c->Tlmm + TLMM_CTL(i ? b->Scl : b->Sda)), b->Ctl[i] | TLMM_CTL_OE);
}
static VOID Rel(PDEVICE_CONTEXT c, BB_BUS *b, ULONG i)
{
    WRITE_REGISTER_ULONG((volatile ULONG *)(c->Tlmm + TLMM_CTL(i ? b->Scl : b->Sda)), b->Ctl[i]);
}
static ULONG In(PDEVICE_CONTEXT c, ULONG g) { return GpioEntrada(c, g) & 1; }

#define SDA_LO()  Lo(c, b, 0)
#define SDA_HI()  Rel(c, b, 0)
#define SCL_LO()  Lo(c, b, 1)
#define SDA_IN()  In(c, b->Sda)
#define DLY()     KeStallExecutionProcessor(BB_US)

static BOOLEAN SclHi(PDEVICE_CONTEXT c, BB_BUS *b)
{
    Rel(c, b, 1);
    for (ULONG t = 0; t < 1000; t++) {          /* el esclavo puede alargar el reloj */
        if (In(c, b->Scl)) return TRUE;
        KeStallExecutionProcessor(1);
    }
    return FALSE;
}

static BOOLEAN Start(PDEVICE_CONTEXT c, BB_BUS *b)
{
    SDA_HI(); if (!SclHi(c, b)) return FALSE; DLY();
    SDA_LO(); DLY(); SCL_LO(); DLY();
    return TRUE;
}

static VOID Stop(PDEVICE_CONTEXT c, BB_BUS *b)
{
    SDA_LO(); DLY(); (VOID)SclHi(c, b); DLY(); SDA_HI(); DLY();
}

static BOOLEAN WriteByte(PDEVICE_CONTEXT c, BB_BUS *b, UCHAR v)
{
    for (int i = 7; i >= 0; i--) {
        if (v & (1 << i)) SDA_HI(); else SDA_LO();
        DLY(); if (!SclHi(c, b)) return FALSE; DLY(); SCL_LO();
    }
    SDA_HI(); DLY();
    if (!SclHi(c, b)) return FALSE;
    BOOLEAN ack = SDA_IN() == 0;
    DLY(); SCL_LO(); DLY();
    return ack;
}

static UCHAR ReadByte(PDEVICE_CONTEXT c, BB_BUS *b, BOOLEAN Ack)
{
    UCHAR v = 0;
    SDA_HI();
    for (int i = 7; i >= 0; i--) {
        DLY(); (VOID)SclHi(c, b);
        if (SDA_IN()) v |= (UCHAR)(1 << i);
        DLY(); SCL_LO();
    }
    if (Ack) SDA_LO(); else SDA_HI();
    DLY(); (VOID)SclHi(c, b); DLY(); SCL_LO(); SDA_HI(); DLY();
    return v;
}

static VOID Lock(PDEVICE_CONTEXT c)   { KeWaitForSingleObject(&c->BbLock, Executive, KernelMode, FALSE, NULL); }
static VOID Unlock(PDEVICE_CONTEXT c) { KeReleaseMutex(&c->BbLock, FALSE); }

NTSTATUS BbInit(PDEVICE_CONTEXT c, ULONG Bus)
{
    if (!c->Tlmm || Bus < 1 || Bus > BB_MAX_BUS || !g_Bus[Bus].Sda) return STATUS_INVALID_PARAMETER;
    BB_BUS *b = &g_Bus[Bus];
    NTSTATUS s = STATUS_SUCCESS;
    Lock(c);
    if (!b->Ready) {
        ULONG g[2] = { b->Sda, b->Scl };
        /* Si la UEFI dejó un pin como salida GPIO, lo usa otra cosa: no se toca. */
        for (ULONG i = 0; i < 2; i++) {
            ULONG ctl = GpioCtl(c, g[i]);
            if (((ctl & TLMM_CTL_FUNC_MASK) == 0) && (ctl & TLMM_CTL_OE)) {
                HxLog("I2C%u: GPIO%u es una salida (CTL=%08X); bus descartado", Bus, g[i], ctl);
                Unlock(c);
                return STATUS_DEVICE_CONFIGURATION_ERROR;
            }
        }
        for (ULONG i = 0; i < 2; i++) {
            ULONG ctl = GpioCtl(c, g[i]);
            /* función 0 (GPIO), sin pull interno, fuerza 2 mA, OE=0 */
            b->Ctl[i] = ctl & ~(TLMM_CTL_FUNC_MASK | TLMM_CTL_OE | TLMM_CTL_PULL_MASK | TLMM_CTL_DRV_MASK);
            WRITE_REGISTER_ULONG((volatile ULONG *)(c->Tlmm + TLMM_IO(g[i])), 0);
            WRITE_REGISTER_ULONG((volatile ULONG *)(c->Tlmm + TLMM_CTL(g[i])), b->Ctl[i]);
            HxLog("I2C%u: GPIO%u CTL %08X -> %08X, entrada=%u", Bus, g[i], ctl, b->Ctl[i], In(c, g[i]));
        }
        b->Ready = TRUE;
    }
    /* Recuperación del bus: hasta 9 pulsos de reloj mientras SDA esté abajo. */
    for (ULONG k = 0; k < 9 && !SDA_IN(); k++) { SCL_LO(); DLY(); (VOID)SclHi(c, b); DLY(); }
    Stop(c, b);
    if (!SDA_IN() || !In(c, b->Scl)) {
        HxLog("I2C%u: el bus sigue bloqueado (SDA=%u SCL=%u)", Bus, SDA_IN(), In(c, b->Scl));
        s = STATUS_DEVICE_BUSY;
    }
    Unlock(c);
    return s;
}

NTSTATUS BbRead(PDEVICE_CONTEXT c, ULONG Bus, UCHAR Addr, UCHAR Reg, UCHAR *Data, ULONG Len)
{
    if (Bus < 1 || Bus > BB_MAX_BUS || !g_Bus[Bus].Ready) return STATUS_DEVICE_NOT_READY;
    BB_BUS *b = &g_Bus[Bus];
    KIRQL old;
    NTSTATUS s = STATUS_SUCCESS;
    Lock(c);
    KeRaiseIrql(DISPATCH_LEVEL, &old);
    if (!Start(c, b))                               { s = STATUS_IO_TIMEOUT; goto done; }
    if (!WriteByte(c, b, (UCHAR)(Addr << 1)))       { s = STATUS_NO_SUCH_DEVICE; goto stop; }
    if (!WriteByte(c, b, Reg))                      { s = STATUS_DEVICE_PROTOCOL_ERROR; goto stop; }
    if (!Start(c, b))                               { s = STATUS_IO_TIMEOUT; goto done; }
    if (!WriteByte(c, b, (UCHAR)((Addr << 1) | 1))) { s = STATUS_NO_SUCH_DEVICE; goto stop; }
    for (ULONG i = 0; i < Len; i++) Data[i] = ReadByte(c, b, i + 1 < Len);
stop:
    Stop(c, b);
done:
    KeLowerIrql(old);
    Unlock(c);
    return s;
}

NTSTATUS BbWrite(PDEVICE_CONTEXT c, ULONG Bus, UCHAR Addr, UCHAR Reg, const UCHAR *Data, ULONG Len)
{
    if (Bus < 1 || Bus > BB_MAX_BUS || !g_Bus[Bus].Ready) return STATUS_DEVICE_NOT_READY;
    BB_BUS *b = &g_Bus[Bus];
    KIRQL old;
    NTSTATUS s = STATUS_SUCCESS;
    Lock(c);
    KeRaiseIrql(DISPATCH_LEVEL, &old);
    if (!Start(c, b))                          { s = STATUS_IO_TIMEOUT; goto done; }
    if (!WriteByte(c, b, (UCHAR)(Addr << 1)))  { s = STATUS_NO_SUCH_DEVICE; goto stop; }
    if (!WriteByte(c, b, Reg))                 { s = STATUS_DEVICE_PROTOCOL_ERROR; goto stop; }
    for (ULONG i = 0; i < Len; i++)
        if (!WriteByte(c, b, Data[i]))         { s = STATUS_DEVICE_PROTOCOL_ERROR; goto stop; }
stop:
    Stop(c, b);
done:
    KeLowerIrql(old);
    Unlock(c);
    return s;
}

BOOLEAN BbProbe(PDEVICE_CONTEXT c, ULONG Bus, UCHAR Addr)
{
    if (Bus < 1 || Bus > BB_MAX_BUS || !g_Bus[Bus].Ready) return FALSE;
    BB_BUS *b = &g_Bus[Bus];
    KIRQL old;
    BOOLEAN ack = FALSE;
    Lock(c);
    KeRaiseIrql(DISPATCH_LEVEL, &old);
    if (Start(c, b)) { ack = WriteByte(c, b, (UCHAR)(Addr << 1)); Stop(c, b); }
    KeLowerIrql(old);
    Unlock(c);
    return ack;
}

/* Lista al log las direcciones que contestan (0x08..0x77). Solo direcciones, sin datos. */
VOID BbScan(PDEVICE_CONTEXT c, ULONG Bus)
{
    char line[200]; ULONG n = 0; line[0] = 0;
    for (UCHAR a = 0x08; a < 0x78; a++) {
        if (BbProbe(c, Bus, a) && n < sizeof(line) - 6) {
            line[n++] = ' ';
            line[n++] = "0123456789ABCDEF"[a >> 4];
            line[n++] = "0123456789ABCDEF"[a & 15];
            line[n] = 0;
        }
    }
    HxLog("I2C%u: direcciones que contestan:%s", Bus, n ? line : " ninguna");
}
