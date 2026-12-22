/*
 * selftest.c - bugs written on purpose, one per function, so a run that
 * finds nothing in the drivers is known to have looked. analysis.py fails
 * when a rule of its SELFTEST table does not fire here. Built only by
 * static-analysis.yml; never packaged, never loaded.
 *
 * SPDX-License-Identifier: GPL-2.0-only
 */
#include <ntddk.h>

DRIVER_INITIALIZE DriverEntry;
DRIVER_UNLOAD StUnload;
DRIVER_DISPATCH StIrql, StLock;

static KSPIN_LOCK StSpin;
static KEVENT StEvent;

/* waits for an event with a spin lock held */
_Use_decl_annotations_
NTSTATUS StIrql(PDEVICE_OBJECT Dev, PIRP Irp)
{
    KIRQL old;

    UNREFERENCED_PARAMETER(Dev);
    KeAcquireSpinLock(&StSpin, &old);
    KeWaitForSingleObject(&StEvent, Executive, KernelMode, FALSE, NULL);
    KeReleaseSpinLock(&StSpin, old);
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return STATUS_SUCCESS;
}

/* returns with the spin lock held */
_Use_decl_annotations_
NTSTATUS StLock(PDEVICE_OBJECT Dev, PIRP Irp)
{
    KIRQL old;

    KeAcquireSpinLock(&StSpin, &old);
    if (Dev->Flags & DO_BUFFERED_IO)
        return STATUS_UNSUCCESSFUL;
    KeReleaseSpinLock(&StSpin, old);
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return STATUS_SUCCESS;
}

/* uses an allocation without looking at it, and does not free it */
static ULONG StPool(ULONG n)
{
    PULONG p = (PULONG)ExAllocatePool2(POOL_FLAG_NON_PAGED, n * sizeof(ULONG), 'tseT');

    p[0] = n;
    return p[0] + 1;
}

_Use_decl_annotations_
VOID StUnload(PDRIVER_OBJECT Drv)
{
    UNREFERENCED_PARAMETER(Drv);
}

_Use_decl_annotations_
NTSTATUS DriverEntry(PDRIVER_OBJECT Drv, PUNICODE_STRING Path)
{
    KeInitializeSpinLock(&StSpin);
    KeInitializeEvent(&StEvent, NotificationEvent, FALSE);
    Drv->DriverUnload = StUnload;
    Drv->MajorFunction[IRP_MJ_CREATE] = StIrql;
    Drv->MajorFunction[IRP_MJ_CLOSE] = StLock;
    return StPool(Path->Length) ? STATUS_SUCCESS : STATUS_UNSUCCESSFUL;
}
