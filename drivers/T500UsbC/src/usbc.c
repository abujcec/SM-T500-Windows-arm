/*
 * T500UsbC — conector USB-C del SM-T500 para Windows (cliente de UcmCx).
 *
 * No toca el hardware: el PMIC (PMI632) lo lleva T500Pmic, que publica el estado del Type-C
 * en el objeto de callback \Callback\T500TypeC (drivers/common/t500typec.h).  Este driver lo
 * recibe y se lo cuenta a Windows con UcmCx: qué hay conectado, quién da corriente y si carga.
 * Con eso Windows muestra el apartado de USB en Configuración y sus avisos.
 *
 * Seguridad: dispositivo raíz (ROOT\T500UsbC), arranque bajo demanda, sin ACPI.  Si algo falla,
 * solo se pierde este dispositivo; el USB, la carga y el arranque siguen igual.
 * El conector NO se asocia al controlador USB (URS0): así Windows nunca intenta cambiar el
 * controlador a modo dispositivo, que con la UEFI actual dejaría el USB sin funcionar.
 *
 * Registro (HKLM\SYSTEM\CurrentControlSet\Services\T500UsbC\Parameters):
 *   Activo   (1)  0 = no informar a Windows (el dispositivo arranca pero no hace nada)
 *   Roles  (0x3E) qué se cuenta a Windows, un bit por rol de t500typec.h: 2 periférico, 4 cargador,
 *                 8 audio, 16 depuración, 32 cable.
 *   ModoCargador (2) 1 = el cargador se avisa SIN estado de carga; 2 = con estado de carga.
 *                 14-dic: con la batería dentro de HimaxSpiTouch, el estado de carga colgaba Windows
 *                 (UcmConnectorTypeCAttach no volvía).  17-dic: con la batería en su propio dispositivo
 *                 (T500Pmic) funciona, así que vuelve a ser 2.
 *   Log    (0)   1 = escribir C:\Windows\T500UsbC.log (apagado por defecto, como los demas drivers)
 */
#include <ntddk.h>
#include <wdf.h>
#include <ntstrsafe.h>
#include <UcmCx.h>
#include "../../common/t500typec.h"

#define CONNECTOR_ID 1

typedef struct _DEV_CTX {
    UCMCONNECTOR Conector;
    BOOLEAN ConectorCreado;
    PCALLBACK_OBJECT CbObj;
    PVOID CbReg;
    WDFWORKITEM Trabajo;
    KSPIN_LOCK Lock;
    T500_TYPEC Nuevo;        /* lo último recibido (bajo Lock) */
    BOOLEAN HayNuevo;
    /* lo que sabe Windows (solo en el work item) */
    BOOLEAN Conectado;
    ULONG Rol, Corriente;
    UCM_CHARGING_STATE Carga;
    ULONG Activo;
    ULONG Roles;
    ULONG ModoCargador;
    ULONG RolOculto;
} DEV_CTX, *PDEV_CTX;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(DEV_CTX, Ctx)

DRIVER_INITIALIZE DriverEntry;
EVT_WDF_DRIVER_DEVICE_ADD EvtDeviceAdd;
EVT_WDF_DEVICE_PREPARE_HARDWARE EvtPrepareHardware;
EVT_WDF_DEVICE_D0_ENTRY EvtD0Entry;
EVT_WDF_DEVICE_D0_EXIT EvtD0Exit;
EVT_WDF_WORKITEM EvtTrabajo;
EVT_UCM_CONNECTOR_SET_DATA_ROLE EvtSetDataRole;

/* ---------------- log ---------------- */
static ULONG g_Lineas;
static BOOLEAN g_LogOn;   /* Parameters\Log != 0 */

static VOID Log(PCSTR Fmt, ...)
{
    if (!g_LogOn || KeGetCurrentIrql() != PASSIVE_LEVEL || g_Lineas > 3000) return;
    CHAR buf[320];
    LARGE_INTEGER st, lt; TIME_FIELDS tf;
    KeQuerySystemTime(&st); ExSystemTimeToLocalTime(&st, &lt); RtlTimeToTimeFields(&lt, &tf);
    size_t n = 0;
    (VOID)RtlStringCbPrintfA(buf, sizeof(buf), "%02u:%02u:%02u.%03u ", tf.Hour, tf.Minute, tf.Second, tf.Milliseconds);
    (VOID)RtlStringCbLengthA(buf, sizeof(buf), &n);
    va_list a; va_start(a, Fmt);
    (VOID)RtlStringCbVPrintfA(buf + n, sizeof(buf) - n - 3, Fmt, a);
    va_end(a);
    (VOID)RtlStringCbCatA(buf, sizeof(buf), "\r\n");
    (VOID)RtlStringCbLengthA(buf, sizeof(buf), &n);
    DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_INFO_LEVEL, "T500UsbC: %s", buf);

    UNICODE_STRING path = RTL_CONSTANT_STRING(L"\\SystemRoot\\T500UsbC.log");
    OBJECT_ATTRIBUTES oa; IO_STATUS_BLOCK io; HANDLE h;
    InitializeObjectAttributes(&oa, &path, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    if (NT_SUCCESS(ZwCreateFile(&h, FILE_APPEND_DATA | SYNCHRONIZE, &oa, &io, NULL, FILE_ATTRIBUTE_NORMAL,
                                FILE_SHARE_READ | FILE_SHARE_WRITE, g_Lineas ? FILE_OPEN_IF : FILE_OVERWRITE_IF,
                                FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE, NULL, 0))) {
        (VOID)ZwWriteFile(h, NULL, NULL, NULL, &io, buf, (ULONG)n, NULL, NULL);
        ZwClose(h);
    }
    g_Lineas++;
}

