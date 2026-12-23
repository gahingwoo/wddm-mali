/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * malispace.c - an address space for each process on a job-manager Mali
 * (malispace.h). Copyright (c) 2026 Ga Hing Woo <gahing@gahingwoo.com>
 */
#include "malispace.h"

#define SPACE_TAG   'pslM'

/* An allocation that a process has open, in both their lists. */
struct _MK_VIEW {
    MK_VIEW *NextOfRange, *NextOfSpace;
    MK_SPACE *Space;
    MK_RANGE *Range;
    ULONG Refs;
};

/* ---- the hardware ---- */

typedef struct {
    MK_SPACES *S;
    MK_SPACE *Sp;
    ULONG64 Va, Size;
} FLUSH;

/* Only an AS that has these tables can have cached any of them: one that
 * takes them later starts with nothing (MkAsSet). */
static void FlushSync(void *Ctx)
{
    FLUSH *f = (FLUSH *)Ctx;

    if (f->Sp->As != 0)
        MkAsFlush(f->S->Gpu, f->Sp->As, f->Va, f->Size);
}

static void Flush(MK_SPACES *S, MK_SPACE *Sp, const MK_RANGE *R)
{
    FLUSH f;

    f.S = S;
    f.Sp = Sp;
    f.Va = R->Va;
    f.Size = (ULONG64)R->Pages << PAGE_SHIFT;
    S->Sync(S->SyncOwner, FlushSync, &f);
}

/* Its AS, if it has one, back to AS 0's empty tables. */
static void DetachSync(void *Ctx)
{
    FLUSH *f = (FLUSH *)Ctx;
    ULONG as = f->Sp->As;

    if (as == 0)
        return;
    if (f->S->Gpu->Ready)
        MkAsSet(f->S->Gpu, as, f->S->Gpu->T.L0Pa);
    f->S->Slot[as] = NULL;
    f->Sp->As = 0;
}

ULONG MkSpaceBind(MK_SPACES *S, MK_SPACE *Sp)
{
    ULONG pick = 0;

    Sp->Used = ++S->Clock;
    if (Sp->As != 0)
        return Sp->As;
    for (ULONG n = 1; n < MK_AS_MAX; n++) {
        if (!(S->Gpu->F.AsPresent & (1u << n)))
            continue;
        if (S->Slot[n] == NULL) {
            pick = n;
            break;
        }
        if (pick == 0 || S->Slot[n]->Used < S->Slot[pick]->Used)
            pick = n;
    }
    if (S->Slot[pick] != NULL) {
        S->Slot[pick]->As = 0;
        S->Evicts++;
    }
    S->Slot[pick] = Sp;
    Sp->As = pick;
    S->Binds++;
    MkAsSet(S->Gpu, pick, Sp->T.L0Pa);
    return pick;
}

void MkSpacesLost(void *Ctx)
{
    MK_SPACES *s = (MK_SPACES *)Ctx;

    for (ULONG n = 0; n < MK_AS_MAX; n++) {
        if (s->Slot[n] != NULL)
            s->Slot[n]->As = 0;
        s->Slot[n] = NULL;
    }
}

/* ---- views ---- */

static MK_VIEW *FindView(const MK_SPACE *Sp, const MK_RANGE *R)
{
    MK_VIEW *v = R->Views;

    while (v != NULL && v->Space != Sp)
        v = v->NextOfRange;
    return v;
}

static NTSTATUS MapView(MK_SPACES *S, MK_VIEW *V)
{
    const MK_RANGE *r = V->Range;
    NTSTATUS st;

    if (r->Pfn == NULL)
        return STATUS_SUCCESS;
    st = MkTablesMap(&V->Space->T, r->Va, r->Pfn, r->Pages, r->NoExec);
    Flush(S, V->Space, r);
    return st;
}

static void UnmapView(MK_SPACES *S, MK_VIEW *V)
{
    const MK_RANGE *r = V->Range;

    if (r->Pfn == NULL)
        return;
    MkTablesUnmap(&V->Space->T, r->Va, r->Pages);
    Flush(S, V->Space, r);
}

static void DropView(MK_SPACES *S, MK_VIEW *V)
{
    MK_VIEW **p;

    UnmapView(S, V);
    for (p = &V->Range->Views; *p != V; p = &(*p)->NextOfRange)
        ;
    *p = V->NextOfRange;
    for (p = &V->Space->Views; *p != V; p = &(*p)->NextOfSpace)
        ;
    *p = V->NextOfSpace;
    ExFreePoolWithTag(V, SPACE_TAG);
}

