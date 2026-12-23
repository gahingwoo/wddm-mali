// SPDX-License-Identifier: GPL-2.0
/* The little of the WDK the two halves call, for one thread. */
#include <ntddk.h>
#include "hitch.h"
#include "stage.h"

static ULONG64 now = 1000;

MW_HITCH *volatile MwHitchOn;    /* not recording */
volatile unsigned char MwStage[MW_ST_COUNT];
void MwHitchPut(MW_HITCH *H, ULONG64 Tick, ULONG Code, ULONG Pid, ULONG A, ULONG64 B) { }
void MwHitchSubmitted(ULONG Fence, ULONG Info, ULONG Pid, BOOLEAN Dwm, BOOLEAN Done, ULONG64 Tick) { }
void MwHitchDone(ULONG Fence) { }
void MwHitchForget(void) { }

void MkLock(int *l) { *l = 1; }
void MkUnlock(int *l) { *l = 0; }
LONG KeSetEvent(PKEVENT e, LONG i, BOOLEAN w) { return 0; }
LARGE_INTEGER KeQueryPerformanceCounter(LARGE_INTEGER *f)
{
    LARGE_INTEGER t;

    if (f)
        f->QuadPart = 10000000;
    t.QuadPart = (LONGLONG)++now;
    return t;
}
ULONG64 KeQueryInterruptTime(void) { return now; }
ULONG64 KeQueryInterruptTimePrecise(ULONG64 *q) { return *q = now; }
HANDLE PsGetCurrentProcessId(void) { return (HANDLE)4; }
#undef InterlockedAdd
LONG InterlockedAdd(volatile LONG *p, LONG v) { return *p += v; }
NTSTATUS RtlStringCchCopyW(WCHAR *d, SIZE_T n, PCWSTR s) { if (n) d[0] = 0; return 0; }
