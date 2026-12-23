/*
 * T500Rpm - alimentaciones del SM-T500 a traves del RPM (el procesador que lleva los reguladores del PM6125).
 *
 * Windows no puede escribir esos reguladores: hay que pedirselo al RPM, como hace Linux.
 *   GLINK RPM (qcom_glink_rpm.c + qcom_glink_native.c): dos colas en la RAM de mensajes del RPM (0x045F0000, 0x7000;
 *   tabla "grt0" en los ultimos 256 bytes: ap2r = nosotros -> RPM, r2ap = RPM -> nosotros), cada una con tail, head y
 *   datos.  Aviso al RPM: bit 0 del registro IPC del APCS (0x0F111000 + 8).  Protocolo: VERSION / VERSION_ACK,
 *   OPEN "rpm_requests" / OPEN_ACK, y datos con TX_DATA (sin intents).
 *   Peticion SMD-RPM (smd-rpm.c, qcom_smd-regulator.c): "req\0" + {msg_id, estado activo 0, "ldoa", n.o de LDO,
 *   longitud} + pares {clave, 4, valor}: "swen", "uv" y "ma".  El RPM contesta "msg#" (y "err\0" si falla).
 *
 * REINICIAR EL CANAL DOS VECES EN EL MISMO ARRANQUE APAGA LA TABLET (21-dic).  Por eso es el unico driver que habla
 * con el RPM y guarda en una clave volatil (Services\T500Rpm\Sesion, valor Rcid) que ya esta abierto.
 *
 * Los demas drivers (T500Bt, T500Sd) piden con drivers/common/t500rpm.h.  Solo se aceptan los LDO y tensiones del DT de
 * Android de la tabla g_Permitidos.  Dispositivo ACPI\SMTA0004.  Registro: C:\Windows\T500Rpm.log
 */
#include <ntddk.h>
#include <wdf.h>
#include <ntstrsafe.h>
#define T500_LOG L"\\SystemRoot\\T500Rpm.log"
#include "../../common/t500log.h"
#define T500RPM_SOLO_DEFINICIONES
#include "../../common/t500rpm.h"

#define RPM_MSG_RAM      0x045F0000ull
#define RPM_MSG_RAM_SIZE 0x7000
#define APCS_GLB         0x0F111000ull
#define APCS_IPC         0x8

#define RPM_TOC_SIZE  256
#define RPM_TOC_MAGIC 0x67727430   /* grt0 */
#define RPM_TX_FIFO_ID 0x61703272  /* ap2r */
#define RPM_RX_FIFO_ID 0x72326170  /* r2ap */

#define GLINK_CMD_VERSION      0
#define GLINK_CMD_VERSION_ACK  1
#define GLINK_CMD_OPEN         2
#define GLINK_CMD_CLOSE        3
#define GLINK_CMD_OPEN_ACK     4
#define GLINK_CMD_INTENT       5
#define GLINK_CMD_RX_DONE      6
#define GLINK_CMD_RX_INTENT_REQ 7
#define GLINK_CMD_RX_INTENT_REQ_ACK 8
#define GLINK_CMD_TX_DATA      9
#define GLINK_CMD_CLOSE_ACK    11
#define GLINK_CMD_TX_DATA_CONT 12
#define GLINK_CMD_READ_NOTIF   13
#define GLINK_CMD_RX_DONE_W_REUSE 14
#define GLINK_CMD_SIGNALS      15
#define GLINK_FEATURE_INTENTLESS 0x2

#define RPM_SERVICE_TYPE_REQUEST 0x00716572 /* "req\0" */
#define RPM_MSG_TYPE_ERR         0x00727265 /* "err\0" */
#define RPM_MSG_TYPE_MSG_ID      0x2367736d /* "msg#" */
#define QCOM_SMD_RPM_LDOA        0x616f646c /* "ldoa" */
#define RPM_KEY_SWEN             0x6e657773 /* "swen" */
#define RPM_KEY_UV               0x00007675 /* "uv" */
#define RPM_KEY_MA               0x0000616d /* "ma" */

#define LCID 1

