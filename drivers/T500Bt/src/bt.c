/*
 * T500Bt - Bluetooth WCN3988 del SM-T500 (SM6115), en el UART SE3, para la pila Bluetooth de Windows.
 *
 *   1. Alimentaciones L16, L17 y L23 (L9 ya esta encendida): se piden a T500Rpm.
 *   2. UART SE3 (GENI) y arranque del chip.
 *   3. Firmware de la propia tablet (C:\Windows\T500Bt\apbtfw11.tlv y apnv11.bin) y paso a 3 Mbaudios.
 *   4. Transporte BTHX: crea el hijo T500Bt\UART_H4, en el que Windows carga su BthMini.
 *
 * Dispositivo ACPI\SMTA0005 (o raiz ROOT\T500Bt).  Registro: C:\Windows\T500Bt.log
 * Parametros (Services\T500Bt\Parameters, REG_DWORD): Encender, Uart, Firmware, Bthx y Rapido = 1; Dormir = 0.
 */
#include <ntddk.h>
#include <wdf.h>
#include <ntstrsafe.h>
#include <bthxddi.h>
#include <bcrypt.h>

#define T500_LOG L"\\SystemRoot\\T500Bt.log"
#include "../../common/t500log.h"
#include "../../common/t500rpm.h"

static VOID GuardarParametro(PCWSTR Nombre, ULONG V);
static volatile LONG g_Parar;

/* TRUE si el chip ya se encendio en este arranque.  Clave volatil: desaparece al reiniciar.  (No se llama "Sesion": asi
 * la llamaba el T500Bt antiguo, que hablaba el mismo con el RPM, y T500Rpm la mira para no abrir el canal dos veces.) */
