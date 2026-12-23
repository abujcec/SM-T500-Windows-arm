/* t500rpm.h - pedir alimentaciones al driver T500Rpm (el unico que habla con el RPM) desde otro driver.
 * Se abre y se cierra en cada peticion, para no impedir que T500Rpm se descargue.  A PASSIVE_LEVEL. */
#pragma once
#define T500RPM_NOMBRE L"\\Device\\T500Rpm"
#define IOCTL_T500RPM_LDO CTL_CODE(FILE_DEVICE_UNKNOWN, 0x900, METHOD_BUFFERED, FILE_ANY_ACCESS)
typedef struct _T500RPM_LDO {
    ULONG Id;       /* numero de LDO del PM6125 */
    ULONG On;
    ULONG Uv;       /* microvoltios */
    ULONG Ma;       /* carga prevista en mA; 0 = no decir nada */
} T500RPM_LDO;

#ifndef T500RPM_SOLO_DEFINICIONES
static NTSTATUS RpmLdo(ULONG Id, BOOLEAN On, ULONG Uv, ULONG Ma)
{
    UNICODE_STRING n = RTL_CONSTANT_STRING(T500RPM_NOMBRE);
    PFILE_OBJECT fo;
    PDEVICE_OBJECT dev;
    IO_STATUS_BLOCK io;
    KEVENT ev;
    PIRP irp;
    T500RPM_LDO p;
    NTSTATUS st = IoGetDeviceObjectPointer(&n, FILE_READ_DATA | FILE_WRITE_DATA, &fo, &dev);
    if (!NT_SUCCESS(st)) return STATUS_DEVICE_NOT_READY;
    p.Id = Id; p.On = On; p.Uv = Uv; p.Ma = Ma;
    KeInitializeEvent(&ev, NotificationEvent, FALSE);
    irp = IoBuildDeviceIoControlRequest(IOCTL_T500RPM_LDO, dev, &p, sizeof(p), NULL, 0, FALSE, &ev, &io);
    if (irp) {
        IoGetNextIrpStackLocation(irp)->FileObject = fo;
        st = IoCallDriver(dev, irp);
        if (st == STATUS_PENDING) { KeWaitForSingleObject(&ev, Executive, KernelMode, FALSE, NULL); st = io.Status; }
    } else st = STATUS_INSUFFICIENT_RESOURCES;
    ObDereferenceObject(fo);
    return st;
}

/* Como RpmLdo, pero esperando hasta Seg segundos a que T500Rpm este listo (al arrancar puede cargarse despues). */
static NTSTATUS RpmLdoEspera(ULONG Id, BOOLEAN On, ULONG Uv, ULONG Ma, ULONG Seg, volatile LONG *Parar)
{
    NTSTATUS st = STATUS_DEVICE_NOT_READY;
    for (ULONG i = 0; i < Seg * 5 && !*Parar; i++) {
        LARGE_INTEGER d;
        st = RpmLdo(Id, On, Uv, Ma);
        if (st != STATUS_DEVICE_NOT_READY) break;
        d.QuadPart = -200 * 10000;
        KeDelayExecutionThread(KernelMode, FALSE, &d);
    }
    return st;
}
#endif