static ULONG ParamGet(WDFDRIVER Drv, PCWSTR Nombre, ULONG Def)
{
    WDFKEY k; ULONG v = Def;
    if (NT_SUCCESS(WdfDriverOpenParametersRegistryKey(Drv, KEY_READ, WDF_NO_OBJECT_ATTRIBUTES, &k))) {
        UNICODE_STRING n; RtlInitUnicodeString(&n, Nombre);
        if (!NT_SUCCESS(WdfRegistryQueryULong(k, &n, &v))) v = Def;
        WdfRegistryClose(k);
    }
    return v;
}

static PCSTR RolTxt(ULONG r)
{
    switch (r) {
    case T500_TC_NADA: return "nada";
    case T500_TC_PERIFERICO: return "periferico (la tablet da 5 V)";
    case T500_TC_CARGADOR: return "cargador u ordenador (la tablet recibe 5 V)";
    case T500_TC_AUDIO: return "accesorio de audio";
    case T500_TC_DEPURACION: return "accesorio de depuracion";
    case T500_TC_CABLE: return "cable activo sin nada";
    default: return "?";
    }
}

/* ---------------- callback de T500Pmic ---------------- */
static VOID CbTypeC(PVOID Context, PVOID A1, PVOID A2)
{
    PDEV_CTX x = (PDEV_CTX)Context;
    if (A1 != T500_TYPEC_ESTADO || !A2) return;
    const T500_TYPEC *t = (const T500_TYPEC *)A2;
    if (t->Version != T500_TYPEC_VERSION) return;
    KIRQL old;
    KeAcquireSpinLock(&x->Lock, &old);
    x->Nuevo = *t;
    x->HayNuevo = TRUE;
    KeReleaseSpinLock(&x->Lock, old);
    WdfWorkItemEnqueue(x->Trabajo);
}

/* ---------------- traducción a UcmCx ---------------- */
static UCM_TYPEC_PARTNER Pareja(ULONG Rol)
{
    switch (Rol) {
    case T500_TC_PERIFERICO: return UcmTypeCPartnerUfp;
    case T500_TC_CARGADOR: return UcmTypeCPartnerDfp;
    case T500_TC_AUDIO: return UcmTypeCPartnerAudioAccessory;
    case T500_TC_DEPURACION: return UcmTypeCPartnerDebugAccessory;
    case T500_TC_CABLE: return UcmTypeCPartnerPoweredCableNoUfp;
    default: return UcmTypeCPartnerInvalid;
    }
}

static UCM_TYPEC_CURRENT Corriente(ULONG Rol, ULONG C)
{
    if (Rol != T500_TC_CARGADOR) return UcmTypeCCurrentDefaultUsb;   /* lo que anuncia la tablet */
    return C == T500_TC_I_3000 ? UcmTypeCCurrent3000mA : C == T500_TC_I_1500 ? UcmTypeCCurrent1500mA
                                                                             : UcmTypeCCurrentDefaultUsb;
}

/* "Carga lenta" solo con un puerto de ordenador (APSD = SDP) o sin tipo detectado y Rp por defecto:
 * los cargadores de pared con cable USB-A a USB-C (DCP) anuncian Rp por defecto pero no son lentos. */
static UCM_CHARGING_STATE EstadoCarga(const T500_TYPEC *t)
{
    if (t->Rol != T500_TC_CARGADOR) return UcmChargingStateInvalid;
    if (!(t->Cargando || t->Lleno)) return UcmChargingStateNotCharging;
    return t->Lento ? UcmChargingStateSlowCharging : UcmChargingStateNominalCharging;
}

