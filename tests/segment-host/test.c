/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * How large a segment the driver reports, asked as dxgkrnl asks
 * (MwQuerySegment for WDDM 1.3, MwQuerySegment4 for 2.x, cut out of
 * memory.c), on boards with 2 to 16 GB. The working sets are the ones
 * recorded in a live dump of Windows' setup that had stopped at 3840x2160:
 * what the programs hold at once has to fit, or VidMm cannot page the next
 * surface in.
 */
#include <stdio.h>
#include <stdlib.h>
#include "maliwddm.h"
#include "wddm2.h"
#include "segment_calc.h"

static int checks, fails;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; \
    printf("FAIL line %d: %s: ", __LINE__, #c); printf(__VA_ARGS__); printf("\n"); } } while (0)
#define MB (1024ull * 1024ull)

/* ---- the DDI structures, as documented ---- */
struct DXGKARG_QUERYADAPTERINFO_ { int Type; void *pInputData; UINT InputDataSize; void *pOutputData; UINT OutputDataSize; };
typedef union { UINT Value; struct { UINT Aperture : 1, Agp : 1, CpuVisible : 1, UseBanking : 1, CacheCoherent : 1,
    PitchAlignment : 1, PopulatedFromSystemMemory : 1, PreservedDuringStandby : 1, PreservedDuringHibernate : 1,
    PartiallyPreservedDuringHibernate : 1, DirectFlip : 1, Use64KBPages : 1, ReservedSysMem : 1,
    SupportsCpuHostAperture : 1, SupportsCachedCpuHostAperture : 1, ApplicationTarget : 1, VprSupported : 1,
    VprPreservedDuringStandby : 1, EncryptedPagingSupported : 1, LocalBudgetGroup : 1, NonLocalBudgetGroup : 1; };
} SEGFLAGS;
typedef struct { LARGE_INTEGER BaseAddress, CpuTranslatedAddress; SIZE_T Size; SIZE_T CommitLimit; SEGFLAGS Flags; }
    DXGK_SEGMENTDESCRIPTOR3;
typedef struct { UINT NbSegment; DXGK_SEGMENTDESCRIPTOR3 *pSegmentDescriptor; UINT PagingBufferSegmentId,
    PagingBufferSize, PagingBufferPrivateDataSize; } DXGK_QUERYSEGMENTOUT3;
typedef struct { SEGFLAGS Flags; LARGE_INTEGER BaseAddress, CpuTranslatedAddress; SIZE_T Size; SIZE_T CommitLimit; }
    DXGK_SEGMENTDESCRIPTOR4;
typedef struct { UINT PhysicalAdapterIndex; } DXGK_QUERYSEGMENTIN4;
typedef struct { UINT NbSegment; UCHAR *pSegmentDescriptor; UINT PagingBufferSegmentId, PagingBufferSize,
    PagingBufferPrivateDataSize; SIZE_T SegmentDescriptorStride; } DXGK_QUERYSEGMENTOUT4;
#define MwBc(...) ((void)0)

/* ---- the machine ---- */
static ULONG64 ram[4];
static ULONG setting;
static int asked, live;
PPHYSICAL_MEMORY_RANGE MmGetPhysicalMemoryRanges(void)
{
    PPHYSICAL_MEMORY_RANGE r;
    asked++;
    if (ram[0] == 0)
        return NULL;                    /* no memory for the answer */
    r = calloc(5, sizeof(*r));
    for (int i = 0; i < 4; i++)
        r[i].NumberOfBytes.QuadPart = (LONGLONG)ram[i];
    live++;
    return r;
}
#undef ExFreePool
#define ExFreePool(p) (live--, free(p))
MW2_PLAN MwPlan;
void MwLog(MW_ADAPTER *a, PCWSTR n, ULONG v) { }
ULONG MwSetting(MW_ADAPTER *a, PCWSTR n, ULONG d) { return setting ? setting : d; }
#undef MwQuerySegment
#undef MwQuerySegment4
#include "drv.inc"

/* The segment in bytes, both forms, which have to agree. */
static ULONG64 segment(void)
{
    MW_ADAPTER *a = calloc(1, sizeof(*a));
    DXGK_SEGMENTDESCRIPTOR3 d3;
    DXGK_SEGMENTDESCRIPTOR4 d4;
    DXGK_QUERYSEGMENTOUT3 o3 = { 0 };
    DXGK_QUERYSEGMENTOUT4 o4 = { 0 };
    DXGKARG_QUERYADAPTERINFO q = { 0 };
    ULONG64 size;

    q.pOutputData = &o3;
    q.OutputDataSize = sizeof(o3);
    CHECK(MwQuerySegment(a, &q) == 0 && o3.NbSegment == 1, "count %u", o3.NbSegment);
    o3.pSegmentDescriptor = &d3;
    CHECK(MwQuerySegment(a, &q) == 0, "1.3");
    CHECK(d3.CommitLimit == d3.Size, "limit %zu of %zu", (size_t)d3.CommitLimit, (size_t)d3.Size);

    MwPlan.NbSegment = 1;
    MwPlan.SegAperture = 1;
    q.pOutputData = &o4;
    q.OutputDataSize = sizeof(o4);
    CHECK(MwQuerySegment4(a, &q) == 0 && o4.NbSegment == 1, "count %u", o4.NbSegment);
    o4.pSegmentDescriptor = (UCHAR *)&d4;
    o4.SegmentDescriptorStride = sizeof(d4);
    CHECK(MwQuerySegment4(a, &q) == 0, "2.x");
    CHECK(d4.Size == d3.Size && d4.CommitLimit == d3.Size, "2.x %zu, 1.3 %zu", (size_t)d4.Size, (size_t)d3.Size);
    size = d3.Size;
    CHECK(live == 0, "%d range lists not freed", live);
    CHECK(size % (64 * MB) == 0 && size < MK_VA_END - MK_VA_START, "%llu", (unsigned long long)size);
    free(a);
    return size / MB;
}

static ULONG64 board(ULONG64 a, ULONG64 b, ULONG64 c)
{
    ram[0] = a * MB;
    ram[1] = b * MB;
    ram[2] = c * MB;
    return segment();
}

int main(void)
{
    /* Resident at once, MB: dwm.exe and WWAHost.exe at 3840x2160, then
     * with explorer.exe and TextInputHost.exe (all that was allocated). */
    const ULONG64 stopped = 761 + 292, all = 761 + 292 + 102 + 35;
    ULONG64 s;

    s = board(3 * 1024 + 700, 100, 0);                  /* a 4 GB board, what the firmware leaves */
    CHECK(s >= stopped, "%llu MB for a working set of %llu", (unsigned long long)s, (unsigned long long)stopped);
    CHECK(s >= all, "%llu MB for %llu", (unsigned long long)s, (unsigned long long)all);
    CHECK(s <= (3 * 1024 + 800) / 2, "%llu MB is over half of the memory", (unsigned long long)s);

    s = board(1900, 0, 0);                              /* 2 GB: as it was */
    CHECK(s == 1024, "%llu", (unsigned long long)s);
    s = board(3 * 1024, 4 * 1024, 800);                 /* 8 GB */
    CHECK(s == 2048, "%llu", (unsigned long long)s);
    s = board(3 * 1024, 12 * 1024, 800);                /* 16 GB */
    CHECK(s == 2048, "%llu", (unsigned long long)s);
    s = board(0, 0, 0);                                 /* not known */
    CHECK(s == 1024, "%llu", (unsigned long long)s);

    setting = 1024;                                     /* GpuSegmentMB */
    CHECK((s = board(3800, 0, 0)) == 1024, "%llu", (unsigned long long)s);
    setting = 3584;
    CHECK((s = board(3800, 0, 0)) == 3584, "%llu", (unsigned long long)s);
    setting = 100;                                      /* out of range: not taken */
    CHECK((s = board(3 * 1024, 4 * 1024, 0)) == 2048, "%llu", (unsigned long long)s);
    setting = 1000;
    CHECK((s = board(3800, 0, 0)) == 960, "%llu", (unsigned long long)s);

    printf("segment-host: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
