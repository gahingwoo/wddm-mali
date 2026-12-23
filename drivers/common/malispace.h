/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * malispace.h - an address space for each process on a job-manager Mali
 * (G52ProcessAs, docs/dev/GPU-PROCESS-AS.md).
 *
 * Addresses stay unique in the whole system (MkVaAlloc); a space is page
 * tables that hold only what its process has open. The GPU has a few
 * address spaces (AS): AS 0 keeps its own tables, empty here, the others
 * are lent to the spaces whose jobs run, the one idle longest losing its
 * own, as in mainline's panfrost_mmu_as_get.
 *
 * Every call but MkSpaceBind and MkSpacesLost at a level where memory can be
 * allocated, one at a time (the caller's lock). Those two run at the
 * interrupt's level; what the others do to the hardware goes through Sync.
 *
 * Copyright (c) 2026 Ga Hing Woo <gahing@gahingwoo.com>
 */
#pragma once

#include "maligpu.h"

#define MK_AS_MAX   16

typedef struct _MK_SPACE MK_SPACE;
typedef struct _MK_VIEW MK_VIEW;

/* An allocation, whoever has it open. All zero: nobody. */
typedef struct _MK_RANGE {
    ULONG64 Va;
    PFN_NUMBER *Pfn;            /* its pages while it is mapped, a copy; else NULL */
    ULONG Pages;
    BOOLEAN NoExec;
    MK_VIEW *Views;
} MK_RANGE;

struct _MK_SPACE {
    MK_SPACE *Next;
    ULONG64 Key;                /* the process */
    ULONG Users;                /* its devices */
    ULONG As;                   /* 0: none now. Interrupt level */
    ULONG64 Used;               /* the last MkSpaceBind */
    MK_VIEW *Views;
    MK_TABLES T;
};

/* Fn(Ctx) with the interrupt handler kept out. */
typedef void (*MK_SYNC_FN)(void *Ctx);
typedef void (*MK_SYNC)(void *Owner, MK_SYNC_FN Fn, void *Ctx);

typedef struct _MK_SPACES {
    MK_GPU *Gpu;
    BOOLEAN On;
    MK_SYNC Sync;
    void *SyncOwner;
    MK_SPACE *List;
    MK_SPACE *Slot[MK_AS_MAX];  /* who has AS n. Interrupt level */
    ULONG64 Clock;
    ULONG Count, Made;          /* spaces now, and ever */
    ULONG Binds, Evicts;        /* AS set, and of these taken from another */
} MK_SPACES;

/* After MkGpuInit. FALSE: this GPU has no address space to lend, and it
 * stays off. */
BOOLEAN MkSpacesStart(MK_SPACES *S, MK_GPU *Gpu, MK_SYNC Sync, void *SyncOwner);
void MkSpacesStop(MK_SPACES *S);

/* A device of process Key: its space, made with the first one. Leave: the
 * space goes with the last one; no job of it is running or waiting then. */
MK_SPACE *MkSpaceJoin(MK_SPACES *S, ULONG64 Key);
void MkSpaceLeave(MK_SPACES *S, MK_SPACE *Sp);

/* The process has the allocation open once more, once less. */
NTSTATUS MkSpaceOpen(MK_SPACES *S, MK_SPACE *Sp, MK_RANGE *R);
void MkSpaceClose(MK_SPACES *S, MK_SPACE *Sp, MK_RANGE *R);

/* Its pages came or went: in every space that has it open. A map that fails
 * leaves it mapped nowhere. Forget: nobody has it open any more. */
NTSTATUS MkRangeMap(MK_SPACES *S, MK_RANGE *R, const PFN_NUMBER *Pfn, ULONG Pages, BOOLEAN NoExec);
void MkRangeUnmap(MK_SPACES *S, MK_RANGE *R);
void MkRangeForget(MK_SPACES *S, MK_RANGE *R);

/* The AS to start a job of this space on, set up. No job may be running. */
ULONG MkSpaceBind(MK_SPACES *S, MK_SPACE *Sp);
/* The GPU was reset: no AS is anybody's (MK_GPU AsLost). */
void MkSpacesLost(void *S);
