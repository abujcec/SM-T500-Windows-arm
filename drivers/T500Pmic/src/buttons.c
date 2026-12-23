/*
 * buttons.c — botones de la tablet como teclado HID virtual (VHF):
 *   Volumen+  (GPIO5 del PM6125, activo bajo)  -> Consumer: Volume Increment
 *   Volumen-  (RESIN del PON del PM6125)       -> Consumer: Volume Decrement
 *   Encendido (KPDPWR del PON del PM6125)      -> Generic Desktop: System Power Down
 * Windows hace con el botón de encendido lo que diga Opciones de energía ("Al presionar el botón de inicio/apagado").
 * pmic.c lee los botones en su bucle y llama a BtnHidSubmit cuando cambian.
 */
#include <ntddk.h>
#include <wdf.h>
#include <vhf.h>
#include "device.h"
#include "pmic.h"
#include "util.h"

static const UCHAR g_BtnDesc[] = {
    0x05, 0x0C,       /* Usage Page (Consumer) */
    0x09, 0x01,       /* Usage (Consumer Control) */
    0xA1, 0x01,       /* Collection (Application) */
    0x85, 0x01,       /*   Report ID 1 */
    0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x02,
    0x09, 0xE9,       /*   Volume Increment */
    0x09, 0xEA,       /*   Volume Decrement */
    0x81, 0x02,       /*   Input (Data,Var,Abs) */
    0x95, 0x06, 0x81, 0x03,  /* relleno */
    0xC0,
    0x05, 0x01,       /* Usage Page (Generic Desktop) */
    0x09, 0x80,       /* Usage (System Control) */
    0xA1, 0x01,       /* Collection (Application) */
    0x85, 0x02,       /*   Report ID 2 */
    0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x01,
    0x09, 0x81,       /*   System Power Down */
    0x81, 0x02,
    0x95, 0x07, 0x81, 0x03,
    0xC0,
};

NTSTATUS BtnHidCreate(PDEVICE_CONTEXT c)
{
    PMIC_STATE *p = &c->Pmic;
    if (p->BtnStarted) return STATUS_SUCCESS;
    VHF_CONFIG cfg;
    VHF_CONFIG_INIT(&cfg, WdfDeviceWdmGetDeviceObject(c->Device), (USHORT)sizeof(g_BtnDesc), (PUCHAR)g_BtnDesc);
    cfg.VhfClientContext = c;
    cfg.VendorID = 0x0C62;
    cfg.ProductID = 0x0B70;
    cfg.VersionNumber = 0x0001;
    NTSTATUS s = VhfCreate(&cfg, &p->BtnVhf);
    HxLog("BTN: VhfCreate = %08X", (ULONG)s);
    if (!NT_SUCCESS(s)) return s;
    s = VhfStart(p->BtnVhf);
    HxLog("BTN: VhfStart = %08X", (ULONG)s);
    if (NT_SUCCESS(s)) p->BtnStarted = TRUE;
    else { VhfDelete(p->BtnVhf, TRUE); p->BtnVhf = NULL; }
    return s;
}

VOID BtnHidDelete(PDEVICE_CONTEXT c)
{
    PMIC_STATE *p = &c->Pmic;
    if (p->BtnVhf) { VhfDelete(p->BtnVhf, TRUE); p->BtnVhf = NULL; }
    p->BtnStarted = FALSE;
}

/* Bits: 0 = Volumen+, 1 = Volumen-, 2 = encendido. Envía los informes que hayan cambiado. */
VOID BtnHidSubmit(PDEVICE_CONTEXT c, UCHAR Now, UCHAR Before)
{
    PMIC_STATE *p = &c->Pmic;
    if (!p->BtnStarted) return;
    UCHAR r[2];
    HID_XFER_PACKET x;
    if ((Now ^ Before) & 3) {
        r[0] = 1; r[1] = Now & 3;
        x.reportId = 1; x.reportBuffer = r; x.reportBufferLen = 2;
        (VOID)VhfReadReportSubmit(p->BtnVhf, &x);
    }
    if ((Now ^ Before) & 4) {
        r[0] = 2; r[1] = (Now >> 2) & 1;
        x.reportId = 2; x.reportBuffer = r; x.reportBufferLen = 2;
        (VOID)VhfReadReportSubmit(p->BtnVhf, &x);
    }
}