typedef struct _PIPE {
    volatile ULONG *Tail, *Head;
    volatile UCHAR *Fifo;
    ULONG Len;
} PIPE;

typedef struct _GLINK {
    PUCHAR Ram, Apcs;
    PIPE Rx, Tx;
    BOOLEAN VerOk, OpenAck;
    ULONG Rcid;
    BOOLEAN RespOk;
    LONG RespStatus;     /* 0 bien, 1 error del RPM */
    CHAR RespErr[32];
} GLINK;

/* ---------------- colas ---------------- */
static ULONG RxAvail(GLINK *g)
{
    ULONG h = READ_REGISTER_ULONG((PULONG)g->Rx.Head), t = READ_REGISTER_ULONG((PULONG)g->Rx.Tail);
    return (h < t) ? g->Rx.Len - t + h : h - t;
}

static VOID RxPeek(GLINK *g, PVOID Data, ULONG Off, ULONG Count)
{
    ULONG t = READ_REGISTER_ULONG((PULONG)g->Rx.Tail) + Off;
    PULONG d = (PULONG)Data;
    if (t >= g->Rx.Len) t -= g->Rx.Len;
    for (ULONG i = 0; i < Count / 4; i++) {
        d[i] = READ_REGISTER_ULONG((PULONG)(g->Rx.Fifo + t));
        t += 4;
        if (t >= g->Rx.Len) t -= g->Rx.Len;
    }
}

static VOID RxAdvance(GLINK *g, ULONG Count)
{
    ULONG t = READ_REGISTER_ULONG((PULONG)g->Rx.Tail) + Count;
    if (t >= g->Rx.Len) t -= g->Rx.Len;
    WRITE_REGISTER_ULONG((PULONG)g->Rx.Tail, t);
}

static ULONG TxAvail(GLINK *g)
{
    ULONG h = READ_REGISTER_ULONG((PULONG)g->Tx.Head), t = READ_REGISTER_ULONG((PULONG)g->Tx.Tail);
    return (t <= h) ? g->Tx.Len - h + t : t - h;
}

/* Escribe Len bytes (múltiplo de 8) en la cola de salida y avisa al RPM. */
static BOOLEAN TxWrite(GLINK *g, const VOID *Data, ULONG Len)
{
    const ULONG *s = (const ULONG *)Data;
    ULONG h;
    for (ULONG i = 0; i < 100 && TxAvail(g) <= Len; i++) Espera(1);
    if (TxAvail(g) <= Len) { Log("GLINK: cola de salida llena"); return FALSE; }
    h = READ_REGISTER_ULONG((PULONG)g->Tx.Head);
    for (ULONG i = 0; i < Len / 4; i++) {
        WRITE_REGISTER_ULONG((PULONG)(g->Tx.Fifo + h), s[i]);
        h += 4;
        if (h >= g->Tx.Len) h -= g->Tx.Len;
    }
    KeMemoryBarrier();
    WRITE_REGISTER_ULONG((PULONG)g->Tx.Head, h);
    KeMemoryBarrier();
    WRITE_REGISTER_ULONG((PULONG)(g->Apcs + APCS_IPC), 1);   /* aviso al RPM (canal 0) */
    return TRUE;
}

static BOOLEAN SendCmd(GLINK *g, USHORT Cmd, USHORT P1, ULONG P2)
{
    ULONG m[2];
    m[0] = Cmd | ((ULONG)P1 << 16);
    m[1] = P2;
    return TxWrite(g, m, 8);
}