static BOOLEAN YaHecho(VOID)
{
    UNICODE_STRING us = RTL_CONSTANT_STRING(L"\\Registry\\Machine\\SYSTEM\\CurrentControlSet\\Services\\T500Bt\\Encendido");
    OBJECT_ATTRIBUTES oa;
    HANDLE h;
    ULONG disp = 0;
    InitializeObjectAttributes(&oa, &us, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (!NT_SUCCESS(ZwCreateKey(&h, KEY_READ, &oa, 0, NULL, REG_OPTION_VOLATILE, &disp))) return FALSE;
    ZwClose(h);
    return disp == REG_OPENED_EXISTING_KEY;
}

static VOID Apagar(VOID)
{
    RpmLdo(17, FALSE, 0, 0);
    RpmLdo(16, FALSE, 0, 0);
    RpmLdo(23, FALSE, 0, 0);
}

/* Fase 1: alimentaciones.  Si el chip ya estaba encendido (driver reiniciado o actualizado), se apaga antes para que
 * empiece de cero. */
static BOOLEAN Fase1(VOID)
{
    NTSTATUS st = RpmLdoEspera(16, TRUE, 1800000, 0, 60, &g_Parar);     /* vdd-xtal */
    if (st == STATUS_SUCCESS && YaHecho()) {
        Log("el chip ya estaba encendido: se apaga y se vuelve a encender");
        Apagar();
        Espera(200);
        st = RpmLdo(16, TRUE, 1800000, 0);
    }
    if (st == STATUS_SUCCESS) st = RpmLdo(17, TRUE, 1304000, 0);        /* vdd-core */
    if (st == STATUS_SUCCESS) st = RpmLdo(23, TRUE, 3304000, 0);        /* vdd-pa   */
    if (st != STATUS_SUCCESS) Log("alimentaciones: %08X (mira T500Rpm.log)", st);
    else Log("alimentaciones encendidas");
    return st == STATUS_SUCCESS;
}

/* ---------------- Fase 3: UART del SE3 y primer contacto con el chip ----------------
 * GCC (gcc-sm6115.c): voto 0x7900C bits 6-9 (wrap0 m/s ahb, core, core2x) y 13 (wrap0_s3); CBCR s3 0x1F4D4,
 * RCG s3 0x1F4D8 (DFS en +0x14).  TLMM: GPIO 8-11 en la tesela EAST (0x00D00000 + 0x1000*n), función 1 = qup3
 * (DT: 8 CTS y 11 RX sin pull, 9 RTS pull-down, 10 TX pull-up, 2 mA).  SE3 = 0x04A8C000, wrapper 0x04AC0000.
 * UART como qcom_geni_serial.c en modo FIFO, sin DMA ni interrupción; CTS ignorado, RFR manual "listo".
 * Arranque del WCN3988 como hci_qca.c: pulso 0xC0 a 2400 baudios (a modo de arranque), 0xFC a 115200 (encender,
 * 100 ms), y EDL_PATCH_VER_REQ (01 00 FC 01 19) -> el chip debe contestar 04 0E ... con su versión. */
#define GCC_BASE      0x01400000ull
#define GCC_LEN       0x001F0000
#define GCC_VOTE      0x7900C
#define CBCR_OFF      (1u << 31)
#define S3_CBCR       0x1F4D4
#define S3_RCGR       0x1F4D8
#define TLMM_EAST     0x00D00000ull
#define SE3_BASE      0x04A8C000ull
#define QUP0_WRAP     0x04AC0000ull

#define GENI_FORCE_DEFAULT_REG 0x020
#define GENI_OUTPUT_CTRL      0x024
#define SE_GENI_CGC_CTRL      0x028
#define SE_GENI_STATUS        0x040
#define GENI_SER_M_CLK_CFG    0x048
#define GENI_SER_S_CLK_CFG    0x04C
#define GENI_FW_REVISION_RO   0x068
#define SE_GENI_CLK_SEL       0x07C
#define SE_UART_LOOPBACK_CFG  0x22C
#define SE_GENI_DMA_MODE_EN   0x258
#define SE_UART_TX_TRANS_CFG  0x25C
#define SE_GENI_TX_PACKING_CFG0 0x260
#define SE_GENI_TX_PACKING_CFG1 0x264
#define SE_UART_TX_WORD_LEN   0x268
#define SE_UART_TX_STOP_BIT_LEN 0x26C
#define SE_UART_TX_TRANS_LEN  0x270
#define SE_UART_RX_TRANS_CFG  0x280
#define SE_GENI_RX_PACKING_CFG0 0x284
#define SE_GENI_RX_PACKING_CFG1 0x288
#define SE_UART_RX_WORD_LEN   0x28C
#define SE_UART_RX_STALE_CNT  0x294
#define SE_UART_TX_PARITY_CFG 0x2A4
#define SE_UART_RX_PARITY_CFG 0x2A8
#define SE_UART_MANUAL_RFR    0x2AC
#define SE_GENI_M_CMD0        0x600
#define SE_GENI_M_CMD_CTRL_REG 0x604
#define SE_GENI_M_IRQ_STATUS  0x610
#define SE_GENI_M_IRQ_CLEAR   0x618
#define SE_GENI_S_CMD0        0x630
#define SE_GENI_S_CMD_CTRL_REG 0x634
#define SE_GENI_S_IRQ_STATUS  0x640
#define SE_GENI_S_IRQ_CLEAR   0x648
#define SE_GENI_TX_FIFOn      0x700
#define SE_GENI_RX_FIFOn      0x780
#define SE_GENI_TX_FIFO_STATUS 0x800
#define SE_GENI_RX_FIFO_STATUS 0x804
#define SE_GENI_RX_WATERMARK_REG 0x810
#define SE_GENI_RX_RFR_WATERMARK_REG 0x814
#define SE_DMA_TX_IRQ_CLR     0xC44
#define SE_DMA_RX_IRQ_CLR     0xD44
#define SE_GSI_EVENT_EN       0xE18
#define SE_IRQ_EN             0xE1C
#define SE_HW_PARAM_0         0xE24
#define SE_DMA_GENERAL_CFG    0xE30

typedef struct _UART {
    PUCHAR Gcc, Tlmm, Se, Wrap;
    ULONG ClkHz, ClkSel, Ovs, Depth;
} UART;

#define SRD(u, o)    READ_REGISTER_ULONG((PULONG)((u)->Se + (o)))
#define SWR(u, o, v) WRITE_REGISTER_ULONG((PULONG)((u)->Se + (o)), (v))
#define GRD(u, o)    READ_REGISTER_ULONG((PULONG)((u)->Gcc + (o)))
#define GWR(u, o, v) WRITE_REGISTER_ULONG((PULONG)((u)->Gcc + (o)), (v))
#define TCTL(n)      (0x1000u * (n))
#define TRD(u, o)    READ_REGISTER_ULONG((PULONG)((u)->Tlmm + (o)))
#define TWR(u, o, v) WRITE_REGISTER_ULONG((PULONG)((u)->Tlmm + (o)), (v))

static BOOLEAN RamaEncendida(UART *u, ULONG Cbcr, PCSTR Nom)
{
    for (ULONG i = 0; i < 200; i++) {
        if (!(GRD(u, Cbcr) & CBCR_OFF)) return TRUE;
        KeStallExecutionProcessor(5);
    }
    Log("UART: reloj %s sigue apagado (CBCR %08X)", Nom, GRD(u, Cbcr));
    return FALSE;
}

/* Frecuencia de un nivel DFS (clk_rcg2_dfs_populate_freq).  0 si la fuente es desconocida. */
static ULONG FrecNivel(UART *u, ULONG l, PULONG Cfg)
{
    static const ULONG fuente[8] = { 19200000, 600000000, 300000000, 0, 0, 0, 0, 0 };
    ULONG cfg = GRD(u, S3_RCGR + 0x1C + 4 * l), src = (cfg >> 8) & 7, div = cfg & 0x1F, mode = (cfg >> 12) & 3;
    ULONGLONG f = fuente[src];
    *Cfg = cfg;
    if (!f) return 0;
    if (div) f = f * 2 / (div + 1);
    if (mode) {
        ULONG m = GRD(u, S3_RCGR + 0x5C + 4 * l) & 0xFFFF, n = ((~GRD(u, S3_RCGR + 0x9C + 4 * l)) & 0xFFFF) + m;
        if (!n) return 0;
        f = f * m / n;
    }
    return (ULONG)f;
}

/* RCG del SE3 sin DFS: fuente 2 (GPLL0_OUT_AUX2, 300 MHz) * M / N.  Valores de la tabla de gcc-sm6115.c. */
static BOOLEAN RelojSe3(UART *u, ULONG M, ULONG N, ULONG Hz)
{
    GWR(u, S3_RCGR + 8, M);
    GWR(u, S3_RCGR + 12, (~(N - M)) & 0xFFFF);
    GWR(u, S3_RCGR + 16, (~N) & 0xFFFF);
    GWR(u, S3_RCGR + 4, (2u << 8) | (2u << 12));     /* fuente 2, sin predivisor, MND dual edge */
    GWR(u, S3_RCGR, GRD(u, S3_RCGR) | 1);
    for (ULONG i = 0; i < 500 && (GRD(u, S3_RCGR) & 1); i++) KeStallExecutionProcessor(1);
    if (GRD(u, S3_RCGR) & 1) { Log("UART: el RCG s3 no acepta %u Hz", Hz); return FALSE; }
    u->ClkHz = Hz; u->ClkSel = 0;
    Log("UART: RCG s3 programado a %u Hz (CMD %08X)", Hz, GRD(u, S3_RCGR));
    return TRUE;
}

static BOOLEAN Relojes(UART *u)
{
    GWR(u, GCC_VOTE, GRD(u, GCC_VOTE) | (0xFu << 6));
    if (!RamaEncendida(u, 0x1F004, "m_ahb") || !RamaEncendida(u, 0x1F008, "s_ahb") ||
        !RamaEncendida(u, 0x1F00C, "core") || !RamaEncendida(u, 0x1F014, "core_2x")) return FALSE;
    ULONG dfs = GRD(u, S3_RCGR + 0x14) & 1;
    Log("UART: RCG s3 CMD %08X CFG %08X DFS %u", GRD(u, S3_RCGR), GRD(u, S3_RCGR + 4), dfs);
    u->ClkHz = 0;
    if (dfs) {
        for (ULONG l = 0; l < 8; l++) {
            ULONG cfg, f = FrecNivel(u, l, &cfg);
            Log("UART: DFS nivel %u CFG %08X -> %u Hz", l, cfg, f);
            if (f && f % 3686400 == 0 && (!u->ClkHz || f < u->ClkHz)) { u->ClkHz = f; u->ClkSel = l; }
        }
        if (!u->ClkHz) { Log("UART: ningun nivel DFS sirve para 115200"); return FALSE; }
    } else {
        /* 7,3728 MHz = GPLL0_OUT_AUX2 (300 MHz) * 384 / 15625, como la tabla de Linux */
        if (!RelojSe3(u, 384, 15625, 7372800)) return FALSE;
    }
    GWR(u, GCC_VOTE, GRD(u, GCC_VOTE) | (1u << 13));
    if (!RamaEncendida(u, S3_CBCR, "wrap0_s3")) return FALSE;
    Log("UART: relojes del SE3 encendidos, %u Hz (nivel %u)", u->ClkHz, u->ClkSel);
    return TRUE;
}

static VOID Baudios(UART *u, ULONG Baud)
{
    ULONG f = Baud * u->Ovs, div = (u->ClkHz + f - 1) / f, cfg = (div << 4) | 1;
    SWR(u, SE_GENI_CLK_SEL, u->ClkSel);
    SWR(u, GENI_SER_M_CLK_CFG, cfg);
    SWR(u, GENI_SER_S_CLK_CFG, cfg);
    Log("UART: %u baudios (div %u, real %u)", Baud, div, u->ClkHz / (u->Ovs * div));
}

static BOOLEAN g_Drenar;             /* durante la carga y el transporte: recoger RX mientras se transmite */
static VOID RxLlenar(UART *u);

static BOOLEAN UartTx(UART *u, const UCHAR *b, ULONG n)
{
    SWR(u, SE_GENI_M_IRQ_CLEAR, 0xFFFFFFFF);
    SWR(u, SE_UART_TX_TRANS_LEN, n);
    SWR(u, SE_GENI_M_CMD0, 1u << 27);              /* UART_START_TX */
    for (ULONG i = 0; i < n; i += 4) {
        ULONG w = 0, t = 0;
        for (ULONG k = 0; k < 4 && i + k < n; k++) w |= (ULONG)b[i + k] << (8 * k);
        while ((SRD(u, SE_GENI_TX_FIFO_STATUS) & 0x0FFFFFFF) >= u->Depth) {
            if (++t > 50000) goto fallo;           /* 500 ms con la FIFO llena: el chip no deja enviar (CTS) */
            if (g_Drenar) RxLlenar(u);
            KeStallExecutionProcessor(10);
        }
        SWR(u, SE_GENI_TX_FIFOn, w);
    }
    for (ULONG t = 0; t < 25000; t++) {            /* hasta 500 ms */
        if (SRD(u, SE_GENI_M_IRQ_STATUS) & 1) { SWR(u, SE_GENI_M_IRQ_CLEAR, 0xFFFFFFFF); return TRUE; }
        if (g_Drenar) RxLlenar(u);
        KeStallExecutionProcessor(20);
    }
fallo:
    Log("UART: TX sin terminar (M_IRQ %08X GENI_STATUS %08X)", SRD(u, SE_GENI_M_IRQ_STATUS), SRD(u, SE_GENI_STATUS));
    SWR(u, SE_GENI_M_CMD_CTRL_REG, 2);              /* abortar */
    KeStallExecutionProcessor(1000);
    SWR(u, SE_GENI_M_IRQ_CLEAR, 0xFFFFFFFF);
    return FALSE;
}

/* Recoge lo que llegue durante Ms milisegundos. */
static ULONG UartRx(UART *u, UCHAR *b, ULONG Max, ULONG Ms)
{
    ULONG n = 0;
    for (ULONG t = 0; t < Ms; t++) {
        ULONG st = SRD(u, SE_GENI_RX_FIFO_STATUS), wc = st & 0x1FFFFFF;
        for (ULONG i = 0; i < wc; i++) {
            ULONG w = SRD(u, SE_GENI_RX_FIFOn), nb = 4;
            if (i == wc - 1 && (st & 0x80000000u)) { nb = (st >> 28) & 7; if (!nb) nb = 4; }
            for (ULONG k = 0; k < nb && n < Max; k++) b[n++] = (UCHAR)(w >> (8 * k));
        }
        if (wc) SWR(u, SE_GENI_S_IRQ_CLEAR, 0xFFFFFFFF);
        Espera(1);
    }
    return n;
}

static VOID LogHex(PCSTR Que, const UCHAR *b, ULONG n)
{
    CHAR s[3 * 48 + 8];
    ULONG k = 0;
    s[0] = 0;
    for (ULONG i = 0; i < n && i < 48; i++) {
        RtlStringCbPrintfA(s + k, sizeof(s) - k, "%02X ", b[i]);
        k += 3;
    }
    Log("%s (%u bytes): %s%s", Que, n, s, n > 48 ? "..." : "");
}

/* ---------------- Fase 4: carga del firmware (como btqca.c, WCN3988) ----------------
 * Parche apbtfw11.tlv y configuración apnv11.bin, de \SystemRoot\T500Bt\.  Se mandan en trozos de 243 bytes con
 * la orden de fabricante 0xFC00 [0x1E, longitud, datos].  El parche tiene download_mode 3 (sin respuesta salvo
 * el último trozo); la NVM contesta cada trozo con 04 FF 03 00 04 <resultado>.
 * En la NVM (etiquetas de 12 bytes de cabecera): 17 = HCI (datos[0] bit7 = in-band sleep, datos[2] = baudios,
 * 0x11 = 3,2 M), 27 = deep sleep.  Aquí se quitan el in-band sleep y el deep sleep (el driver aún no los maneja)
 * y se dejan 115200 baudios.  Durante la carga se respeta CTS (control de flujo por hardware). */
static UCHAR g_Rb[8192];
static ULONG g_Rn;

static VOID RxLlenar(UART *u)
{
    ULONG st = SRD(u, SE_GENI_RX_FIFO_STATUS), wc = st & 0x1FFFFFF;
    if (g_Rn + 4 * wc > sizeof(g_Rb)) return;      /* sin sitio: se queda en la FIFO y RFR frena al chip */
    for (ULONG i = 0; i < wc; i++) {
        ULONG w = SRD(u, SE_GENI_RX_FIFOn), nb = 4;
        if (i == wc - 1 && (st & 0x80000000u)) { nb = (st >> 28) & 7; if (!nb) nb = 4; }
        for (ULONG k = 0; k < nb && g_Rn < sizeof(g_Rb); k++) g_Rb[g_Rn++] = (UCHAR)(w >> (8 * k));
    }
    if (wc) SWR(u, SE_GENI_S_IRQ_CLEAR, 0xFFFFFFFF);
}

/* Siguiente evento HCI (sin el 0x04): Ev[0] = código, Ev[1] = longitud, datos.  0 si no llega en Ms. */
static ULONG LeerEvento(UART *u, UCHAR *Ev, ULONG Max, ULONG Ms)
{
    for (ULONG t = 0; ; t++) {
        RxLlenar(u);
        while (g_Rn && g_Rb[0] != 0x04) {          /* basura (p. ej. el 00 del encendido) o in-band sleep */
            UCHAR c = g_Rb[0], ack = 0xFC;
            RtlMoveMemory(g_Rb, g_Rb + 1, --g_Rn);
            if (c == 0xFD) UartTx(u, &ack, 1);
            else if (c != 0xFE && c != 0xFC) Log("FW: byte suelto %02X", c);
        }
        if (g_Rn >= 3 && g_Rn >= 3u + g_Rb[2]) {
            ULONG n = 2u + g_Rb[2];
            if (n > Max) n = Max;
            RtlCopyMemory(Ev, g_Rb + 1, n);
            g_Rn -= 3u + g_Rb[2];
            RtlMoveMemory(g_Rb, g_Rb + 3 + Ev[1], g_Rn);
            return n;
        }
        if (t >= Ms) return 0;
        Espera(1);
    }
}

static BOOLEAN EnviarCmd(UART *u, USHORT Op, const UCHAR *P, ULONG N)
{
    UCHAR b[260];
    b[0] = 0x01; b[1] = (UCHAR)Op; b[2] = (UCHAR)(Op >> 8); b[3] = (UCHAR)N;
    RtlCopyMemory(b + 4, P, N);
    return UartTx(u, b, N + 4);
}

/* Espera el VSE de un trozo: FF 03 00 04 <resultado>.  Los Command Complete se ignoran. */
static BOOLEAN EsperaTrozo(UART *u, ULONG Ms, ULONG Seg)
{
    UCHAR ev[260];
    for (ULONG i = 0; i < 4; i++) {
        ULONG n = LeerEvento(u, ev, sizeof(ev), Ms);
        if (!n) { Log("FW: trozo %u sin respuesta", Seg); return FALSE; }
        if (ev[0] == 0xFF && n >= 5 && ev[2] == 0x00 && ev[3] == 0x04) {
            if (ev[4]) { Log("FW: trozo %u resultado %02X", Seg, ev[4]); return FALSE; }
            return TRUE;
        }
        if (ev[0] != 0x0E) LogHex("FW: evento inesperado", ev, n);
    }
    return FALSE;
}

static PUCHAR LeerFichero(PCWSTR Ruta, PULONG Len)
{
    UNICODE_STRING us;
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK io;
    FILE_STANDARD_INFORMATION fi;
    HANDLE h;
    PUCHAR b = NULL;
    RtlInitUnicodeString(&us, Ruta);
    InitializeObjectAttributes(&oa, &us, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (!NT_SUCCESS(ZwCreateFile(&h, GENERIC_READ | SYNCHRONIZE, &oa, &io, NULL, 0, FILE_SHARE_READ, FILE_OPEN,
                                 FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE, NULL, 0))) {
        Log("FW: no se puede abrir %ws", Ruta);
        return NULL;
    }
    if (NT_SUCCESS(ZwQueryInformationFile(h, &io, &fi, sizeof(fi), FileStandardInformation)) &&
        fi.EndOfFile.QuadPart > 0 && fi.EndOfFile.QuadPart < 1024 * 1024) {
        *Len = (ULONG)fi.EndOfFile.QuadPart;
        b = (PUCHAR)ExAllocatePool2(POOL_FLAG_NON_PAGED, *Len, 'tB05');
        if (b && !NT_SUCCESS(ZwReadFile(h, NULL, NULL, NULL, &io, b, *Len, NULL, NULL))) { ExFreePoolWithTag(b, 'tB05'); b = NULL; }
    }
    ZwClose(h);
    if (b) Log("FW: %ws (%u bytes)", Ruta, *Len);
    return b;
}

/* ---- Direccion Bluetooth propia de cada tablet ----
 * La de la NVM sale de /vendor y es igual en todas.  La primera vez se inventa una al azar (bit "administrada
 * localmente") y se guarda en Parameters\Direccion ("02:11:22:33:44:55"); se puede cambiar a mano.  Si no hay
 * manera de tener una, se deja la de la NVM. */
static UCHAR g_Dir[6];                /* en orden de lectura: g_Dir[0] es el primer byte escrito */
static BOOLEAN g_DirOk;
static ULONG g_Dormir = 0;

static LONG Hex(WCHAR c)
{
    if (c >= L'0' && c <= L'9') return c - L'0';
    if (c >= L'a' && c <= L'f') return c - L'a' + 10;
    if (c >= L'A' && c <= L'F') return c - L'A' + 10;
    return -1;
}

static BOOLEAN DirValida(const UCHAR *d)
{
    ULONG lap = ((ULONG)d[3] << 16) | ((ULONG)d[4] << 8) | d[5], o = 0;
    for (ULONG i = 0; i < 6; i++) o |= d[i];
    return o && !(d[0] & 1) && !(lap >= 0x9E8B00 && lap <= 0x9E8B3F);   /* LAP reservados para busquedas */
}

static VOID DireccionPropia(VOID)
{
    WDFKEY k;
    WCHAR b[24];
    UNICODE_STRING us, nom = RTL_CONSTANT_STRING(L"Direccion");
    USHORT len = 0;
    if (!NT_SUCCESS(WdfDriverOpenParametersRegistryKey(WdfGetDriver(), KEY_QUERY_VALUE | KEY_SET_VALUE, WDF_NO_OBJECT_ATTRIBUTES, &k))) {
        Log("DIR: no se puede abrir Parameters; se deja la direccion de la NVM");
        return;
    }
    RtlZeroMemory(b, sizeof(b));
    us.Buffer = b; us.Length = 0; us.MaximumLength = sizeof(b) - sizeof(WCHAR);
    if (NT_SUCCESS(WdfRegistryQueryUnicodeString(k, &nom, &len, &us))) {
        BOOLEAN bien = (us.Length / sizeof(WCHAR) == 17);
        for (ULONG i = 0; bien && i < 6; i++) {
            LONG h = Hex(b[3 * i]), l = Hex(b[3 * i + 1]);
            if (h < 0 || l < 0 || (i < 5 && b[3 * i + 2] != L':')) bien = FALSE;
            else g_Dir[i] = (UCHAR)((h << 4) | l);
        }
        if (bien && DirValida(g_Dir)) { g_DirOk = TRUE; Log("DIR: direccion guardada"); }
        else Log("DIR: Parameters\\Direccion no es valida (formato 02:11:22:33:44:55); se deja la de la NVM");
    } else {
        for (ULONG i = 0; i < 4 && !g_DirOk; i++) {
            if (!NT_SUCCESS(BCryptGenRandom(NULL, g_Dir, 6, BCRYPT_USE_SYSTEM_PREFERRED_RNG))) break;
            g_Dir[0] = (UCHAR)((g_Dir[0] & ~1) | 2);
            g_DirOk = DirValida(g_Dir);
        }
        if (g_DirOk) {
            NTSTATUS st = RtlStringCbPrintfW(b, sizeof(b), L"%02X:%02X:%02X:%02X:%02X:%02X",
                                             g_Dir[0], g_Dir[1], g_Dir[2], g_Dir[3], g_Dir[4], g_Dir[5]);
            RtlInitUnicodeString(&us, b);
            if (NT_SUCCESS(st)) st = WdfRegistryAssignUnicodeString(k, &nom, &us);
            /* sin guardar cambiaria en cada arranque y se perderian los emparejamientos */
            if (!NT_SUCCESS(st)) { g_DirOk = FALSE; Log("DIR: no se pudo guardar (%08X); se deja la de la NVM", st); }
            else Log("DIR: primera vez, direccion nueva creada y guardada");
        } else Log("DIR: sin numeros al azar; se deja la de la NVM");
    }
    WdfRegistryClose(k);
}

static VOID GuardarParametro(PCWSTR Nombre, ULONG V)
{
    WDFKEY k;
    UNICODE_STRING n;
    RtlInitUnicodeString(&n, Nombre);
    if (NT_SUCCESS(WdfDriverOpenParametersRegistryKey(WdfGetDriver(), KEY_SET_VALUE, WDF_NO_OBJECT_ATTRIBUTES, &k))) {
        WdfRegistryAssignULong(k, &n, V);
        ZwFlushKey(WdfRegistryWdmGetHandle(k));     /* que quede en el disco aunque la tablet se cuelgue */
        WdfRegistryClose(k);
    }
}

static VOID AjustarNvm(PUCHAR d, ULONG n, UCHAR Vel)
{
    ULONG o = 4, tl, len;
    if (n < 8) return;
    tl = *(PULONG)d;
    if ((tl & 0xFF) == 4) { tl = *(PULONG)(d + 4); o = 8; }
    if ((tl & 0xFF) != 2) return;
    len = tl >> 8;
    if (o + len > n) return;
    for (ULONG i = 0; i + 12 <= len; ) {
        USHORT id = *(PUSHORT)(d + o + i), tlen = *(PUSHORT)(d + o + i + 2);
        PUCHAR v = d + o + i + 12;
        if (i + 12 + tlen > len) break;
        if (id == 2 && tlen == 6) Log("FW: NVM direccion BT %02X:%02X:%02X:%02X:%02X:%02X", v[5], v[4], v[3], v[2], v[1], v[0]);
        if (id == 2 && tlen == 6 && g_DirOk) for (ULONG q = 0; q < 6; q++) v[q] = g_Dir[5 - q];
        if (id == 17 && tlen >= 3) {
            Log("FW: NVM HCI antes %02X %02X %02X", v[0], v[1], v[2]);
            if (g_Dormir) v[0] |= 0x80; else v[0] &= ~0x80;      /* in-band sleep */
            v[2] = Vel;        /* 0 = 115200, 14 = 3000000 (enum qca_baudrate) */
        }
        if (id == 27 && tlen >= 1) { Log("FW: NVM deep sleep antes %02X", v[0]); if (g_Dormir) v[0] |= 0x01; else v[0] &= ~0x01; }
        i += 12 + tlen;
    }
}

static BOOLEAN Descargar(UART *u, PUCHAR d, ULONG n, BOOLEAN SinRespuesta, PCSTR Nom)
{
    ULONG seg = 0;
    LARGE_INTEGER t0, t1;
    KeQuerySystemTime(&t0);
    for (ULONG off = 0; off < n; seg++) {
        ULONG sz = (n - off > 243) ? 243 : n - off;
        BOOLEAN ultimo = (off + sz >= n) || sz < 243;
        UCHAR p[245];
        p[0] = 0x1E; p[1] = (UCHAR)sz;
        RtlCopyMemory(p + 2, d + off, sz);
        if (!EnviarCmd(u, 0xFC00, p, sz + 2)) { Log("FW: %s trozo %u: fallo al enviar", Nom, seg); return FALSE; }
        if (!SinRespuesta || ultimo) {
            if (!EsperaTrozo(u, 2000, seg)) { Log("FW: %s se para en el trozo %u", Nom, seg); return FALSE; }
        } else {
            UCHAR ev[64];
            ULONG k = LeerEvento(u, ev, sizeof(ev), 0);
            if (k && ev[0] != 0x0E) LogHex("FW: evento durante la carga", ev, k);
        }
        off += sz;
        if (seg % 200 == 0) Log("FW: %s %u/%u bytes", Nom, off, n);
    }
    KeQuerySystemTime(&t1);
    Log("FW: %s cargado: %u trozos en %u ms", Nom, seg, (ULONG)((t1.QuadPart - t0.QuadPart) / 10000));
    return TRUE;
}

/* Espera el Command Complete (0x0E) o Command Status (0x0F) de Op.  Los demás eventos se apuntan y se tiran. */
static ULONG EsperaCmd(UART *u, USHORT Op, UCHAR *Ev, ULONG Max, ULONG Ms)
{
    for (ULONG i = 0; i < 8; i++) {
        ULONG n = LeerEvento(u, Ev, Max, Ms);
        if (!n) return 0;
        if (Ev[0] == 0x0E && n >= 5 && (Ev[3] | (Ev[4] << 8)) == Op) return n;
        if (Ev[0] == 0x0F && n >= 6 && (Ev[4] | (Ev[5] << 8)) == Op) return n;
        LogHex("FW: evento suelto", Ev, n);
    }
    return 0;
}

/* Arranque del chip como hci_qca.c: 0xC0 a 2400 (a modo de arranque) y 0xFC a 115200.  Reloj a 7,3728 MHz. */
static VOID Reencender(UART *u)
{
    UCHAR c = 0xC0;
    g_Drenar = FALSE;
    RelojSe3(u, 384, 15625, 7372800);
    SWR(u, SE_UART_TX_TRANS_CFG, 2);
    SWR(u, SE_UART_MANUAL_RFR, 0x80000000u | 1);
    Baudios(u, 2400);
    UartTx(u, &c, 1);
    Espera(10);
    Baudios(u, 115200);
    c = 0xFC;
    UartTx(u, &c, 1);
    Espera(150);
    g_Rn = 0; RxLlenar(u); g_Rn = 0;
}

/* 3 Mbaudios (qca_set_speed de hci_qca.c): orden 0xFC48 [14] a la velocidad vieja, cambiar la nuestra y comprobar.
 * Se usa 3 M y no los 3,2 M de Android porque 48 MHz / 16 sale exacto con un reloj de SE de tension baja. */
static BOOLEAN SubirVelocidad(UART *u)
{
    static const UCHAR vel = 14, ver = 0x19;
    UCHAR ev[260];
    SWR(u, SE_UART_TX_TRANS_CFG, 2);                   /* sin CTS */
    SWR(u, SE_UART_MANUAL_RFR, 0x80000000u | 2);       /* RFR: no listo */
    if (!EnviarCmd(u, 0xFC48, &vel, 1)) return FALSE;
    Espera(10);
    if (!RelojSe3(u, 4, 25, 48000000)) return FALSE;
    Baudios(u, 3000000);
    SWR(u, SE_UART_TX_TRANS_CFG, 0);
    SWR(u, SE_UART_MANUAL_RFR, 0);
    Espera(20);
    RxLlenar(u);
    if (g_Rn) LogHex("FW: tras el cambio de velocidad llega", g_Rb, g_Rn);
    g_Rn = 0;
    EnviarCmd(u, 0xFC00, &ver, 1);
    for (ULONG i = 0; i < 4; i++) {
        ULONG n = LeerEvento(u, ev, sizeof(ev), 500);
        if (!n) break;
        LogHex("FW: a 3 M contesta", ev, n);
        if (ev[0] == 0xFF && n >= 6 && ev[2] == 0x00 && ev[3] == 0x02) {
            while (LeerEvento(u, ev, sizeof(ev), 20)) { }
            return TRUE;
        }
    }
    Log("FW: el chip no contesta a 3 Mbaudios");
    return FALSE;
}

static BOOLEAN Fase4(UART *u, BOOLEAN Rapido)
{
    ULONG lp = 0, ln = 0, n;
    BOOLEAN ok = FALSE;
    PUCHAR pat = LeerFichero(L"\\SystemRoot\\T500Bt\\apbtfw11.tlv", &lp);
    PUCHAR nvm = LeerFichero(L"\\SystemRoot\\T500Bt\\apnv11.bin", &ln);
    UCHAR ev[260];
    if (!pat || !nvm) { Log("FW: faltan los ficheros en C:\\Windows\\T500Bt"); goto fin; }
    Log("FW: parche: tipo %u, modo de descarga %u, producto %04X, ROM %04X", pat[0], pat[14], *(PUSHORT)(pat + 16), *(PUSHORT)(pat + 18));
    g_Rn = 0;
    SWR(u, SE_UART_TX_TRANS_CFG, 0);           /* respetar CTS */
    SWR(u, SE_UART_MANUAL_RFR, 0);             /* RFR automático */
    g_Drenar = TRUE;
    if (Rapido && !SubirVelocidad(u)) goto fin;
    if (!Descargar(u, pat, lp, pat[14] == 3 || pat[14] == 1, "parche")) goto fin;
    Espera(10);
    if (!g_DirOk) DireccionPropia();
    AjustarNvm(nvm, ln, Rapido ? 14 : 0);
    if (!Descargar(u, nvm, ln, FALSE, "NVM")) goto fin;
    Espera(50);
    while ((n = LeerEvento(u, ev, sizeof(ev), 20)) != 0) LogHex("FW: pendiente", ev, n);
    EnviarCmd(u, 0x0C03, NULL, 0);
    n = EsperaCmd(u, 0x0C03, ev, sizeof(ev), 1000);
    LogHex("FW: HCI_Reset ->", ev, n);
    if (!n || ev[5] != 0) goto fin;
    EnviarCmd(u, 0x1001, NULL, 0);
    n = EsperaCmd(u, 0x1001, ev, sizeof(ev), 1000);
    if (n >= 14 && ev[5] == 0)
        Log("FW: HCI %u rev %04X, LMP %u subversion %04X, fabricante %04X",
            ev[6], *(PUSHORT)(ev + 7), ev[9], *(PUSHORT)(ev + 12), *(PUSHORT)(ev + 10));
    else LogHex("FW: version local ->", ev, n);
    EnviarCmd(u, 0x1009, NULL, 0);
    n = EsperaCmd(u, 0x1009, ev, sizeof(ev), 1000);
    if (n >= 12 && ev[5] == 0)
        Log("FW: direccion BT del chip %02X:%02X:%02X:%02X:%02X:%02X", ev[11], ev[10], ev[9], ev[8], ev[7], ev[6]);
    else LogHex("FW: Read_BD_ADDR ->", ev, n);
    ok = TRUE;
fin:
    if (pat) ExFreePoolWithTag(pat, 'tB05');
    if (nvm) ExFreePoolWithTag(nvm, 'tB05');
    return ok;
}

static ULONG g_Firmware = 1, g_Rapido = 1;

static UART u;

static BOOLEAN Fase3(VOID)
{
    BOOLEAN listo = FALSE;
    PHYSICAL_ADDRESS pa;
    UCHAR rx[256];
    ULONG n;
    RtlZeroMemory(&u, sizeof(u));
    pa.QuadPart = GCC_BASE;  u.Gcc  = (PUCHAR)MmMapIoSpaceEx(pa, GCC_LEN, PAGE_READWRITE | PAGE_NOCACHE);
    pa.QuadPart = TLMM_EAST; u.Tlmm = (PUCHAR)MmMapIoSpaceEx(pa, 0x58000, PAGE_READWRITE | PAGE_NOCACHE);
    pa.QuadPart = SE3_BASE;  u.Se   = (PUCHAR)MmMapIoSpaceEx(pa, 0x4000, PAGE_READWRITE | PAGE_NOCACHE);
    pa.QuadPart = QUP0_WRAP; u.Wrap = (PUCHAR)MmMapIoSpaceEx(pa, 0x1000, PAGE_READWRITE | PAGE_NOCACHE);
    if (!u.Gcc || !u.Tlmm || !u.Se || !u.Wrap) { Log("UART: no se pudo mapear"); goto fin; }

    for (ULONG g = 8; g <= 11; g++) Log("UART: GPIO %u CTL %08X IO %08X", g, TRD(&u, TCTL(g)), TRD(&u, TCTL(g) + 4));
    Log("UART: GPIO 87 (sw_ctrl) CTL %08X IO %08X", TRD(&u, TCTL(87)), TRD(&u, TCTL(87) + 4));

    if (!Relojes(&u)) goto fin;
    {
        ULONG fw = SRD(&u, GENI_FW_REVISION_RO), ver = READ_REGISTER_ULONG((PULONG)(u.Wrap + 4)), hw0 = SRD(&u, SE_HW_PARAM_0);
        ULONG proto = (fw >> 8) & 0xFF;
        u.Depth = (hw0 >> 16) & 0x3F;
        u.Ovs = (ver >= 0x20050000) ? 16 : 32;
        Log("UART: SE3 FW_REVISION %08X (protocolo %u; 2 = UART) QUP_HW_VER %08X HW_PARAM_0 %08X (FIFO %u palabras)",
            fw, proto, ver, hw0, u.Depth);
        if (proto != 2) { Log("UART: el SE3 no tiene el firmware de UART; se para"); goto fin; }
        if (u.Depth < 4) u.Depth = 16;
    }

    /* pines: función qup3 */
    TWR(&u, TCTL(8), (1u << 2) | 0);
    TWR(&u, TCTL(9), (1u << 2) | 1);
    TWR(&u, TCTL(10), (1u << 2) | 3);
    TWR(&u, TCTL(11), (1u << 2) | 0);
    Log("UART: pines 8-11 en qup3: %08X %08X %08X %08X", TRD(&u, TCTL(8)), TRD(&u, TCTL(9)), TRD(&u, TCTL(10)), TRD(&u, TCTL(11)));

    /* geni_se_irq_clear + io_init + FIFO */
    SWR(&u, SE_GENI_S_CMD_CTRL_REG, 2);   /* abortar lectura que hubiera */
    KeStallExecutionProcessor(100);
    SWR(&u, SE_GSI_EVENT_EN, 0);
    SWR(&u, SE_GENI_M_IRQ_CLEAR, 0xFFFFFFFF);
    SWR(&u, SE_GENI_S_IRQ_CLEAR, 0xFFFFFFFF);
    SWR(&u, SE_DMA_TX_IRQ_CLR, 0xFFFFFFFF);
    SWR(&u, SE_DMA_RX_IRQ_CLR, 0xFFFFFFFF);
    SWR(&u, SE_IRQ_EN, 0xFFFFFFFF);
    SWR(&u, SE_GENI_CGC_CTRL, SRD(&u, SE_GENI_CGC_CTRL) | 0x7F);
    SWR(&u, SE_DMA_GENERAL_CFG, SRD(&u, SE_DMA_GENERAL_CFG) | 0xF);
    SWR(&u, GENI_OUTPUT_CTRL, 0x7F);
    SWR(&u, GENI_FORCE_DEFAULT_REG, 1);
    SWR(&u, SE_GENI_DMA_MODE_EN, SRD(&u, SE_GENI_DMA_MODE_EN) & ~1u);
    {   /* empaquetado 8 bits, 4 por palabra, LSB primero (geni_se_config_packing(8, 4, false)) */
        ULONG v[4];
        for (ULONG i = 0; i < 4; i++) v[i] = ((i * 8) << 5) | (7u << 1);
        v[3] |= 1;
        SWR(&u, SE_GENI_TX_PACKING_CFG0, v[0] | (v[1] << 10)); SWR(&u, SE_GENI_TX_PACKING_CFG1, v[2] | (v[3] << 10));
        SWR(&u, SE_GENI_RX_PACKING_CFG0, v[0] | (v[1] << 10)); SWR(&u, SE_GENI_RX_PACKING_CFG1, v[2] | (v[3] << 10));
    }
    SWR(&u, SE_GENI_RX_WATERMARK_REG, 2);
    SWR(&u, SE_GENI_RX_RFR_WATERMARK_REG, u.Depth - 2);
    SWR(&u, SE_UART_RX_STALE_CNT, 10 * 16);
    SWR(&u, SE_UART_LOOPBACK_CFG, 0);
    SWR(&u, SE_UART_TX_TRANS_CFG, 2);          /* UART_CTS_MASK: no mirar CTS */
    SWR(&u, SE_UART_TX_PARITY_CFG, 0);
    SWR(&u, SE_UART_RX_TRANS_CFG, 0);
    SWR(&u, SE_UART_RX_PARITY_CFG, 0);
    SWR(&u, SE_UART_TX_WORD_LEN, 8);
    SWR(&u, SE_UART_RX_WORD_LEN, 8);
    SWR(&u, SE_UART_TX_STOP_BIT_LEN, 0);
    SWR(&u, SE_UART_MANUAL_RFR, 0x80000000u | 1);   /* RFR manual, "listo" */

    /* 1) pulso de apagado/arranque 0xC0 a 2400 */
    Baudios(&u, 2400);
    { UCHAR c = 0xC0; Log("UART: pulso 0xC0 a 2400: %s", UartTx(&u, &c, 1) ? "enviado" : "FALLO"); }
    Espera(10);
    /* 2) pulso de encendido 0xFC a 115200 y 100 ms */
    Baudios(&u, 115200);
    SWR(&u, SE_GENI_S_CMD0, 1u << 27);              /* UART_START_READ */
    { UCHAR c = 0xFC; Log("UART: pulso 0xFC a 115200: %s", UartTx(&u, &c, 1) ? "enviado" : "FALLO"); }
    n = UartRx(&u, rx, sizeof(rx), 150);
    LogHex("UART: tras el encendido llega", rx, n);
    Log("UART: GPIO 87 (sw_ctrl) IO %08X", TRD(&u, TCTL(87) + 4));
    /* 3) EDL_PATCH_VER_REQ */
    {
        static const UCHAR ver[] = { 0x01, 0x00, 0xFC, 0x01, 0x19 };
        Log("UART: version (01 00 FC 01 19): %s", UartTx(&u, ver, sizeof(ver)) ? "enviado" : "FALLO");
        n = UartRx(&u, rx, sizeof(rx), 500);
        LogHex("UART: respuesta", rx, n);
    }
    /* 4) HCI_Reset */
    {
        static const UCHAR rst[] = { 0x01, 0x03, 0x0C, 0x00 };
        Log("UART: HCI_Reset (01 03 0C 00): %s", UartTx(&u, rst, sizeof(rst)) ? "enviado" : "FALLO");
        n = UartRx(&u, rx, sizeof(rx), 500);
        LogHex("UART: respuesta", rx, n);
    }
    Log("UART: GENI_STATUS %08X M_IRQ %08X S_IRQ %08X RX_FIFO %08X", SRD(&u, SE_GENI_STATUS),
        SRD(&u, SE_GENI_M_IRQ_STATUS), SRD(&u, SE_GENI_S_IRQ_STATUS), SRD(&u, SE_GENI_RX_FIFO_STATUS));
    if (g_Firmware) { Log("---- fase 4: firmware ----"); 
        listo = Fase4(&u, g_Rapido != 0);
        if (!listo && g_Rapido) {
            Log("FW: a 3 Mbaudios no ha ido bien; se reenciende el chip y se repite a 115200");
            Reencender(&u);
            listo = Fase4(&u, FALSE);
        }
        Log("fin de la fase 4 (%s, %u Hz de reloj)", listo ? "bien" : "FALLO", u.ClkHz);
    }
    if (listo) return TRUE;
fin:
    if (u.Gcc) MmUnmapIoSpace(u.Gcc, GCC_LEN);
    if (u.Tlmm) MmUnmapIoSpace(u.Tlmm, 0x58000);
    if (u.Se) MmUnmapIoSpace(u.Se, 0x4000);
    if (u.Wrap) MmUnmapIoSpace(u.Wrap, 0x1000);
    RtlZeroMemory(&u, sizeof(u));
    return FALSE;
}

/* ---------------- KMDF ---------------- */
static ULONG g_Encender = 1, g_Uart = 1;
static BOOLEAN g_Hecho = FALSE;

/* ---------------- Fase 5: transporte Bluetooth para Windows (BTHX) ----------------
 * Como el ejemplo SerialHCIBus de Microsoft: el FDO (ROOT\T500Bt) crea un hijo "T500Bt\UART_H4" con el id
 * compatible MS_BTHX_BTHMINI, en el que Windows carga su BthMini (pila Bluetooth).  BthMini manda al hijo las
 * IOCTL_BTHX_*; el hijo se las pasa al FDO.  Lecturas (eventos / ACL) y escrituras se dejan en colas manuales y
 * las atiende un único hilo ("bomba") que mira la FIFO del UART cada milisegundo y separa los paquetes H4. */
static WDFQUEUE g_QEv, g_QAcl, g_QWr;
static volatile LONG g_Listo;
static ULONG g_Bthx = 1;

typedef struct _PKT { UCHAR Tipo; USHORT Len; UCHAR Datos[1032]; } PKT;
#define NCACHE 48
static PKT g_Cache[NCACHE];
static ULONG g_CIni, g_CNum;
static ULONG g_NEv, g_NAcl, g_NCmd, g_NTx, g_Traza;
static volatile LONG g_Io[6];              /* GET_VERSION, SET_VERSION, CAPS, READ, WRITE, otras */
static WDFDEVICE g_Fdo;
static PVOID g_HiloObj;
static KEVENT g_EvTx;                       /* hay una escritura pendiente */
static NTSTATUS CrearHijo(WDFDEVICE Fdo);

static BOOLEAN Entregar(UCHAR Tipo, const UCHAR *D, ULONG Len)
{
    WDFREQUEST r;
    PBTHX_HCI_READ_WRITE_CONTEXT c;
    size_t tam;
    if (!NT_SUCCESS(WdfIoQueueRetrieveNextRequest(Tipo == 4 ? g_QEv : g_QAcl, &r))) return FALSE;
    if (!NT_SUCCESS(WdfRequestRetrieveOutputBuffer(r, FIELD_OFFSET(BTHX_HCI_READ_WRITE_CONTEXT, Data) + Len, (PVOID *)&c, &tam))) {
        WdfRequestCompleteWithInformation(r, STATUS_BUFFER_TOO_SMALL, 0);
        return TRUE;
    }
    c->Type = Tipo;
    c->DataLen = Len;
    RtlCopyMemory(c->Data, D, Len);
    WdfRequestCompleteWithInformation(r, STATUS_SUCCESS, FIELD_OFFSET(BTHX_HCI_READ_WRITE_CONTEXT, Data) + Len);
    return TRUE;
}

static VOID Recibido(UCHAR Tipo, const UCHAR *D, ULONG Len)
{
    if (Tipo == 4) g_NEv++; else g_NAcl++;
    if (Tipo == 4 && g_Traza < 80) {       /* solo codigo, orden y estado: nada de claves ni datos */
        g_Traza++;
        if (D[0] == 0x0E && Len >= 6) Log("BTHX: <- fin de orden %04X estado %02X", D[3] | (D[4] << 8), D[5]);
        else if (D[0] == 0x0F && Len >= 6) Log("BTHX: <- estado de orden %04X: %02X", D[4] | (D[5] << 8), D[2]);
        else Log("BTHX: <- evento %02X (%u bytes)", D[0], Len);
    }
    for (ULONG k = 0; k < g_CNum; k++) if (g_Cache[(g_CIni + k) % NCACHE].Tipo == Tipo) goto guardar;
    if (Entregar(Tipo, D, Len)) return;
guardar:
    if (Len > sizeof(g_Cache[0].Datos)) { Log("BTHX: paquete de %u bytes no cabe en la cache, se descarta", Len); return; }
    if (g_CNum == NCACHE) { Log("BTHX: cache llena, se pierde un paquete de tipo %u", Tipo); return; }
    {
        PKT *k = &g_Cache[(g_CIni + g_CNum) % NCACHE];
        k->Tipo = Tipo; k->Len = (USHORT)Len; RtlCopyMemory(k->Datos, D, Len);
        g_CNum++;
    }
}

static VOID VaciarCache(VOID)
{
    for (ULONG k = 0; k < g_CNum; ) {
        ULONG i = (g_CIni + k) % NCACHE;
        BOOLEAN antes = FALSE;
        for (ULONG m = 0; m < k; m++) if (g_Cache[(g_CIni + m) % NCACHE].Tipo == g_Cache[i].Tipo) { antes = TRUE; break; }
        if (!antes && Entregar(g_Cache[i].Tipo, g_Cache[i].Datos, g_Cache[i].Len)) {
            for (ULONG m = k; m + 1 < g_CNum; m++) g_Cache[(g_CIni + m) % NCACHE] = g_Cache[(g_CIni + m + 1) % NCACHE];
            g_CNum--;
        } else k++;
    }
}

/* In-band sleep de Qualcomm (hci_qca.c): bytes sueltos entre paquetes.  FD = me despierto, FC = enterado,
 * FE = me duermo.  Cada lado puede dormir su transmision; con los dos dormidos el chip entra en sueno profundo. */
static BOOLEAN g_TxDespierto, g_Enterado, g_ChipDormido;
static ULONG g_FallosIbs, g_NSuenos;
static ULONGLONG g_UltTx;

static ULONGLONG AhoraMs(VOID) { return KeQueryInterruptTime() / 10000; }

static VOID Separar(VOID)
{
    for (;;) {
        ULONG h, len;
        if (!g_Rn) return;
        switch (g_Rb[0]) {
        case 0x04: h = 3; if (g_Rn < h) return; len = g_Rb[2]; break;
        case 0x02: h = 5; if (g_Rn < h) return; len = g_Rb[3] | (g_Rb[4] << 8); break;
        case 0x03: h = 4; if (g_Rn < h) return; len = g_Rb[3]; break;
        default: {
            UCHAR c = g_Rb[0], ack = 0xFC;
            RtlMoveMemory(g_Rb, g_Rb + 1, --g_Rn);     /* quitarlo antes de transmitir: UartTx anade a g_Rb */
            if (c == 0xFD) { g_ChipDormido = FALSE; UartTx(&u, &ack, 1); }
            else if (c == 0xFE) { g_ChipDormido = TRUE; g_NSuenos++; }
            else if (c == 0xFC) g_Enterado = TRUE;
            else Log("BTHX: byte suelto %02X", c);
            continue;
        }
        }
        if (h + len > sizeof(g_Rb)) { Log("BTHX: paquete demasiado largo (%u), se vacia el buffer", len); g_Rn = 0; return; }
        if (g_Rn < h + len) return;
        if (g_Rb[0] != 0x03) Recibido(g_Rb[0], g_Rb + 1, h - 1 + len);
        g_Rn -= h + len;
        RtlMoveMemory(g_Rb, g_Rb + h + len, g_Rn);
    }
}

/* Antes de transmitir: despertar al chip (FD) y esperar su FC, repitiendo cada 100 ms como Linux. */
static VOID Despertar(VOID)
{
    UCHAR fd = 0xFD;
    if (!g_Dormir || g_TxDespierto) return;
    g_Enterado = FALSE;
    for (ULONG i = 0; i < 10 && !g_Enterado && !g_Parar; i++) {
        ULONGLONG t0 = AhoraMs();
        UartTx(&u, &fd, 1);
        while (!g_Enterado && AhoraMs() - t0 < 100) {
            RxLlenar(&u);
            Separar();
            if (!g_Enterado) { if (AhoraMs() - t0 < 3) KeStallExecutionProcessor(50); else Espera(1); }
        }
    }
    g_TxDespierto = TRUE;
    if (g_Enterado) return;
    Log("IBS: el chip no contesta al despertar (fallo %u); se transmite igual", ++g_FallosIbs);
    if (g_FallosIbs == 3) {
        Log("IBS: 3 fallos: se deja de dormir y se guarda Dormir = 0 para el proximo arranque");
        GuardarParametro(L"Dormir", 0);
    }
}

static VOID DormirTx(VOID)
{
    UCHAR fe = 0xFE;
    if (!g_Dormir || !g_TxDespierto || g_FallosIbs >= 3 || AhoraMs() - g_UltTx < 2000) return;
    if (UartTx(&u, &fe, 1)) g_TxDespierto = FALSE;
}

static VOID Escrituras(VOID)
{
    WDFREQUEST r;
    while (NT_SUCCESS(WdfIoQueueRetrieveNextRequest(g_QWr, &r))) {
        PBTHX_HCI_READ_WRITE_CONTEXT c;
        size_t tam;
        NTSTATUS st = WdfRequestRetrieveInputBuffer(r, FIELD_OFFSET(BTHX_HCI_READ_WRITE_CONTEXT, Data), (PVOID *)&c, &tam);
        ULONG dl = 0;
        if (NT_SUCCESS(st) && FIELD_OFFSET(BTHX_HCI_READ_WRITE_CONTEXT, Data) + c->DataLen <= tam && c->DataLen <= 1100) {
            static UCHAR b[1104];
            dl = c->DataLen;
            b[0] = c->Type;
            RtlCopyMemory(b + 1, c->Data, dl);
            if (c->Type == 1) g_NCmd++; else g_NTx++;
            if (c->Type == 1 && dl >= 3 && g_Traza < 80) { g_Traza++; Log("BTHX: -> orden %04X (%u bytes)", b[1] | (b[2] << 8), dl); }
            Despertar();
            if (!UartTx(&u, b, dl + 1)) st = STATUS_IO_TIMEOUT;
            g_UltTx = AhoraMs();
        } else if (NT_SUCCESS(st)) st = STATUS_INVALID_PARAMETER;
        if (NT_SUCCESS(st)) {
            PULONG o;
            if (NT_SUCCESS(WdfRequestRetrieveOutputBuffer(r, sizeof(ULONG), (PVOID *)&o, &tam))) {
                *o = dl;
                WdfRequestCompleteWithInformation(r, st, sizeof(ULONG));
                continue;
            }
        }
        WdfRequestCompleteWithInformation(r, st, 0);
    }
}

static VOID Resumen(ULONG Vps)
{
    Log("BTHX: IOCTL version %d/%d capacidades %d lecturas %d escrituras %d otras %d | ordenes %u, ACL env %u, eventos %u, ACL rec %u, cache %u, suenos del chip %u, vueltas/s %u",
        g_Io[0], g_Io[1], g_Io[2], g_Io[3], g_Io[4], g_Io[5], g_NCmd, g_NTx, g_NEv, g_NAcl, g_CNum, g_NSuenos, Vps);
}

static VOID Bomba(VOID)
{
    ULONG vueltas = 0, quieto = 0, cada = 10000;
    BOOLEAN fino = FALSE;
    ULONGLONG ultimo = AhoraMs(), res = ultimo;
    InterlockedExchange(&g_Listo, 1);
    /* El hijo se crea cuando el chip ya responde: BthMini no espera a que se cargue el firmware. */
    if (!g_Parar) Log("BTHX: chip listo (dormir %u); se crea el hijo T500Bt\\UART_H4 -> %08X", g_Dormir, CrearHijo(g_Fdo));
    KeSetPriorityThread(KeGetCurrentThread(), LOW_REALTIME_PRIORITY);   /* que el audio no espere a otros hilos */
    while (!g_Parar) {
        ULONG antes = g_NCmd + g_NTx + g_NEv + g_NAcl, rn = g_Rn;
        ULONGLONG ahora;
        LARGE_INTEGER ms;
        vueltas++;
        RxLlenar(&u);
        rn = (g_Rn != rn);
        Separar();
        if (g_CNum) VaciarCache();
        Escrituras();
        ahora = AhoraMs();
        /* con trafico se sigue mirando unos 200 us antes de dormir: a 3 M la FIFO (64 bytes) se llena en 213 us */
        if (rn || antes != g_NCmd + g_NTx + g_NEv + g_NAcl) { quieto = 0; ultimo = ahora; }
        if (quieto < 4) { quieto++; KeStallExecutionProcessor(50); continue; }
        DormirTx();
        /* Con trafico en el ultimo segundo: cada 1 ms.  Sin trafico: cada ~15 ms y sin pedir a Windows el
         * temporizador fino, que impide descansar a la CPU.  Nada se pierde: con la FIFO llena RFR frena al chip. */
        if ((ahora - ultimo < 1000) != fino) { fino = !fino; ExSetTimerResolution(fino ? 10000 : 0, fino); }
        if (ahora - res >= cada) {
            Resumen((ULONG)(vueltas * 1000ull / (ahora - res)));
            vueltas = 0; res = ahora; cada = (cada == 10000) ? 60000 : 600000;
        }
        ms.QuadPart = fino ? -10000 : -150000;
        KeWaitForSingleObject(&g_EvTx, Executive, KernelMode, FALSE, &ms);
    }
    if (fino) ExSetTimerResolution(0, FALSE);
    Log("BTHX: transporte parado");
}

static VOID Hilo(PVOID Ctx)
{
    UNREFERENCED_PARAMETER(Ctx);
    Log("---- T500Bt, Encender=%u ----", g_Encender);
    if (!g_Encender || !Fase1()) PsTerminateSystemThread(STATUS_SUCCESS);
    if (g_Encender && g_Uart) {
        BOOLEAN listo;
        Log("---- fase 3: UART ----");
        listo = Fase3();
        Log("fin de la fase 3");
        if (listo && g_Bthx) Bomba();
    }
    if (g_Parar) Apagar();              /* dispositivo quitado o desactivado: que el chip no gaste */
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static VOID FdoIoctl(WDFQUEUE Q, WDFREQUEST r, size_t OutLen, size_t InLen, ULONG Code)
{
    NTSTATUS st = STATUS_INVALID_PARAMETER;
    PVOID in = NULL, out = NULL;
    size_t tam;
    UNREFERENCED_PARAMETER(Q);
    InterlockedIncrement(&g_Io[Code == IOCTL_BTHX_GET_VERSION ? 0 : Code == IOCTL_BTHX_SET_VERSION ? 1 :
                               Code == IOCTL_BTHX_QUERY_CAPABILITIES ? 2 : Code == IOCTL_BTHX_READ_HCI ? 3 :
                               Code == IOCTL_BTHX_WRITE_HCI ? 4 : 5]);
    switch (Code) {
    case IOCTL_BTHX_GET_VERSION:
        if (NT_SUCCESS(WdfRequestRetrieveOutputBuffer(r, sizeof(BTHX_VERSION), &out, &tam))) {
            *(BTHX_VERSION *)out = Microsoft_BTHX_DDI_Version;
            WdfRequestCompleteWithInformation(r, STATUS_SUCCESS, sizeof(BTHX_VERSION));
            return;
        }
        break;
    case IOCTL_BTHX_SET_VERSION:
        st = STATUS_SUCCESS;
        break;
    case IOCTL_BTHX_QUERY_CAPABILITIES:
        if (NT_SUCCESS(WdfRequestRetrieveOutputBuffer(r, sizeof(BTHX_CAPABILITIES), &out, &tam))) {
            BTHX_CAPABILITIES *c = (BTHX_CAPABILITIES *)out;
            RtlZeroMemory(c, sizeof(*c));
            c->MaxAclTransferInSize = 4 + 1021;
            /* Obligatorio segun la documentacion de IOCTL_BTHX_QUERY_CAPABILITIES: con otros valores Windows no
             * carga la pila (codigo 10, STATUS_DEVICE_CONFIGURATION_ERROR), aunque no haya audio SCO. */
            c->ScoSupport = ScoSupportHCIBypass;
            c->MaxScoChannels = 1;
            c->IsDeviceIdleCapable = FALSE;
            c->IsDeviceWakeCapable = FALSE;
            WdfRequestCompleteWithInformation(r, STATUS_SUCCESS, sizeof(BTHX_CAPABILITIES));
            return;
        }
        break;
    case IOCTL_BTHX_READ_HCI:
        if (InLen == sizeof(BTHX_HCI_PACKET_TYPE) && NT_SUCCESS(WdfRequestRetrieveInputBuffer(r, sizeof(BTHX_HCI_PACKET_TYPE), &in, &tam))) {
            BTHX_HCI_PACKET_TYPE t = *(BTHX_HCI_PACKET_TYPE *)in;
            if (t == HciPacketEvent || t == HciPacketAclData) {
                st = WdfRequestForwardToIoQueue(r, t == HciPacketEvent ? g_QEv : g_QAcl);
                if (NT_SUCCESS(st)) { if (g_CNum) KeSetEvent(&g_EvTx, IO_NO_INCREMENT, FALSE); return; }
            }
        }
        break;
    case IOCTL_BTHX_WRITE_HCI:
        if (OutLen >= sizeof(ULONG)) {
            st = WdfRequestForwardToIoQueue(r, g_QWr);
            if (NT_SUCCESS(st)) { KeSetEvent(&g_EvTx, IO_NO_INCREMENT, FALSE); return; }
        }
        break;
    default:
        st = STATUS_INVALID_DEVICE_REQUEST;
        break;
    }
    WdfRequestComplete(r, st);
}

static VOID PdoIoctl(WDFQUEUE Q, WDFREQUEST r, size_t OutLen, size_t InLen, ULONG Code)
{
    NTSTATUS st = STATUS_INVALID_DEVICE_REQUEST;
    UNREFERENCED_PARAMETER(OutLen);
    UNREFERENCED_PARAMETER(InLen);
    switch (Code) {
    case IOCTL_BTHX_GET_VERSION: case IOCTL_BTHX_SET_VERSION: case IOCTL_BTHX_QUERY_CAPABILITIES:
    case IOCTL_BTHX_WRITE_HCI: case IOCTL_BTHX_READ_HCI: {
        WDF_REQUEST_FORWARD_OPTIONS fo;
        WDFDEVICE padre = WdfPdoGetParent(WdfIoQueueGetDevice(Q));
        WDF_REQUEST_FORWARD_OPTIONS_INIT(&fo);
        fo.Flags = WDF_REQUEST_FORWARD_OPTION_SEND_AND_FORGET;
        st = WdfRequestForwardToParentDeviceIoQueue(r, WdfDeviceGetDefaultQueue(padre), &fo);
        if (NT_SUCCESS(st)) return;
        break;
    }
    default:
        break;
    }
    WdfRequestComplete(r, st);
}

static NTSTATUS CrearHijo(WDFDEVICE Fdo)
{
    PWDFDEVICE_INIT pi = WdfPdoInitAllocate(Fdo);
    DECLARE_CONST_UNICODE_STRING(id, L"T500Bt\\UART_H4");
    DECLARE_CONST_UNICODE_STRING(compat, L"MS_BTHX_BTHMINI");
    DECLARE_CONST_UNICODE_STRING(inst, L"01");
    DECLARE_CONST_UNICODE_STRING(texto, L"Bluetooth WCN3988 (SM-T500)");
    DECLARE_CONST_UNICODE_STRING(lugar, L"T500Bt");
    WDFDEVICE hijo;
    WDF_IO_QUEUE_CONFIG qc;
    WDF_DEVICE_PNP_CAPABILITIES pc;
    NTSTATUS st;
    if (!pi) return STATUS_INSUFFICIENT_RESOURCES;
    WdfDeviceInitSetDeviceType(pi, FILE_DEVICE_BUS_EXTENDER);
    st = WdfPdoInitAssignDeviceID(pi, &id);
    if (NT_SUCCESS(st)) st = WdfPdoInitAddHardwareID(pi, &id);
    if (NT_SUCCESS(st)) st = WdfPdoInitAddCompatibleID(pi, &compat);
    if (NT_SUCCESS(st)) st = WdfPdoInitAssignInstanceID(pi, &inst);
    if (NT_SUCCESS(st)) st = WdfPdoInitAddDeviceText(pi, &texto, &lugar, 0x409);
    if (!NT_SUCCESS(st)) { WdfDeviceInitFree(pi); return st; }
    WdfPdoInitSetDefaultLocale(pi, 0x409);
    WdfPdoInitAllowForwardingRequestToParent(pi);
    st = WdfDeviceCreate(&pi, WDF_NO_OBJECT_ATTRIBUTES, &hijo);
    if (!NT_SUCCESS(st)) { if (pi) WdfDeviceInitFree(pi); return st; }
    WDF_DEVICE_PNP_CAPABILITIES_INIT(&pc);
    pc.Removable = WdfFalse;
    pc.SurpriseRemovalOK = WdfFalse;
    pc.UniqueID = WdfTrue;
    WdfDeviceSetPnpCapabilities(hijo, &pc);
    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&qc, WdfIoQueueDispatchParallel);
    /* Sin gestion de energia: BthMini pide version y capacidades ANTES de entrar en D0.  Con la cola gestionada
     * esas peticiones no llegan nunca y se queda bloqueado (y Configuracion con el).  Igual que SerialHCIBus. */
    qc.PowerManaged = WdfFalse;
    qc.EvtIoDeviceControl = PdoIoctl;
    qc.EvtIoInternalDeviceControl = PdoIoctl;
    st = WdfIoQueueCreate(hijo, &qc, WDF_NO_OBJECT_ATTRIBUTES, WDF_NO_HANDLE);
    if (!NT_SUCCESS(st)) return st;
    return WdfFdoAddStaticChild(Fdo, hijo);
}

static NTSTATUS EvtD0Entry(WDFDEVICE Device, WDF_POWER_DEVICE_STATE Prev)
{
    HANDLE h;
    UNREFERENCED_PARAMETER(Device);
    UNREFERENCED_PARAMETER(Prev);
    if (g_Hecho) return STATUS_SUCCESS;
    g_Hecho = TRUE;
    if (NT_SUCCESS(PsCreateSystemThread(&h, THREAD_ALL_ACCESS, NULL, NULL, NULL, Hilo, NULL))) {
        if (!NT_SUCCESS(ObReferenceObjectByHandle(h, SYNCHRONIZE, *PsThreadType, KernelMode, &g_HiloObj, NULL))) g_HiloObj = NULL;
        ZwClose(h);
    }
    return STATUS_SUCCESS;
}

/* Al quitar o actualizar el dispositivo: parar el hilo antes de que se descargue el driver (si no, pantalla azul). */
static VOID EvtCleanup(WDFDEVICE Device)
{
    UNREFERENCED_PARAMETER(Device);
    InterlockedExchange(&g_Parar, 1);
    if (g_HiloObj) {
        KeWaitForSingleObject(g_HiloObj, Executive, KernelMode, FALSE, NULL);
        ObDereferenceObject(g_HiloObj);
        g_HiloObj = NULL;
    }
}

/* Con la UEFI nueva esta ACPI\SMTA0005; si ademas queda el ROOT\T500Bt de una instalacion antigua, solo vale uno. */
static volatile LONG g_Usado;
static NTSTATUS EvtDeviceAdd(WDFDRIVER Driver, PWDFDEVICE_INIT Init)
{
    WDF_PNPPOWER_EVENT_CALLBACKS pp;
    WDFDEVICE dev;
    WDF_IO_QUEUE_CONFIG qc;
    NTSTATUS st;
    UNREFERENCED_PARAMETER(Driver);
    if (InterlockedExchange(&g_Usado, 1)) { Log("ya hay otro dispositivo T500Bt: este se ignora"); return STATUS_DEVICE_ALREADY_ATTACHED; }
    KeInitializeEvent(&g_EvTx, SynchronizationEvent, FALSE);
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pp);
    pp.EvtDeviceD0Entry = EvtD0Entry;
    pp.EvtDeviceSelfManagedIoCleanup = EvtCleanup;
    WdfDeviceInitSetPnpPowerEventCallbacks(Init, &pp);
    st = WdfDeviceCreate(&Init, WDF_NO_OBJECT_ATTRIBUTES, &dev);
    if (!NT_SUCCESS(st) || !g_Bthx) return st;
    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&qc, WdfIoQueueDispatchParallel);
    qc.EvtIoDeviceControl = FdoIoctl;
    qc.EvtIoInternalDeviceControl = FdoIoctl;
    st = WdfIoQueueCreate(dev, &qc, WDF_NO_OBJECT_ATTRIBUTES, WDF_NO_HANDLE);
    if (!NT_SUCCESS(st)) return st;
    WDF_IO_QUEUE_CONFIG_INIT(&qc, WdfIoQueueDispatchManual);
    st = WdfIoQueueCreate(dev, &qc, WDF_NO_OBJECT_ATTRIBUTES, &g_QEv);
    if (NT_SUCCESS(st)) st = WdfIoQueueCreate(dev, &qc, WDF_NO_OBJECT_ATTRIBUTES, &g_QAcl);
    if (NT_SUCCESS(st)) st = WdfIoQueueCreate(dev, &qc, WDF_NO_OBJECT_ATTRIBUTES, &g_QWr);
    if (!NT_SUCCESS(st)) return st;
    g_Fdo = dev;
    return STATUS_SUCCESS;
}

