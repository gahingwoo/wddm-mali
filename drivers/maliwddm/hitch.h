/* SPDX-License-Identifier: GPL-2.0 */
/*
 * The hitch recorder's kernel side (hitch.c; include/maliwddm_hitch.h has
 * the ring and the events, docs/PERF.md how to use it). Plain WDK types, so
 * that csfgpu.c can record too. With HitchMs 0 (the default) nothing is
 * allocated and every MwHx() is one load and a branch.
 */
#pragma once
#include <ntddk.h>
#include "maliwddm_hitch.h"

/* The recorder while it records, else NULL. Its memory is freed at driver
 * unload only: whoever loaded the pointer may go on using it. */
extern MW_HITCH *volatile MwHitchOn;

/* Any IRQL. The arguments are not evaluated while it is off. */
#define MwHx(Code, Pid, A, B)                                                       \
    do {                                                                            \
        MW_HITCH *h_ = MwHitchOn;                                                   \
        if (h_ != NULL)                                                             \
            MwHitchPut(h_, (ULONG64)KeQueryPerformanceCounter(NULL).QuadPart,       \
                       (Code), (ULONG)(Pid), (ULONG)(A), (ULONG64)(B));             \
    } while (0)
/* The event Code, A the us since T0, when that is AtLeast or more. */
#define MwHxSince(Code, Pid, T0, AtLeast, B)                                        \
    do {                                                                            \
        MW_HITCH *h_ = MwHitchOn;                                                   \
        if (h_ != NULL)                                                             \
            MwHitchSince(h_, (Code), (ULONG)(Pid), (T0), (AtLeast), (ULONG64)(B));  \
    } while (0)
#define MW_HX_PID() HandleToULong(PsGetCurrentProcessId())

ULONG64 MwHitchHz(void);                /* 0 while it is off */
void MwHitchPut(MW_HITCH *H, ULONG64 Tick, ULONG Code, ULONG Pid, ULONG A, ULONG64 B);
void MwHitchSince(MW_HITCH *H, ULONG Code, ULONG Pid, ULONG64 T0, ULONG AtLeast, ULONG64 B);

/* A timed DDI: paging from 0.1 ms on, the others from 1 ms. */
static __inline void MwHitchDdi(ULONG Slot, ULONG64 T0)
{
    ULONG least = 1000;

    if (Slot == MW_DDI_PAGING)
        least = 100;
    MwHxSince(MW_HX_DDI, MW_HX_PID(), T0, least, Slot);
}

/* The device's interrupt level, with the queue owned. Done: its completion
 * came before this (the CSF worker was quicker). */
void MwHitchSubmitted(ULONG Fence, ULONG Info, ULONG Pid, BOOLEAN Dwm, BOOLEAN Done, ULONG64 Tick);
void MwHitchDone(ULONG Fence);
void MwHitchForget(void);               /* a preemption or a reset: what is out comes again or never */

void MwHitchWait(ULONG Kind, ULONG Fence, ULONG64 Start, ULONG64 End);  /* any IRQL */
void MwHitchService(void);              /* at most DISPATCH_LEVEL: every vsync tick */

NTSTATUS MwHitchSet(ULONG Ms);          /* PASSIVE_LEVEL; 0 stops recording and keeps what there is */
void MwHitchFree(void);                 /* driver unload */
NTSTATUS MwHitchEscape(MW_ESCAPE_HITCH_DATA *D);        /* D: the escape's buffer, checked for size */