VOID EvtTrabajo(WDFWORKITEM Wi)
{
    PDEV_CTX x = Ctx(WdfWorkItemGetParentObject(Wi));
    T500_TYPEC t;
    KIRQL old;
    KeAcquireSpinLock(&x->Lock, &old);
    BOOLEAN hay = x->HayNuevo;
    t = x->Nuevo;
    x->HayNuevo = FALSE;
    KeReleaseSpinLock(&x->Lock, old);
    if (!hay || !x->ConectorCreado || !x->Activo) return;

    NTSTATUS s;
    if (t.Rol < 32 && !(x->Roles & (1u << t.Rol))) {
        if (t.Rol != x->RolOculto) Log("Conectado %s: no se avisa a Windows (Roles=%X)", RolTxt(t.Rol), x->Roles);
        x->RolOculto = t.Rol;
        t.Rol = T500_TC_NADA;
    }
    else x->RolOculto = T500_TC_NADA;
    BOOLEAN conectado = t.Rol != T500_TC_NADA;
    UCM_CHARGING_STATE carga = EstadoCarga(&t);

    /* Cambia lo conectado: desconectar lo anterior */
    if (x->Conectado && (!conectado || t.Rol != x->Rol)) {
        Log("Avisando de la desconexion...");
        s = UcmConnectorTypeCDetach(x->Conector);
        Log("Desconectado (%s) -> %08X", RolTxt(x->Rol), s);
        x->Conectado = FALSE;
    }
    if (conectado && !x->Conectado) {
        UCM_CONNECTOR_TYPEC_ATTACH_PARAMS ap;
        UCM_CONNECTOR_TYPEC_ATTACH_PARAMS_INIT(&ap, Pareja(t.Rol));
        ap.CurrentAdvertisement = Corriente(t.Rol, t.Corriente);
        if (carga != UcmChargingStateInvalid && x->ModoCargador != 1) ap.ChargingState = carga;
        Log("Avisando de la conexion: %s...", RolTxt(t.Rol));
        s = UcmConnectorTypeCAttach(x->Conector, &ap);
        Log("Conectado: %s, corriente %u, carga %u, lento %u, apsd %02X (regs %06X) -> %08X",
            RolTxt(t.Rol), (ULONG)ap.CurrentAdvertisement, (ULONG)carga, t.Lento, t.Apsd, t.Registros, s);
        if (NT_SUCCESS(s)) {
            x->Conectado = TRUE; x->Rol = t.Rol; x->Corriente = t.Corriente; x->Carga = carga;
        }
        return;
    }
    if (!x->Conectado) return;

    if (t.Corriente != x->Corriente && t.Rol == T500_TC_CARGADOR) {
        s = UcmConnectorTypeCCurrentAdChanged(x->Conector, Corriente(t.Rol, t.Corriente));
        Log("Corriente del cargador: %u -> %08X", t.Corriente, s);
        x->Corriente = t.Corriente;
    }
    if (carga != x->Carga && carga != UcmChargingStateInvalid && x->ModoCargador != 1) {
        s = UcmConnectorChargingStateChanged(x->Conector, carga);
        Log("Carga: %s -> %08X", carga == UcmChargingStateNominalCharging ? "cargando" : carga == UcmChargingStateSlowCharging ? "carga lenta" : "sin cargar", s);
        x->Carga = carga;
    }
}

/* Windows puede pedir cambiar el papel de datos (por ejemplo, ser dispositivo ante un PC).
 * El controlador USB solo funciona como host con esta UEFI: se rechaza. */
NTSTATUS EvtSetDataRole(UCMCONNECTOR Connector, UCM_DATA_ROLE DataRole)
{
    UNREFERENCED_PARAMETER(Connector);
    Log("Windows pide el papel de datos %u: no se admite (el USB solo es host)", (ULONG)DataRole);
    return STATUS_NOT_SUPPORTED;
}

/* ---------------- PnP ---------------- */
NTSTATUS EvtPrepareHardware(WDFDEVICE Dev, WDFCMRESLIST R, WDFCMRESLIST Rt)
{
    UNREFERENCED_PARAMETER(R); UNREFERENCED_PARAMETER(Rt);
    PDEV_CTX x = Ctx(Dev);
    if (x->ConectorCreado) return STATUS_SUCCESS;

    UCM_CONNECTOR_CONFIG cc;
    UCM_CONNECTOR_TYPEC_CONFIG tc;
    UCM_CONNECTOR_CONFIG_INIT(&cc, CONNECTOR_ID);
    UCM_CONNECTOR_TYPEC_CONFIG_INIT(&tc, UcmTypeCOperatingModeDrp, UcmTypeCCurrentDefaultUsb);
    tc.EvtSetDataRole = EvtSetDataRole;
    tc.AudioAccessoryCapable = FALSE;
    cc.TypeCConfig = &tc;
    cc.PdConfig = NULL;   /* sin USB-PD: el PMI632 no lo hace sin el firmware de Qualcomm */

    NTSTATUS s = UcmConnectorCreate(Dev, &cc, WDF_NO_OBJECT_ATTRIBUTES, &x->Conector);
    Log("UcmConnectorCreate (DRP, sin PD) -> %08X", s);
    if (!NT_SUCCESS(s)) return s;
    x->ConectorCreado = TRUE;
    return STATUS_SUCCESS;
}

