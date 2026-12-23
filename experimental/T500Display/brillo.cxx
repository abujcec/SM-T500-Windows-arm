// brillo.cxx — control de brillo de Windows (DXGK_BRIGHTNESS_INTERFACE) para el SM-T500.
//
// El panel HX83102E recibe el brillo por DCS 0x51 (2 bytes, 12 bits, 0x02D..0xFFF, byte alto primero).
// Se manda con el controlador DSI0 (0x05E94000) en modo FIFO, como dsi_ctrl_hw_cmn_kickoff_fifo_command()
// de Linux; el mismo método que HimaxSpiTouch (brillo.c), ya probado en la tablet.
// Windows pide el brillo en % (0..100): 0 = nivel mínimo del panel (no se apaga).

#include "BDD.hxx"

#define DSI0_PHYS            0x05E94000ULL
#define DSI_CTRL             0x0004
#define DSI_CMD_DMA_CTRL     0x003C
#define DSI_DMA_CMD_OFFSET   0x0048
#define DSI_DMA_CMD_LENGTH   0x004C
#define DSI_TRIG_CTRL        0x0084
#define DSI_DMA_SW_TRIGGER   0x0090
#define DSI_INT_CTRL         0x0110
#define DSI_TPG_CTRL         0x015C
#define DSI_TPG_DMA_INIT     0x017C
#define DSI_TPG_FIFO_RESET   0x01EC
#define BL_MIN 0x02D
#define BL_MAX 0xFFF

static PUCHAR     g_Dsi;
static UCHAR      g_Pct = 50;
static FAST_MUTEX g_BrLock;
static LONG       g_BrInit;

static ULONG R(ULONG o) { return READ_REGISTER_ULONG((volatile ULONG*)(g_Dsi + o)); }
static VOID  W(ULONG o, ULONG v) { WRITE_REGISTER_ULONG((volatile ULONG*)(g_Dsi + o), v); }

static BOOLEAN DsiSend(ULONG Level)
{
    if (!g_Dsi)
    {
        PHYSICAL_ADDRESS pa; pa.QuadPart = (LONGLONG)DSI0_PHYS;
        g_Dsi = (PUCHAR)MmMapIoSpaceEx(pa, 0x400, PAGE_READWRITE | PAGE_NOCACHE);
        if (!g_Dsi) return FALSE;
    }
    UCHAR b[8] = { 3, 0, 0x39, 0xC0, 0x51, (UCHAR)(Level >> 8), (UCHAR)(Level & 0xFF), 0xFF };
    ULONG w0 = b[0] | (b[1] << 8) | (b[2] << 16) | ((ULONG)b[3] << 24);
    ULONG w1 = b[4] | (b[5] << 8) | (b[6] << 16) | ((ULONG)b[7] << 24);

    ULONG ctrl = R(DSI_CTRL), trig = R(DSI_TRIG_CTRL), dma = R(DSI_CMD_DMA_CTRL);
    if (!(ctrl & 1)) return FALSE;
    W(DSI_TRIG_CTRL, (trig & ~0x7u) | 0x4);
    W(DSI_CTRL, ctrl | (1u << 2));
    W(DSI_TPG_CTRL, (1u << 1) | (1u << 2) | (0x3u << 16));
    W(DSI_TPG_DMA_INIT, w0);
    W(DSI_TPG_DMA_INIT, w1);
    ULONG d = dma & ~((1u << 31) | (1u << 30) | (1u << 26));
    d |= (1u << 30) | (1u << 28);
    W(DSI_CMD_DMA_CTRL, d);
    W(DSI_DMA_CMD_OFFSET, 0);
    W(DSI_DMA_CMD_LENGTH, 8);
    KeMemoryBarrier();
    W(DSI_INT_CTRL, R(DSI_INT_CTRL) | 1u);
    W(DSI_DMA_SW_TRIGGER, 1);
    BOOLEAN done = FALSE;
    for (ULONG i = 0; i < 200 && !done; i++)
    {
        if (R(DSI_INT_CTRL) & 1u) done = TRUE;
        else KeStallExecutionProcessor(100);
    }
    W(DSI_INT_CTRL, R(DSI_INT_CTRL) | 1u);
    W(DSI_TPG_CTRL, 0);
    W(DSI_TPG_FIFO_RESET, 1); KeStallExecutionProcessor(1); W(DSI_TPG_FIFO_RESET, 0);
    W(DSI_CMD_DMA_CTRL, dma);
    W(DSI_CTRL, ctrl);
    W(DSI_TRIG_CTRL, trig);
    return done;
}

static VOID BrInitOnce()
{
    if (InterlockedCompareExchange(&g_BrInit, 1, 0) == 0) ExInitializeFastMutex(&g_BrLock);
}

static VOID IfRef(PVOID) {}
static VOID IfDeref(PVOID) {}

static NTSTATUS GetPossibleBrightness(PVOID, ULONG BufferSize, PUCHAR LevelCount, PUCHAR Levels)
{
    if (!LevelCount || !Levels) return STATUS_INVALID_PARAMETER;
    if (BufferSize < 101) return STATUS_BUFFER_TOO_SMALL;
    for (UCHAR i = 0; i <= 100; i++) Levels[i] = i;
    *LevelCount = 101;
    return STATUS_SUCCESS;
}

static NTSTATUS SetBrightness(PVOID, UCHAR Brightness)
{
    if (Brightness > 100) Brightness = 100;
    BrInitOnce();
    ExAcquireFastMutex(&g_BrLock);
    ULONG lvl = BL_MIN + (BL_MAX - BL_MIN) * Brightness / 100;
    BOOLEAN ok = DsiSend(lvl);
    if (ok) g_Pct = Brightness;
    ExReleaseFastMutex(&g_BrLock);
    return ok ? STATUS_SUCCESS : STATUS_DEVICE_NOT_READY;
}

static NTSTATUS GetBrightness(PVOID, PUCHAR Brightness)
{
    if (!Brightness) return STATUS_INVALID_PARAMETER;
    *Brightness = g_Pct;
    return STATUS_SUCCESS;
}

NTSTATUS BddDdiQueryInterface(_In_ CONST PVOID MiniportDeviceContext, _In_ PQUERY_INTERFACE QueryInterface)
{
    UNREFERENCED_PARAMETER(MiniportDeviceContext);
    if (!QueryInterface || !QueryInterface->InterfaceType || !QueryInterface->Interface) return STATUS_NOT_SUPPORTED;
    if (RtlCompareMemory(QueryInterface->InterfaceType, &GUID_DEVINTERFACE_BRIGHTNESS, sizeof(GUID)) == sizeof(GUID) &&
        QueryInterface->Size >= sizeof(DXGK_BRIGHTNESS_INTERFACE))
    {
        DXGK_BRIGHTNESS_INTERFACE* bi = (DXGK_BRIGHTNESS_INTERFACE*)QueryInterface->Interface;
        BrInitOnce();
        bi->Context = MiniportDeviceContext;
        bi->InterfaceReference = IfRef;
        bi->InterfaceDereference = IfDeref;
        bi->GetPossibleBrightness = GetPossibleBrightness;
        bi->SetBrightness = SetBrightness;
        bi->GetBrightness = GetBrightness;
        return STATUS_SUCCESS;
    }
    return STATUS_NOT_SUPPORTED;
}
