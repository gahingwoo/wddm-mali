// SPDX-License-Identifier: GPL-2.0
/*
 * The driver's CPU copies of a primary (command.c ShowPrimary and
 * DoPresentPinned, hpd.c DualPixels) over a model of the CPU's caches: what
 * the GPU draws goes to memory, what the CPU reads through the kernel's
 * cached view stays in its caches until MwDcCleanInvalidate. Every copy has
 * to show the frame the GPU drew last, on a job-manager Mali (RK3576,
 * RK3566: no A->Csf) as on a CSF one.
 */
#include <stdio.h>
#include <stdlib.h>
#include "../../drivers/maliwddm/maliwddm.h"

#ifndef D3DDDIFMT_A2B10G10R10
#define D3DDDIFMT_A2B10G10R10 31
#endif
#ifndef min
#define min(a, b) ((a) < (b) ? (a) : (b))
#endif
#define NEED(c) do { if (!(c)) { fprintf(stderr, "copy: %s:%d: %s\n", __FILE__, __LINE__, #c); abort(); } } while (0)

#define SIDE    64u
#define BYTES   (SIDE * SIDE * 4)

static MW_ADAPTER A;
static MW_ALLOCATION prim;
static MDL mdl;
static ULONG dram[SIDE * SIDE], view[SIDE * SIDE], fb[2][SIDE * SIDE];
static int cached;                      /* the CPU has read the view since its caches were cleaned */
static int checks, fails;

void MkLock(int *Held) { NEED(!*Held); *Held = 1; }
void MkUnlock(int *Held) { NEED(*Held); *Held = 0; }
ULONG64 KeQueryInterruptTime(void) { static ULONG64 t; return t += 10000; }
LARGE_INTEGER KeQueryPerformanceCounter(PLARGE_INTEGER hz)
{
    LARGE_INTEGER v = { .QuadPart = (LONGLONG)KeQueryInterruptTime() };
    return v;
}
BOOLEAN ExAcquireRundownProtection(EX_RUNDOWN_REF *r) { return TRUE; }
void ExReleaseRundownProtection(EX_RUNDOWN_REF *r) { }

/* Lines that are not in the caches come from memory. */
PUCHAR MwAllocKva(MW_ALLOCATION *P, PMDL Mdl)
{
    NEED(P == &prim && Mdl == &mdl);
    if (!cached)
        memcpy(view, dram, BYTES);
    cached = 1;
    return (PUCHAR)view;
}
SIZE_T MwAllocKvaBytes(const MW_ALLOCATION *P) { return BYTES; }
void MwDcCleanInvalidate(PVOID Va, SIZE_T n)
{
    SIZE_T at = (SIZE_T)((PUCHAR)Va - (PUCHAR)view);

    NEED(at <= BYTES && n <= BYTES - at);
    memcpy(Va, (PUCHAR)dram + at, n);
}

NTSTATUS MwCsfFlushCaches(MW_CSF *C) { return STATUS_SUCCESS; }
UINT MwFlipDegrees(MW_ADAPTER *a, MW_ALLOCATION *P) { return 0; }
UINT MwFlipDegreesX(const MW_SRC2 *S, const MW_ALLOCATION *P) { return 0; }
ULONG MwScanWhy(MW_ADAPTER *a, MW_ALLOCATION *P) { return MW_SCAN_WHY_OFF; }
void MwAfbcDeny(MW_ADAPTER *a, ULONG Why) { }
void MwScanToFb(MW_ADAPTER *a) { }
void MwScanXToFb(MW_ADAPTER *a, MW_SRC2 *S) { }
MW_SRC2 *MwDualSrc(MW_ADAPTER *a, ULONG Src) { return &a->Hdmi.X[0]; }
ULONG MwDualSourceOfAlloc(MW_ADAPTER *a, const MW_ALLOCATION *P) { return 0; }
void MwHpdCloneCopy(MW_ADAPTER *a, MW_ALLOCATION *P, const UCHAR *Src) { }
void MwCopyRow8(void *Dst, const void *Src, ULONG N, const MW_ALLOCATION *P) { memcpy(Dst, Src, (SIZE_T)N * 4); }

#include "copy.inc"

static void gpu_draws(ULONG frame)
{
    for (ULONG i = 0; i < SIDE * SIDE; i++)
        dram[i] = frame << 16 | i;
}

static void show(int how)
{
    static MW_ALLOCATION screen;
    MW_PRESENT_OP op;

    if (how == 0) {
        ShowPrimary(&A, &prim);
        return;
    }
    if (how == 1) {
        NEED(DualPixels(&A.Hdmi.X[0], &prim));
        return;
    }
    memset(&op, 0, sizeof(op));
    screen.Flags = MW_ALLOC_PRIMARY;
    op.Kind = MW_PRESENT_BLT;
    op.Src = &prim;
    op.Dst = &screen;
    op.SrcRect.right = op.SrcRect.bottom = op.DstRect.right = op.DstRect.bottom = SIDE;
    DoPresentPinned(&A, &op, &mdl, NULL);
}

int main(void)
{
    static const char *const what[3] = { "flip copy", "second source's copy", "blt present" };
    static int csf;

    for (int chip = 0; chip < 2; chip++)
        for (int how = 0; how < 3; how++) {
            memset(&A, 0, sizeof(A));
            memset(&prim, 0, sizeof(prim));
            memset(fb, 0, sizeof(fb));
            cached = 0;
            A.Csf = chip ? (MW_CSF *)&csf : NULL;
            A.FbVa = (PUCHAR)fb[0];
            A.Fb.Width = A.Fb.Height = A.ScrW = A.ScrH = SIDE;
            A.Fb.Pitch = SIDE * 4;
            A.Hdmi.X[0].FbVa = (PUCHAR)fb[1];
            A.Hdmi.X[0].FbW = A.Hdmi.X[0].FbH = SIDE;
            A.Hdmi.X[0].FbPitch = SIDE * 4;
            prim.Mdl = &mdl;
            prim.Flags = MW_ALLOC_PRIMARY | MW_ALLOC_NOEXEC;
            prim.Width = prim.Height = SIDE;
            prim.Pitch = SIDE * 4;
            prim.Size = BYTES;
            for (ULONG frame = 1; frame <= 3; frame++) {
                const ULONG *got = fb[how == 1];
                ULONG old = 0;

                gpu_draws(frame);
                show(how);
                for (ULONG i = 0; i < SIDE * SIDE; i++)
                    old += got[i] != dram[i];
                checks++;
                if (old) {
                    fails++;
                    printf("FAIL %s, %s, frame %u: %u pixels are not the GPU's\n", chip ? "CSF Mali" : "job-manager Mali",
                           what[how], frame, old);
                }
            }
        }
    printf("copy-host: %d checks, %d failures\n", checks, fails);
    return fails != 0;
}