NTSTATUS EvtD0Entry(WDFDEVICE Dev, WDF_POWER_DEVICE_STATE Prev)
{
    UNREFERENCED_PARAMETER(Prev);
    PDEV_CTX x = Ctx(Dev);
    if (x->CbReg) return STATUS_SUCCESS;

    UNICODE_STRING n = RTL_CONSTANT_STRING(T500_TYPEC_CALLBACK);
    OBJECT_ATTRIBUTES oa;
    InitializeObjectAttributes(&oa, &n, OBJ_CASE_INSENSITIVE | OBJ_PERMANENT | OBJ_KERNEL_HANDLE, NULL, NULL);
    NTSTATUS s = ExCreateCallback(&x->CbObj, &oa, TRUE, TRUE);
    if (NT_SUCCESS(s)) {
        x->CbReg = ExRegisterCallback(x->CbObj, CbTypeC, x);
        ExNotifyCallback(x->CbObj, T500_TYPEC_PEDIR, NULL);   /* que T500Pmic reenvíe el estado */
    }
    Log("Canal con HimaxSpiTouch %s (%08X); esperando estado", x->CbReg ? "abierto" : "NO abierto", s);
    return STATUS_SUCCESS;   /* sin canal el dispositivo sigue, simplemente sin datos */
}

NTSTATUS EvtD0Exit(WDFDEVICE Dev, WDF_POWER_DEVICE_STATE Target)
{
    UNREFERENCED_PARAMETER(Target);
    PDEV_CTX x = Ctx(Dev);
    if (x->CbReg) { ExUnregisterCallback(x->CbReg); x->CbReg = NULL; }
    if (x->CbObj) { ObDereferenceObject(x->CbObj); x->CbObj = NULL; }
    WdfWorkItemFlush(x->Trabajo);
    if (x->Conectado) {
        (VOID)UcmConnectorTypeCDetach(x->Conector);
        x->Conectado = FALSE;
    }
    Log("D0Exit");
    return STATUS_SUCCESS;
}

NTSTATUS EvtDeviceAdd(WDFDRIVER Drv, PWDFDEVICE_INIT Init)
{
    WDF_PNPPOWER_EVENT_CALLBACKS pnp;
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
    pnp.EvtDevicePrepareHardware = EvtPrepareHardware;
    pnp.EvtDeviceD0Entry = EvtD0Entry;
    pnp.EvtDeviceD0Exit = EvtD0Exit;
    WdfDeviceInitSetPnpPowerEventCallbacks(Init, &pnp);

    WDF_OBJECT_ATTRIBUTES at;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&at, DEV_CTX);
    WDFDEVICE dev;
    NTSTATUS s = WdfDeviceCreate(&Init, &at, &dev);
    if (!NT_SUCCESS(s)) { Log("WdfDeviceCreate -> %08X", s); return s; }
    PDEV_CTX x = Ctx(dev);
    KeInitializeSpinLock(&x->Lock);
    x->Activo = ParamGet(Drv, L"Activo", 1);
    x->Roles = ParamGet(Drv, L"Roles", 0x3E) | 1;
    x->ModoCargador = ParamGet(Drv, L"ModoCargador", 2);

    WDF_WORKITEM_CONFIG wc;
    WDF_WORKITEM_CONFIG_INIT(&wc, EvtTrabajo);
    WDF_OBJECT_ATTRIBUTES_INIT(&at);
    at.ParentObject = dev;
    s = WdfWorkItemCreate(&wc, &at, &x->Trabajo);
    if (!NT_SUCCESS(s)) { Log("WdfWorkItemCreate -> %08X", s); return s; }

    UCM_MANAGER_CONFIG mc;
    UCM_MANAGER_CONFIG_INIT(&mc);
    s = UcmInitializeDevice(dev, &mc);
    Log("UcmInitializeDevice -> %08X (Activo=%u, Roles=%X, ModoCargador=%u)", s, x->Activo, x->Roles, x->ModoCargador);
    return s;
}

NTSTATUS DriverEntry(PDRIVER_OBJECT Drv, PUNICODE_STRING Reg)
{
    WDF_DRIVER_CONFIG c;
    WDF_DRIVER_CONFIG_INIT(&c, EvtDeviceAdd);
    NTSTATUS s = WdfDriverCreate(Drv, Reg, WDF_NO_OBJECT_ATTRIBUTES, &c, WDF_NO_HANDLE);
    if (NT_SUCCESS(s)) g_LogOn = ParamGet(WdfGetDriver(), L"Log", 0) != 0;
    Log("T500UsbC cargado (%08X)", s);
    return s;
}