/* ---------------- recepción ---------------- */
static VOID ParseRpm(GLINK *g, const UCHAR *d, ULONG n)
{
    ULONG svc, len, off = 8;
    if (n < 8) return;
    svc = *(const ULONG *)d;
    len = *(const ULONG *)(d + 4);
    if (svc != RPM_SERVICE_TYPE_REQUEST) { Log("RPM: respuesta con servicio %08X", svc); return; }
    g->RespStatus = 0;
    while (off + 8 <= n && off < 8 + len) {
        ULONG ty = *(const ULONG *)(d + off), ml = *(const ULONG *)(d + off + 4);
        if (ty == RPM_MSG_TYPE_MSG_ID && ml >= 4 && off + 12 <= n)
            ;
        else if (ty == RPM_MSG_TYPE_ERR) {
            ULONG k = 0;
            g->RespStatus = 1;
            for (; k < ml && k < sizeof(g->RespErr) - 1 && off + 8 + k < n; k++) g->RespErr[k] = (CHAR)d[off + 8 + k];
            g->RespErr[k] = 0;
            Log("RPM: ERROR \"%s\"", g->RespErr);
        }
        off += 8 + ((ml + 3) & ~3u);
    }
    g->RespOk = TRUE;
}

/* Procesa lo que haya en la cola de entrada.  FALSE si hay algo que no se entiende. */
static BOOLEAN RxPoll(GLINK *g)
{
    for (;;) {
        ULONG avail = RxAvail(g), m[2], cmd, p1, p2;
        if (avail < 8) return TRUE;
        RxPeek(g, m, 0, 8);
        cmd = m[0] & 0xFFFF; p1 = m[0] >> 16; p2 = m[1];
        switch (cmd) {
        case GLINK_CMD_VERSION:
            Log("GLINK: RPM -> VERSION %u funciones %X", p1, p2);
            RxAdvance(g, 8);
            SendCmd(g, GLINK_CMD_VERSION_ACK, 1, GLINK_FEATURE_INTENTLESS & p2);
            g->VerOk = TRUE;
            break;
        case GLINK_CMD_VERSION_ACK:
            Log("GLINK: RPM -> VERSION_ACK %u funciones %X", p1, p2);
            RxAdvance(g, 8);
            g->VerOk = TRUE;
            break;
        case GLINK_CMD_OPEN: {
            ULONG nl = p2 & 0xFFFF, tot = (8 + nl + 7) & ~7u;
            CHAR name[40] = { 0 };
            if (avail < tot) return TRUE;
            if (nl > 32) nl = 32;
            RxPeek(g, name, 8, (nl + 3) & ~3u);
            name[39] = 0;
            Log("GLINK: RPM -> OPEN rcid %u \"%s\"", p1, name);
            RxAdvance(g, tot);
            if (!strcmp(name, "rpm_requests")) {
                g->Rcid = p1;
                SendCmd(g, GLINK_CMD_OPEN_ACK, (USHORT)p1, 0);
            }
            break;
        }
        case GLINK_CMD_OPEN_ACK:
            Log("GLINK: RPM -> OPEN_ACK lcid %u", p1);
            RxAdvance(g, 8);
            if (p1 == LCID) g->OpenAck = TRUE;
            break;
        case GLINK_CMD_TX_DATA:
        case GLINK_CMD_TX_DATA_CONT: {
            ULONG h[4], chunk, tot;
            UCHAR buf[256];
            if (avail < 16) return TRUE;
            RxPeek(g, h, 0, 16);
            chunk = h[2];
            tot = (16 + chunk + 7) & ~7u;
            if (avail < tot) return TRUE;
            if (chunk <= sizeof(buf)) {
                RxPeek(g, buf, 16, (chunk + 3) & ~3u);
                ParseRpm(g, buf, chunk);
            } else Log("GLINK: RPM -> datos demasiado largos (%u)", chunk);
            RxAdvance(g, tot);
            break;
        }
        case GLINK_CMD_INTENT: {
            ULONG tot = (8 + p2 * 8 + 7) & ~7u;
            if (avail < tot) return TRUE;
            Log("GLINK: RPM -> INTENT (%u)", p2);
            RxAdvance(g, tot);
            break;
        }
        case GLINK_CMD_CLOSE: case GLINK_CMD_CLOSE_ACK: case GLINK_CMD_RX_INTENT_REQ: case GLINK_CMD_READ_NOTIF:
        case GLINK_CMD_RX_DONE: case GLINK_CMD_RX_DONE_W_REUSE: case GLINK_CMD_RX_INTENT_REQ_ACK: case GLINK_CMD_SIGNALS:
            Log("GLINK: RPM -> orden %u (%u, %u)", cmd, p1, p2);
            RxAdvance(g, 8);
            break;
        default:
            Log("GLINK: RPM -> orden desconocida %u (%08X %08X); se para", cmd, m[0], m[1]);
            return FALSE;
        }
    }
}

