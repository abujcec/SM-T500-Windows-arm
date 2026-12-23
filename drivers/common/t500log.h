/* t500log.h - registro en un fichero de C:\Windows.  Antes de incluirlo: #define T500_LOG L"\\SystemRoot\\X.log" */
#pragma once
static VOID Log(PCSTR Fmt, ...)
{
    CHAR b[300];
    va_list a;
    LARGE_INTEGER t;
    TIME_FIELDS tf;
    size_t n0 = 0, n = 0;
    UNICODE_STRING us = RTL_CONSTANT_STRING(T500_LOG);
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK io;
    HANDLE h;
    if (KeGetCurrentIrql() != PASSIVE_LEVEL) return;
    KeQuerySystemTime(&t);
    ExSystemTimeToLocalTime(&t, &t);
    RtlTimeToTimeFields(&t, &tf);
    RtlStringCbPrintfA(b, sizeof(b), "%02u:%02u:%02u ", tf.Hour, tf.Minute, tf.Second);
    RtlStringCbLengthA(b, sizeof(b), &n0);
    va_start(a, Fmt);
    RtlStringCbVPrintfA(b + n0, sizeof(b) - n0 - 2, Fmt, a);
    va_end(a);
    RtlStringCbCatA(b, sizeof(b), "\r\n");
    RtlStringCbLengthA(b, sizeof(b), &n);
    InitializeObjectAttributes(&oa, &us, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (NT_SUCCESS(ZwCreateFile(&h, FILE_APPEND_DATA | SYNCHRONIZE, &oa, &io, NULL, FILE_ATTRIBUTE_NORMAL,
                                FILE_SHARE_READ, FILE_OPEN_IF, FILE_SYNCHRONOUS_IO_NONALERT, NULL, 0))) {
        ZwWriteFile(h, NULL, NULL, NULL, &io, b, (ULONG)n, NULL, NULL);
        ZwClose(h);
    }
}

static VOID Espera(ULONG Ms)
{
    LARGE_INTEGER d;
    d.QuadPart = -(LONGLONG)Ms * 10000;
    KeDelayExecutionThread(KernelMode, FALSE, &d);
}