static VOID LeerParametros(PUNICODE_STRING RegPath)
{
    RTL_QUERY_REGISTRY_TABLE q[7];
    ULONG def = 1, cero = 0;
    WCHAR ruta[300];
    UNICODE_STRING us;
    RtlZeroMemory(q, sizeof(q));
    RtlZeroMemory(ruta, sizeof(ruta));
    us.Buffer = ruta; us.Length = 0; us.MaximumLength = sizeof(ruta) - sizeof(WCHAR);
    RtlAppendUnicodeStringToString(&us, RegPath);
    RtlAppendUnicodeToString(&us, L"\\Parameters");
    q[0].Flags = RTL_QUERY_REGISTRY_DIRECT | RTL_QUERY_REGISTRY_TYPECHECK;
    q[0].Name = L"Encender";
    q[0].EntryContext = &g_Encender;
    q[0].DefaultType = (REG_DWORD << RTL_QUERY_REGISTRY_TYPECHECK_SHIFT) | REG_DWORD;
    q[0].DefaultData = &def;
    q[0].DefaultLength = sizeof(ULONG);
    q[1] = q[0];
    q[1].Name = L"Uart";
    q[1].EntryContext = &g_Uart;
    q[2] = q[0];
    q[2].Name = L"Firmware";
    q[2].EntryContext = &g_Firmware;
    q[3] = q[0];
    q[3].Name = L"Bthx";
    q[3].EntryContext = &g_Bthx;
    q[4] = q[0];
    q[4].Name = L"Rapido";
    q[4].EntryContext = &g_Rapido;
    q[5] = q[0];
    q[5].Name = L"Dormir";
    q[5].EntryContext = &g_Dormir;
    /* Apagado: con el in-band sleep la pila arranca, pero no se puede conectar ni quitar dispositivos (22-dic-2026). */
    q[5].DefaultData = &cero;
    RtlQueryRegistryValues(RTL_REGISTRY_ABSOLUTE, ruta, q, NULL, NULL);
}

NTSTATUS DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath)
{
    WDF_DRIVER_CONFIG cfg;
    LeerParametros(RegistryPath);
    WDF_DRIVER_CONFIG_INIT(&cfg, EvtDeviceAdd);
    return WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES, &cfg, WDF_NO_HANDLE);
}
