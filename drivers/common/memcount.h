/* SPDX-License-Identifier: GPL-2.0 */
/*
 * What no tool shows of a driver from outside: the pages it took from the
 * system (contiguous memory, MDL pages) and the register mappings it still
 * has. maliwddm writes both at RemoveDevice (LeftPages, LeftMaps in the
 * trace), where they should be what they were the time before
 * (tools/windows/restart-leak.ps1). Pool is counted by its tags already.
 *
 * Include it last: it puts itself in front of the WDK's functions.
 */
#pragma once
#include <ntddk.h>

extern volatile LONG64 MkPagesLive;     /* maligpu.c */
extern volatile LONG MkMapsLive;

static __inline LONG64 MkPageCount(SIZE_T Bytes)
{
    return (LONG64)(ROUND_TO_PAGES(Bytes) >> PAGE_SHIFT);
}

static __inline PVOID MkContigAlloc(SIZE_T Bytes, PHYSICAL_ADDRESS Low, PHYSICAL_ADDRESS High,
                                    PHYSICAL_ADDRESS Boundary, MEMORY_CACHING_TYPE Cache)
{
    PVOID p = MmAllocateContiguousMemorySpecifyCache(Bytes, Low, High, Boundary, Cache);

    if (p != NULL)
        InterlockedAdd64(&MkPagesLive, MkPageCount(Bytes));
    return p;
}

static __inline void MkContigFree(PVOID P, SIZE_T Bytes, MEMORY_CACHING_TYPE Cache)
{
    MmFreeContiguousMemorySpecifyCache(P, Bytes, Cache);
    InterlockedAdd64(&MkPagesLive, -MkPageCount(Bytes));
}

static __inline PMDL MkMdlAlloc(PHYSICAL_ADDRESS Low, PHYSICAL_ADDRESS High, PHYSICAL_ADDRESS Skip, SIZE_T Bytes,
                                MEMORY_CACHING_TYPE Cache, ULONG Flags)
{
    PMDL m = MmAllocatePagesForMdlEx(Low, High, Skip, Bytes, Cache, Flags);

    if (m != NULL)
        InterlockedAdd64(&MkPagesLive, MkPageCount(MmGetMdlByteCount(m)));
    return m;
}

static __inline void MkMdlFree(PMDL M)
{
    InterlockedAdd64(&MkPagesLive, -MkPageCount(MmGetMdlByteCount(M)));
    MmFreePagesFromMdl(M);
}

static __inline PVOID MkMapIo(PHYSICAL_ADDRESS Pa, SIZE_T Bytes, ULONG Protect)
{
    PVOID p = MmMapIoSpaceEx(Pa, Bytes, Protect);

    if (p != NULL)
        InterlockedIncrement(&MkMapsLive);
    return p;
}

static __inline void MkUnmapIo(PVOID P, SIZE_T Bytes)
{
    MmUnmapIoSpace(P, Bytes);
    InterlockedDecrement(&MkMapsLive);
}

#define MmAllocateContiguousMemorySpecifyCache  MkContigAlloc
#define MmFreeContiguousMemorySpecifyCache      MkContigFree
#define MmAllocatePagesForMdlEx                 MkMdlAlloc
#define MmFreePagesFromMdl                      MkMdlFree
#define MmMapIoSpaceEx                          MkMapIo
#define MmUnmapIoSpace                          MkUnmapIo
