#pragma once
#include "device.h"
/* GPIO del SM6115 por acceso directo (pinctrl-sm6115.c), solo del bloque oeste (0x00500000), que es el que se mapea. */
#define TLMM_CTL(n)         (0x1000u * (n))
#define TLMM_IO(n)          (0x1000u * (n) + 0x4)
#define TLMM_CTL_PULL_MASK      0x3u
#define TLMM_CTL_PULL_UP        0x3u
#define TLMM_CTL_FUNC_SHIFT     2
#define TLMM_CTL_FUNC_MASK      (0xFu << 2)
#define TLMM_CTL_DRV_SHIFT      6
#define TLMM_CTL_DRV_MASK       (0x7u << 6)
#define TLMM_CTL_OE             (1u << 9)
#define TLMM_IO_IN              (1u << 0)

static __forceinline ULONG GpioCtl(PDEVICE_CONTEXT c, ULONG Gpio)
{
    return READ_REGISTER_ULONG((volatile ULONG *)(c->Tlmm + TLMM_CTL(Gpio)));
}

static __forceinline ULONG GpioEntrada(PDEVICE_CONTEXT c, ULONG Gpio)
{
    return READ_REGISTER_ULONG((volatile ULONG *)(c->Tlmm + TLMM_IO(Gpio))) & TLMM_IO_IN;
}
