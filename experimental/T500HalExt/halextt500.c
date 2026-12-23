/*
 * halextt500.c - extensión del HAL de Windows para el SM-T500 (SM6115).
 *
 * Objetivo final: darle a Windows un reloj "siempre encendido" (el QTimer del SoC) para poder apagar los
 * núcleos de verdad (_LPI con power collapse): el reloj de cada núcleo se para al apagarlo y Windows
 * necesita otro que lo despierte.  Como el HalExtQCTimer de Qualcomm (Windows RT / Phone).
 *
 * FASE 1 (21-dic-2026): solo comprobar que Windows carga una extensión nuestra.  La UEFI con -halext
 * describe en la tabla CSRT un grupo VendorId "SMTA", DeviceId 0x0001; el registro
 * HKLM\SYSTEM\...\Control\OSExtensionDatabase\VEN_SMTA&DEV_0001\HALExtension = "halextt500.dll" le dice
 * a winload qué DLL de System32 cargar.  Con PRUEBA_CARGA=1, al llamarla el HAL se para con
 * __debugbreak(): pantalla azul KMODE_EXCEPTION_NOT_HANDLED (0x1E, 0x80000003) en halextt500.dll
 * = Windows la ha cargado y llamado.  Con PRUEBA_CARGA=0 no hace nada (devuelve éxito).
 *
 * Tipos copiados de la interfaz pública de extensiones del HAL (nthalext.h / NtHalExts, dominio público).
 * Sin importaciones: una extensión del HAL no puede importar nada.
 */
typedef unsigned char  UINT8;
typedef unsigned short UINT16;
typedef unsigned int   UINT32;
typedef unsigned long  ULONG, *PULONG;
typedef long           NTSTATUS;
typedef void           *PVOID;

#define STATUS_SUCCESS     ((NTSTATUS)0x00000000L)
#define STATUS_NOINTERFACE ((NTSTATUS)0xC00002B9L)

#ifndef PRUEBA_CARGA
#define PRUEBA_CARGA 1
#endif

typedef struct _CSRT_RESOURCE_GROUP_HEADER {
    UINT32 Length;
    UINT32 VendorId;
    UINT32 SubvendorId;
    UINT16 DeviceId;
    UINT16 SubdeviceId;
    UINT16 Revision;
    UINT16 Reserved;
    UINT32 SharedInfoLength;
} CSRT_RESOURCE_GROUP_HEADER, *PCSRT_RESOURCE_GROUP_HEADER;

typedef enum _OS_EXTENSION_INTERFACE { OsExtensionHalExtension = 0 } OS_EXTENSION_INTERFACE;

typedef NTSTATUS (*tfpAddResourceGroup)(ULONG Handle, PCSRT_RESOURCE_GROUP_HEADER ResourceGroup);
/* En ARM64 la cookie /GS es de 64 bits (ULONG_PTR); el valor por defecto lo comprueba quien la inicializa */
typedef unsigned long long ULONG_PTR, *PULONG_PTR;
typedef void (*tfpGetSecurityCookie)(PULONG_PTR *Cookie, PULONG_PTR *Complement);

typedef struct _OS_EXTENSION_HAL_EXTENSION_EXPORTS {
    tfpAddResourceGroup  AddResourceGroup;
    tfpGetSecurityCookie GetSecurityCookie;
} OS_EXTENSION_HAL_EXTENSION_EXPORTS, *POS_EXTENSION_HAL_EXTENSION_EXPORTS;

typedef struct _OS_EXTENSION_HAL_EXTENSION_IMPORTS *POS_EXTENSION_HAL_EXTENSION_IMPORTS;

static POS_EXTENSION_HAL_EXTENSION_IMPORTS g_Imports;

static NTSTATUS AddResourceGroup(ULONG Handle, PCSRT_RESOURCE_GROUP_HEADER ResourceGroup)
{
    (void)Handle;
    (void)ResourceGroup;
#if PRUEBA_CARGA == 1
    /* Bucle infinito y no __debugbreak(): el HAL parece capturar la excepción de AddResourceGroup
       (con la cookie bien, la parada con brk dejaba arrancar Windows) */
    for (volatile int i = 1; i; ) { }
#endif
    return STATUS_SUCCESS;
}

static ULONG_PTR g_Cookie = 0x00002B992DDFA232ull, g_CookieComplement = ~0x00002B992DDFA232ull;

static void GetSecurityCookie(PULONG_PTR *Cookie, PULONG_PTR *Complement)
{
    *Cookie = &g_Cookie;
    *Complement = &g_CookieComplement;
}

static OS_EXTENSION_HAL_EXTENSION_EXPORTS g_Exports = { AddResourceGroup, GetSecurityCookie };

NTSTATUS HalExtensionInit(OS_EXTENSION_INTERFACE Interface, POS_EXTENSION_HAL_EXTENSION_EXPORTS *Exports,
                          POS_EXTENSION_HAL_EXTENSION_IMPORTS Imports)
{
#if PRUEBA_CARGA == 2
    __debugbreak();   /* prueba: ¿llama Windows a HalExtensionInit? */
#endif
    if (Interface != OsExtensionHalExtension) return STATUS_NOINTERFACE;
    *Exports = &g_Exports;
    g_Imports = Imports;
    return STATUS_SUCCESS;
}
