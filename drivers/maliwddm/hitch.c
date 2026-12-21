// SPDX-License-Identifier: GPL-2.0
/*
 * maliwddm's hitch recorder: include/maliwddm_hitch.h over the WDK. Events
 * go into non-paged memory from any level, without a lock and without the
 * registry; the vsync tick copies the ones around a long wait away; m5test
 * hitch reads them through MW_ESCAPE_HITCH.
 */
#include <ntddk.h>
#define MW_HX_INC(p)    ((mw_u32)InterlockedIncrement((volatile LONG *)(p)))
#define MW_HX_BARRIER() KeMemoryBarrier()
#include "hitch.h"

#define HX_TAG          'xhwM'
#define HX_MS_MIN       5u
#define HX_MS_MAX       5000u

MW_HITCH *volatile MwHitchOn;
static MW_HITCH *volatile Recorder;     /* its memory, once there is any */
static KSPIN_LOCK ReadLock;             /* zero is initialized: MwHxService, MwHxClear, Cap */

ULONG64 MwHitchHz(void)
{
    MW_HITCH *h = MwHitchOn;

    return h != NULL ? h->Hz : 0;
}

void MwHitchPut(MW_HITCH *H, ULONG64 Tick, ULONG Code, ULONG Pid, ULONG A, ULONG64 B)
{
    MwHxPut(H, Tick, KeGetCurrentProcessorNumberEx(NULL), Code, Pid, A, B);
}

void MwHitchSince(MW_HITCH *H, ULONG Code, ULONG Pid, ULONG64 T0, ULONG AtLeast, ULONG64 B)
{
    ULONG64 now = (ULONG64)KeQueryPerformanceCounter(NULL).QuadPart;
    ULONG64 us = now > T0 ? MwHxUs(now - T0, H->Hz) : 0;

    if (us >= AtLeast)
        MwHitchPut(H, now, Code, Pid, us > 0xFFFFFFFFu ? 0xFFFFFFFFu : (ULONG)us, B);
}

void MwHitchSubmitted(ULONG Fence, ULONG Info, ULONG Pid, BOOLEAN Dwm, BOOLEAN Done, ULONG64 Tick)
{
    MW_HITCH *h = MwHitchOn;

    if (h == NULL)
        return;
    MwHitchPut(h, Tick, MW_HX_SUBMIT, Pid, Fence, Info | (Dwm ? MW_HX_DWM : 0));
    if (!Done)
        MwHxSubmitted(h, Fence, Dwm, Tick);
}

void MwHitchDone(ULONG Fence)
{
    MW_HITCH *h = MwHitchOn;
    ULONG64 now;

    if (h == NULL)
        return;
    now = (ULONG64)KeQueryPerformanceCounter(NULL).QuadPart;
    MwHitchPut(h, now, MW_HX_DONE, 0, Fence, 0);
    MwHxCompleted(h, Fence, now);
}

void MwHitchForget(void)
{
    MW_HITCH *h = Recorder;

    if (h != NULL)
        h->OutN = 0;
}

void MwHitchWait(ULONG Kind, ULONG Fence, ULONG64 Start, ULONG64 End)
{
    MW_HITCH *h = MwHitchOn;

    if (h != NULL)
        MwHxWait(h, Kind, Fence, Start, End);
}

void MwHitchService(void)
{
    MW_HITCH *h = MwHitchOn;
    KIRQL irql;

    /* Nothing new and nothing waiting: the usual tick. */
    if (h == NULL || (h->TrigNext == h->TrigDone && h->PendOn == 0))
        return;
    KeAcquireSpinLock(&ReadLock, &irql);
    MwHxService(h, (ULONG64)KeQueryPerformanceCounter(NULL).QuadPart, 0);
    KeReleaseSpinLock(&ReadLock, irql);
}

