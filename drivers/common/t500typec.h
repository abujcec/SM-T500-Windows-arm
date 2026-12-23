/* t500typec.h — estado del USB-C compartido entre T500Pmic (dueño del PMIC) y T500UsbC
 * (cliente de UcmCx).  Se comunican con un objeto de callback del kernel, así ninguno depende de
 * que el otro esté cargado: si T500UsbC falla, solo se pierden los avisos del USB-C. */
#pragma once

#define T500_TYPEC_CALLBACK  L"\\Callback\\T500TypeC"

/* Argument1 de ExNotifyCallback */
#define T500_TYPEC_ESTADO    ((PVOID)(ULONG_PTR)1)   /* T500Pmic -> Argument2 = T500_TYPEC* */
#define T500_TYPEC_PEDIR     ((PVOID)(ULONG_PTR)2)   /* T500UsbC pide que se reenvíe el estado */

#define T500_TYPEC_VERSION   2

enum {                       /* Rol: qué hay conectado */
    T500_TC_NADA = 0,
    T500_TC_PERIFERICO = 1,  /* la tablet da 5 V (teclado, hub, pendrive...) */
    T500_TC_CARGADOR = 2,    /* la tablet recibe 5 V (cargador u ordenador) */
    T500_TC_AUDIO = 3,       /* accesorio de audio (Ra/Ra) */
    T500_TC_DEPURACION = 4,  /* accesorio de depuración */
    T500_TC_CABLE = 5        /* cable con VCONN sin nada al otro lado */
};

enum {                       /* Corriente anunciada por el cargador (Rp) */
    T500_TC_I_DEFECTO = 0,
    T500_TC_I_1500 = 1,
    T500_TC_I_3000 = 2
};

typedef struct _T500_TYPEC {
    ULONG Version;
    ULONG Rol;
    ULONG Corriente;
    ULONG Cargando;          /* 1 = la batería está cargando */
    ULONG Lleno;             /* 1 = carga terminada */
    ULONG Registros;         /* 0x1506 | 0x1508<<8 | 0x150B<<16, para el log */
    ULONG Lento;             /* 1 = cargador lento: puerto de PC (APSD SDP) o desconocido con Rp por defecto */
    ULONG Apsd;              /* 0x1308: tipo de cargador detectado por BC1.2 (SDP, CDP, DCP, QC2, QC3...) */
} T500_TYPEC;