static BOOLEAN EsperaQue(GLINK *g, BOOLEAN *Flag, ULONG Ms)
{
    for (ULONG i = 0; i < Ms; i++) {
        if (!RxPoll(g)) return FALSE;
        if (*Flag) return TRUE;
        Espera(1);
    }
    return *Flag;
}

/* Petición "ldoa" al RPM: encender o apagar el LDO n.º Id, a Uv microvoltios y (si Ma no es 0) con Ma mA de carga.
 * Al apagar solo se manda "swen" = 0. */
static BOOLEAN PedirLdoMa(GLINK *g, ULONG Id, BOOLEAN On, ULONG Uv, ULONG Ma, ULONG MsgId)
{
    ULONG pkt[22];              /* cabecera glink 16 + req 8 + request 20 + hasta 3 pares de 12 = 80 */
    ULONG k = 11, pares, dlen;
    RtlZeroMemory(pkt, sizeof(pkt));
    pkt[k++] = RPM_KEY_SWEN; pkt[k++] = 4; pkt[k++] = On ? 1 : 0;
    if (On) { pkt[k++] = RPM_KEY_UV; pkt[k++] = 4; pkt[k++] = Uv; }
    if (On && Ma) { pkt[k++] = RPM_KEY_MA; pkt[k++] = 4; pkt[k++] = Ma; }
    pares = 4 * (k - 11);
    dlen = 8 + 20 + pares;
    pkt[0] = GLINK_CMD_TX_DATA | ((ULONG)LCID << 16);
    pkt[1] = 0;                 /* iid: sin intents */
    pkt[2] = dlen;              /* chunk_size */
    pkt[3] = 0;                 /* left_size */
    pkt[4] = RPM_SERVICE_TYPE_REQUEST;
    pkt[5] = 20 + pares;
    pkt[6] = MsgId;
    pkt[7] = 0;                 /* QCOM_SMD_RPM_ACTIVE_STATE */
    pkt[8] = QCOM_SMD_RPM_LDOA;
    pkt[9] = Id;
    pkt[10] = pares;
    g->RespOk = FALSE;
    g->RespStatus = -1;
    if (!TxWrite(g, pkt, (16 + dlen + 7) & ~7u)) return FALSE;
    if (!EsperaQue(g, &g->RespOk, 1000)) { Log("RPM: L%u sin respuesta", Id); return FALSE; }
    if (On) Log("RPM: L%u a %u uV -> %s", Id, Uv, g->RespStatus == 0 ? "aceptado" : "RECHAZADO");
    else Log("RPM: L%u apagado -> %s", Id, g->RespStatus == 0 ? "aceptado" : "RECHAZADO");
    return g->RespStatus == 0;
}


static GLINK g_Gl;
static BOOLEAN g_Listo;
static WDFWAITLOCK g_Cerrojo;
static ULONG g_Msg;

/* LDO del PM6125 que se pueden pedir y margen de tension (uV), del DT de Android de la tablet */
static const struct { ULONG Id, Min, Max; } g_Permitidos[] = {
    { 5, 1648000, 3056000 },    /* microSD: senales */
    { 7, 1200000, 1304000 },    /* microSD: polarizacion */
    { 16, 1700000, 1900000 },   /* Bluetooth: cristal */
    { 17, 1232000, 1304000 },   /* Bluetooth: nucleo */
    { 22, 2952000, 3304000 },   /* microSD: tarjeta */
    { 23, 3000000, 3400000 },   /* Bluetooth: radio */
};