NTSTATUS MkSpaceOpen(MK_SPACES *S, MK_SPACE *Sp, MK_RANGE *R)
{
    MK_VIEW *v = FindView(Sp, R);
    NTSTATUS st;

    if (v != NULL) {
        v->Refs++;
        return STATUS_SUCCESS;
    }
    v = (MK_VIEW *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*v), SPACE_TAG);
    if (v == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;
    v->Space = Sp;
    v->Range = R;
    v->Refs = 1;
    v->NextOfRange = R->Views;
    R->Views = v;
    v->NextOfSpace = Sp->Views;
    Sp->Views = v;
    st = MapView(S, v);
    if (!NT_SUCCESS(st)) {
        DropView(S, v);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    return STATUS_SUCCESS;
}

void MkSpaceClose(MK_SPACES *S, MK_SPACE *Sp, MK_RANGE *R)
{
    MK_VIEW *v = FindView(Sp, R);

    if (v != NULL && --v->Refs == 0)
        DropView(S, v);
}

void MkRangeUnmap(MK_SPACES *S, MK_RANGE *R)
{
    if (R->Pfn == NULL)
        return;
    for (MK_VIEW *v = R->Views; v != NULL; v = v->NextOfRange)
        UnmapView(S, v);
    ExFreePoolWithTag(R->Pfn, SPACE_TAG);
    R->Pfn = NULL;
}

NTSTATUS MkRangeMap(MK_SPACES *S, MK_RANGE *R, const PFN_NUMBER *Pfn, ULONG Pages, BOOLEAN NoExec)
{
    MkRangeUnmap(S, R);
    if (Pages == 0)
        return STATUS_SUCCESS;
    R->Pfn = (PFN_NUMBER *)ExAllocatePool2(POOL_FLAG_NON_PAGED, Pages * sizeof(*Pfn), SPACE_TAG);
    if (R->Pfn == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;
    RtlCopyMemory(R->Pfn, Pfn, Pages * sizeof(*Pfn));
    R->Pages = Pages;
    R->NoExec = NoExec;
    for (MK_VIEW *v = R->Views; v != NULL; v = v->NextOfRange) {
        NTSTATUS st = MapView(S, v);
        if (!NT_SUCCESS(st)) {
            MkRangeUnmap(S, R);
            return st;
        }
    }
    return STATUS_SUCCESS;
}

void MkRangeForget(MK_SPACES *S, MK_RANGE *R)
{
    MkRangeUnmap(S, R);
    while (R->Views != NULL)
        DropView(S, R->Views);
}

/* ---- spaces ---- */

MK_SPACE *MkSpaceJoin(MK_SPACES *S, ULONG64 Key)
{
    MK_SPACE *sp;

    for (sp = S->List; sp != NULL; sp = sp->Next)
        if (sp->Key == Key) {
            sp->Users++;
            return sp;
        }
    sp = (MK_SPACE *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*sp), SPACE_TAG);
    if (sp == NULL)
        return NULL;
    if (!NT_SUCCESS(MkTablesInit(&sp->T))) {
        MkTablesFree(&sp->T);
        ExFreePoolWithTag(sp, SPACE_TAG);
        return NULL;
    }
    sp->Key = Key;
    sp->Users = 1;
    sp->Next = S->List;
    S->List = sp;
    S->Count++;
    S->Made++;
    return sp;
}

static void SpaceFree(MK_SPACES *S, MK_SPACE *Sp)
{
    MK_SPACE **p;
    FLUSH f;

    /* The GPU first: with no AS on these tables the views need no flush. */
    f.S = S;
    f.Sp = Sp;
    f.Va = f.Size = 0;
    S->Sync(S->SyncOwner, DetachSync, &f);
    while (Sp->Views != NULL)
        DropView(S, Sp->Views);
    for (p = &S->List; *p != Sp; p = &(*p)->Next)
        ;
    *p = Sp->Next;
    S->Count--;
    MkTablesFree(&Sp->T);
    ExFreePoolWithTag(Sp, SPACE_TAG);
}

void MkSpaceLeave(MK_SPACES *S, MK_SPACE *Sp)
{
    if (--Sp->Users == 0)
        SpaceFree(S, Sp);
}

BOOLEAN MkSpacesStart(MK_SPACES *S, MK_GPU *Gpu, MK_SYNC Sync, void *SyncOwner)
{
    RtlZeroMemory(S, sizeof(*S));
    /* AS 0 is not lent; without another there is nothing to do. */
    if (!Gpu->Ready || (Gpu->F.AsPresent & 0xFFFE) == 0)
        return FALSE;
    S->Gpu = Gpu;
    S->Sync = Sync;
    S->SyncOwner = SyncOwner;
    S->On = TRUE;
    Gpu->AsOwner = S;
    Gpu->AsLost = MkSpacesLost;
    return TRUE;
}

void MkSpacesStop(MK_SPACES *S)
{
    if (!S->On)
        return;
    while (S->List != NULL)
        SpaceFree(S, S->List);
    S->Gpu->AsLost = NULL;
    S->On = FALSE;
}