NTSTATUS MwHitchSet(ULONG Ms)
{
    MW_HITCH *h = Recorder;
    LARGE_INTEGER hz;

    if (Ms == 0) {
        InterlockedExchangePointer((PVOID volatile *)&MwHitchOn, NULL);
        return STATUS_SUCCESS;
    }
    if (h == NULL) {
        h = (MW_HITCH *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*h), HX_TAG);
        if (h == NULL)
            return STATUS_INSUFFICIENT_RESOURCES;
        (void)KeQueryPerformanceCounter(&hz);
        h->Hz = (ULONG64)hz.QuadPart;
        if (InterlockedCompareExchangePointer((PVOID volatile *)&Recorder, h, NULL) != NULL) {
            ExFreePoolWithTag(h, HX_TAG);
            h = Recorder;
        }
    }
    h->Ms = Ms < HX_MS_MIN ? HX_MS_MIN : Ms > HX_MS_MAX ? HX_MS_MAX : Ms;
    InterlockedExchangePointer((PVOID volatile *)&MwHitchOn, h);
    return STATUS_SUCCESS;
}

void MwHitchFree(void)
{
    MW_HITCH *h = Recorder;

    MwHitchOn = NULL;
    Recorder = NULL;
    if (h != NULL)
        ExFreePoolWithTag(h, HX_TAG);
}

NTSTATUS MwHitchEscape(MW_ESCAPE_HITCH_DATA *D)
{
    MW_HITCH *h = Recorder;
    MW_HITCH_EVENT *page;
    MW_HITCH_INFO info;
    ULONG held = 0, total = 0, lost = 0, n = 0, op = D->Op, index = D->Index, first = D->First;
    ULONG64 start = D->Start, end = D->End, now = (ULONG64)KeQueryPerformanceCounter(NULL).QuadPart;
    NTSTATUS st = STATUS_SUCCESS;
    KIRQL irql;

    RtlZeroMemory(&info, sizeof(info));
    if (op == MW_HITCH_OP_SET) {
        st = MwHitchSet(D->Ms);
        h = Recorder;
    }
    D->Version = MW_HITCH_VERSION;
    D->Ms = MwHitchOn != NULL && h != NULL ? h->Ms : 0;
    D->N = D->Held = D->Total = D->Lost = 0;
    D->PerfHz = h != NULL ? h->Hz : 0;
    if (!NT_SUCCESS(st) || h == NULL)
        return st;
    if (op == MW_HITCH_OP_MARK) {
        /* A wait that ended in the last ten seconds, not longer than that. */
        if (MwHitchOn == NULL || end <= start || end > now || now - start > 10 * h->Hz)
            return STATUS_INVALID_PARAMETER;
        MwHitchPut(h, end, MW_HX_MARK, HandleToULong(PsGetCurrentProcessId()), (ULONG)MwHxUs(end - start, h->Hz), 0);
        MwHxWait(h, MW_HITCH_MARK, 0, start, end);
    }
    /* The escape's buffer may be paged: the events go through this. */
    page = (MW_HITCH_EVENT *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(MW_HITCH_EVENT) * MW_HITCH_PAGE, HX_TAG);
    if (page == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;
    KeAcquireSpinLock(&ReadLock, &irql);
    if (op == MW_HITCH_OP_CLEAR)
        MwHxClear(h);
    else
        MwHxService(h, now, 0);
    held = h->Held;
    total = h->Total;
    lost = h->Lost;
    if (op == MW_HITCH_OP_READ && index < held) {
        const MW_HITCH_CAPTURE *c = &h->Cap[index];

        info = c->Info;
        while (n < MW_HITCH_PAGE && first < info.Count && n < info.Count - first) {
            page[n] = c->Ev[first + n];
            n++;
        }
    }
    KeReleaseSpinLock(&ReadLock, irql);
    D->Held = held;
    D->Total = total;
    D->Lost = lost;
    D->Info = info;
    D->N = n;
    RtlCopyMemory(D->Ev, page, n * sizeof(page[0]));
    ExFreePoolWithTag(page, HX_TAG);
    return op == MW_HITCH_OP_READ && index >= held ? STATUS_NO_MORE_ENTRIES : STATUS_SUCCESS;
}