/* 0 = primera vez en este arranque; >0 = rcid del canal ya abierto; -1 = no se puede usar hasta reiniciar */
static LONG Sesion(HANDLE *Clave)
{
    UNICODE_STRING us = RTL_CONSTANT_STRING(L"\\Registry\\Machine\\SYSTEM\\CurrentControlSet\\Services\\T500Rpm\\Sesion");
    UNICODE_STRING vieja = RTL_CONSTANT_STRING(L"\\Registry\\Machine\\SYSTEM\\CurrentControlSet\\Services\\T500Bt\\Sesion");
    UNICODE_STRING n = RTL_CONSTANT_STRING(L"Rcid");
    OBJECT_ATTRIBUTES oa;
    HANDLE h;
    ULONG disp = 0, tam = 0;
    UCHAR buf[sizeof(KEY_VALUE_PARTIAL_INFORMATION) + 8];
    PKEY_VALUE_PARTIAL_INFORMATION v = (PKEY_VALUE_PARTIAL_INFORMATION)buf;
    *Clave = NULL;
    InitializeObjectAttributes(&oa, &vieja, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (NT_SUCCESS(ZwOpenKey(&h, KEY_READ, &oa))) {
        ZwClose(h);
        Log("el T500Bt antiguo ya hablo con el RPM en este arranque: reinicia la tablet");
        return -1;
    }
    InitializeObjectAttributes(&oa, &us, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (!NT_SUCCESS(ZwCreateKey(&h, KEY_READ | KEY_WRITE, &oa, 0, NULL, REG_OPTION_VOLATILE, &disp))) {
        Log("no se pudo crear la clave de sesion");
        return -1;
    }
    *Clave = h;
    if (disp != REG_OPENED_EXISTING_KEY) return 0;
    if (NT_SUCCESS(ZwQueryValueKey(h, &n, KeyValuePartialInformation, v, sizeof(buf), &tam)) && v->DataLength == sizeof(ULONG) && *(PULONG)v->Data)
        return (LONG)*(PULONG)v->Data;
    Log("el canal no se llego a abrir bien en este arranque: reinicia la tablet");
    return -1;
}

static BOOLEAN Abrir(ULONG Rcid)
{
    PHYSICAL_ADDRESS pa;
    ULONG toc[RPM_TOC_SIZE / 4];
    RtlZeroMemory(&g_Gl, sizeof(g_Gl));

    pa.QuadPart = RPM_MSG_RAM;
    g_Gl.Ram = (PUCHAR)MmMapIoSpaceEx(pa, RPM_MSG_RAM_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
    pa.QuadPart = APCS_GLB;
    g_Gl.Apcs = (PUCHAR)MmMapIoSpaceEx(pa, 0x1000, PAGE_READWRITE | PAGE_NOCACHE);
    if (!g_Gl.Ram || !g_Gl.Apcs) { Log("no se pudo mapear la RAM del RPM o el APCS"); goto mal; }

    for (ULONG i = 0; i < RPM_TOC_SIZE / 4; i++)
        toc[i] = READ_REGISTER_ULONG((PULONG)(g_Gl.Ram + RPM_MSG_RAM_SIZE - RPM_TOC_SIZE + 4 * i));
    Log("TOC: magia %08X, %u entradas", toc[0], toc[1]);
    if (toc[0] != RPM_TOC_MAGIC || toc[1] > (RPM_TOC_SIZE - 8) / 12) { Log("TOC no valida"); goto mal; }
    for (ULONG i = 0; i < toc[1]; i++) {
        ULONG id = toc[2 + 3 * i], off = toc[3 + 3 * i], sz = toc[4 + 3 * i];
        Log("TOC: id %08X desplaz. %X tamano %X", id, off, sz);
        if (off > RPM_MSG_RAM_SIZE || off + sz > RPM_MSG_RAM_SIZE) continue;
        PIPE *p = (id == RPM_RX_FIFO_ID) ? &g_Gl.Rx : (id == RPM_TX_FIFO_ID) ? &g_Gl.Tx : NULL;
        if (!p) continue;
        p->Len = sz;
        p->Tail = (volatile ULONG *)(g_Gl.Ram + off);
        p->Head = (volatile ULONG *)(g_Gl.Ram + off + 4);
        p->Fifo = g_Gl.Ram + off + 8;
    }
    if (!g_Gl.Rx.Fifo || !g_Gl.Tx.Fifo) { Log("no estan las colas ap2r/r2ap"); goto mal; }
    Log("colas: salida tail %u head %u, entrada tail %u head %u",
        READ_REGISTER_ULONG((PULONG)g_Gl.Tx.Tail), READ_REGISTER_ULONG((PULONG)g_Gl.Tx.Head),
        READ_REGISTER_ULONG((PULONG)g_Gl.Rx.Tail), READ_REGISTER_ULONG((PULONG)g_Gl.Rx.Head));

    if (Rcid) {         /* ya se abrio en este arranque: se sigue con las colas como estan, sin reiniciar nada */
        g_Gl.Rcid = Rcid; g_Gl.VerOk = g_Gl.OpenAck = TRUE;
        Log("GLINK: canal ya abierto en este arranque (rcid %u); se sigue usando", Rcid);
        return TRUE;
    }
    /* Como Linux (glink_rpm_probe): se empieza desde cero */
    WRITE_REGISTER_ULONG((PULONG)g_Gl.Tx.Head, 0);
    WRITE_REGISTER_ULONG((PULONG)g_Gl.Rx.Tail, 0);
    SendCmd(&g_Gl, GLINK_CMD_VERSION, 1, GLINK_FEATURE_INTENTLESS);
    if (!EsperaQue(&g_Gl, &g_Gl.VerOk, 1000)) { Log("GLINK: el RPM no contesta a VERSION"); goto mal; }

    {   /* OPEN "rpm_requests" (nombre con su 0: 13 bytes; 8 + 13 -> 24) */
        ULONG m[6];
        RtlZeroMemory(m, sizeof(m));
        m[0] = GLINK_CMD_OPEN | ((ULONG)LCID << 16);
        m[1] = 13;
        RtlCopyMemory(&m[2], "rpm_requests", 13);
        TxWrite(&g_Gl, m, 24);
    }
    if (!EsperaQue(&g_Gl, &g_Gl.OpenAck, 1000)) { Log("GLINK: sin OPEN_ACK"); goto mal; }
    {   BOOLEAN dummy = FALSE; EsperaQue(&g_Gl, &dummy, 50); }   /* recoger el OPEN del RPM si llega */
    Log("GLINK: canal rpm_requests abierto (lcid %u, rcid %u)", LCID, g_Gl.Rcid);

    return TRUE;
mal:
    return FALSE;
}

static VOID Cerrar(VOID)
{
    WdfWaitLockAcquire(g_Cerrojo, NULL);
    g_Listo = FALSE;
    if (g_Gl.Ram) MmUnmapIoSpace(g_Gl.Ram, RPM_MSG_RAM_SIZE);
    if (g_Gl.Apcs) MmUnmapIoSpace(g_Gl.Apcs, 0x1000);
    RtlZeroMemory(&g_Gl, sizeof(g_Gl));
    WdfWaitLockRelease(g_Cerrojo);
}

static VOID EvtIoctl(WDFQUEUE Q, WDFREQUEST R, size_t OutLen, size_t InLen, ULONG Code)
{
    T500RPM_LDO *p;
    NTSTATUS st;
    UNREFERENCED_PARAMETER(Q); UNREFERENCED_PARAMETER(OutLen); UNREFERENCED_PARAMETER(InLen);
    if (Code != IOCTL_T500RPM_LDO) { WdfRequestComplete(R, STATUS_INVALID_DEVICE_REQUEST); return; }
    st = WdfRequestRetrieveInputBuffer(R, sizeof(*p), (PVOID *)&p, NULL);
    if (NT_SUCCESS(st)) {
        BOOLEAN vale = FALSE;
        for (ULONG i = 0; i < ARRAYSIZE(g_Permitidos); i++)
            if (p->Id == g_Permitidos[i].Id && (!p->On || (p->Uv >= g_Permitidos[i].Min && p->Uv <= g_Permitidos[i].Max)) && p->Ma <= 800) vale = TRUE;
        if (!vale) { Log("peticion no permitida: L%u a %u uV", p->Id, p->Uv); st = STATUS_ACCESS_DENIED; }
        else {
            WdfWaitLockAcquire(g_Cerrojo, NULL);
            if (!g_Listo) st = STATUS_DEVICE_NOT_READY;
            else st = PedirLdoMa(&g_Gl, p->Id, p->On != 0, p->Uv, p->Ma, ++g_Msg) ? STATUS_SUCCESS : STATUS_UNSUCCESSFUL;
            WdfWaitLockRelease(g_Cerrojo);
        }
    }
    WdfRequestComplete(R, st);
}

static NTSTATUS EvtPrepare(WDFDEVICE D, WDFCMRESLIST Raw, WDFCMRESLIST Tr)
{
    HANDLE k;
    LONG s;
    UNREFERENCED_PARAMETER(D); UNREFERENCED_PARAMETER(Raw); UNREFERENCED_PARAMETER(Tr);
    Log("---- T500Rpm ----");
    s = Sesion(&k);
    if (s >= 0 && Abrir((ULONG)s)) {
        UNICODE_STRING n = RTL_CONSTANT_STRING(L"Rcid");
        ULONG r = g_Gl.Rcid ? g_Gl.Rcid : 3;
        ZwSetValueKey(k, &n, 0, REG_DWORD, &r, sizeof(r));
        g_Msg = (ULONG)(KeQueryInterruptTime() >> 20) & 0xFFFFFF;
        g_Listo = TRUE;
    }
    if (k) ZwClose(k);
    return STATUS_SUCCESS;          /* aunque falle: que los demas drivers sepan que no hay (NOT_READY) */
}

static NTSTATUS EvtRelease(WDFDEVICE D, WDFCMRESLIST Tr)
{
    UNREFERENCED_PARAMETER(D); UNREFERENCED_PARAMETER(Tr);
    Cerrar();
    return STATUS_SUCCESS;
}

static NTSTATUS EvtDeviceAdd(WDFDRIVER Driver, PWDFDEVICE_INIT Init)
{
    DECLARE_CONST_UNICODE_STRING(nombre, T500RPM_NOMBRE);
    DECLARE_CONST_UNICODE_STRING(sddl, L"D:P(A;;GA;;;SY)");
    WDF_PNPPOWER_EVENT_CALLBACKS pp;
    WDF_OBJECT_ATTRIBUTES at;
    WDF_IO_QUEUE_CONFIG qc;
    WDFDEVICE dev;
    NTSTATUS st;
    UNREFERENCED_PARAMETER(Driver);
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pp);
    pp.EvtDevicePrepareHardware = EvtPrepare;
    pp.EvtDeviceReleaseHardware = EvtRelease;
    WdfDeviceInitSetPnpPowerEventCallbacks(Init, &pp);
    st = WdfDeviceInitAssignName(Init, &nombre);
    if (NT_SUCCESS(st)) st = WdfDeviceInitAssignSDDLString(Init, &sddl);
    if (!NT_SUCCESS(st)) return st;
    WDF_OBJECT_ATTRIBUTES_INIT(&at);
    at.ExecutionLevel = WdfExecutionLevelPassive;
    at.SynchronizationScope = WdfSynchronizationScopeDevice;
    st = WdfDeviceCreate(&Init, &at, &dev);
    if (!NT_SUCCESS(st)) return st;
    WDF_OBJECT_ATTRIBUTES_INIT(&at);
    at.ParentObject = dev;
    st = WdfWaitLockCreate(&at, &g_Cerrojo);
    if (!NT_SUCCESS(st)) return st;
    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&qc, WdfIoQueueDispatchSequential);
    qc.PowerManaged = WdfFalse;
    qc.EvtIoDeviceControl = EvtIoctl;
    return WdfIoQueueCreate(dev, &qc, WDF_NO_OBJECT_ATTRIBUTES, WDF_NO_HANDLE);
}

NTSTATUS DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath)
{
    WDF_DRIVER_CONFIG cfg;
    WDF_DRIVER_CONFIG_INIT(&cfg, EvtDeviceAdd);
    return WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES, &cfg, WDF_NO_HANDLE);
}
