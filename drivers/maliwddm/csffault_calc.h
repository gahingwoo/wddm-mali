/* SPDX-License-Identifier: GPL-2.0 */
/*
 * CsfFaultLog (docs/dev/G610-FAULTS.md): what an MMU fault's address was,
 * from what the CSF layer remembers of its mappings (csf_wddm.c,
 * CSF_FAULT_*) and what the adapter knows of its allocations. The decision
 * only; csfgpu.c gathers both. Plain C, so that tests/fault-host builds it.
 *
 * The first five kinds say the pages were mapped at some time, the others
 * that they never were.
 */
#ifndef MW_CSFFAULT_CALC_H
#define MW_CSFFAULT_CALC_H

#define MW_FL_MAPPED        1   /* inside an allocation that is mapped now: the tables or the TLB */
#define MW_FL_EVICTED       2   /* unmapped a moment ago, the allocation lives: VidMm took it back */
#define MW_FL_DESTROYED     3   /* unmapped a moment ago, the allocation is gone: used after free */
#define MW_FL_NEVER         4   /* a live allocation VidMm never made resident: no list named it */
#define MW_FL_EVICTED_OLD   5   /* a live allocation, resident once, unmapped longer ago */
#define MW_FL_PAST_END      6   /* in no allocation, up to 16 pages past the end of one */
#define MW_FL_FREE          7   /* in no allocation */
#define MW_FL_OUTSIDE       8   /* not an allocation's address */
#define MW_FL_KINDS         9

/* csf_wddm.h's CSF_FAULT_*, repeated so that this header stands alone;
 * csfgpu.c asserts they are the same. */
#define MW_FL_WHERE_RESIDENT    0
#define MW_FL_WHERE_GONE        1
#define MW_FL_WHERE_UNKNOWN     2
#define MW_FL_WHERE_OUTSIDE     3

/* Where, GoneVa: the CSF layer's answer and, for GONE, the address of the
 * mapping that went. AllocVa: the live allocation that holds the fault
 * address now (0 none), Maps how often it was made resident, Mapped whether
 * it is. Past: not 0 if the address is just past the end of a mapping or
 * of a live allocation. */
static inline unsigned MwFlKind(unsigned Where, unsigned long long GoneVa, unsigned long long AllocVa,
                                unsigned Maps, int Mapped, int Past)
{
    if (Where == MW_FL_WHERE_OUTSIDE)
        return MW_FL_OUTSIDE;
    if (Where == MW_FL_WHERE_RESIDENT)
        return MW_FL_MAPPED;
    if (Where == MW_FL_WHERE_GONE)
        /* The same allocation still there, resident before: evicted. A
         * new one at the address, or none: the old one was destroyed. */
        return AllocVa != 0 && AllocVa == GoneVa && Maps != 0 ? MW_FL_EVICTED : MW_FL_DESTROYED;
    if (AllocVa != 0)
        return Maps == 0 ? MW_FL_NEVER : Mapped ? MW_FL_MAPPED : MW_FL_EVICTED_OLD;
    return Past ? MW_FL_PAST_END : MW_FL_FREE;
}

/* AS_FAULTSTATUS of an arch 10 Mali (kbase's fault decoder): the access in
 * bits 9:8 (0 atomic, 1 execute, 2 read, 3 write); the source in bits
 * 31:16, whose bits 15:9 name the core (0 to 31: a shader core), bit 8 its
 * load/store cache, bits 7:4 the unit inside it. A shader core's read by
 * units 12 to 15 is a texture unit's (tmu0, tmu1, tma0, tma1); 0 and 1
 * are its instruction caches. */
static inline unsigned MwFlAccess(unsigned Status)
{
    return (Status >> 8) & 3;
}

static inline int MwFlShaderCore(unsigned Status)
{
    unsigned src = Status >> 16;

    return (src >> 9) < 32 && !(src & 0x100);
}

static inline unsigned MwFlUnit(unsigned Status)
{
    return (Status >> 20) & 0xf;
}

static inline int MwFlIsTextureRead(unsigned Status)
{
    return MwFlAccess(Status) == 2 && MwFlShaderCore(Status) && MwFlUnit(Status) >= 12;
}

#endif
