// SPDX-License-Identifier: GPL-2.0
/* CsfFaultLog's decisions: drivers/maliwddm/csffault_calc.h. */
#include <stdio.h>
#include "../../drivers/maliwddm/csffault_calc.h"

static int checks, failures;
#define CHECK_EQ(a, b) do { unsigned long long _a = (unsigned long long)(a), _b = (unsigned long long)(b); \
    checks++; if (_a != _b) { failures++; \
    fprintf(stderr, "FAIL %s:%d: %s == 0x%llx, want 0x%llx\n", __FILE__, __LINE__, #a, _a, _b); } } while (0)

int main(void)
{
    const unsigned long long va = 0x4d70000, other = 0x4d60000;

    /* The board's fault, 2026-12-24: a read by shader core 0's texture unit. */
    CHECK_EQ(MwFlAccess(0xC002C3), 2);
    CHECK_EQ(MwFlShaderCore(0xC002C3), 1);
    CHECK_EQ(MwFlUnit(0xC002C3), 12);
    CHECK_EQ(MwFlIsTextureRead(0xC002C3), 1);
    /* The same unit's write, an instruction cache's read, the load/store
     * cache, a core that is no shader core (the tiler, 51). */
    CHECK_EQ(MwFlIsTextureRead(0xC003C3), 0);
    CHECK_EQ(MwFlIsTextureRead(0x0002C3), 0);
    CHECK_EQ(MwFlIsTextureRead(0x1C002C3), 0);
    CHECK_EQ(MwFlIsTextureRead((51u << 25) | 0xC002C3), 0);
    CHECK_EQ(MwFlAccess(0x1C1), 1);

    /* Mapped now, whatever the adapter says. */
    CHECK_EQ(MwFlKind(MW_FL_WHERE_RESIDENT, 0, va, 3, 1, 0), MW_FL_MAPPED);
    CHECK_EQ(MwFlKind(MW_FL_WHERE_RESIDENT, 0, 0, 0, 0, 0), MW_FL_MAPPED);
    /* Just unmapped: the allocation still lives, or does not, or the
     * address is another's already. */
    CHECK_EQ(MwFlKind(MW_FL_WHERE_GONE, va, va, 1, 0, 0), MW_FL_EVICTED);
    CHECK_EQ(MwFlKind(MW_FL_WHERE_GONE, va, 0, 0, 0, 0), MW_FL_DESTROYED);
    CHECK_EQ(MwFlKind(MW_FL_WHERE_GONE, va, other, 2, 1, 0), MW_FL_DESTROYED);
    CHECK_EQ(MwFlKind(MW_FL_WHERE_GONE, va, va, 0, 0, 0), MW_FL_DESTROYED);
    /* Nothing remembered: a live allocation never resident, one that was,
     * one the adapter holds mapped. */
    CHECK_EQ(MwFlKind(MW_FL_WHERE_UNKNOWN, 0, va, 0, 0, 0), MW_FL_NEVER);
    CHECK_EQ(MwFlKind(MW_FL_WHERE_UNKNOWN, 0, va, 4, 0, 0), MW_FL_EVICTED_OLD);
    CHECK_EQ(MwFlKind(MW_FL_WHERE_UNKNOWN, 0, va, 4, 1, 0), MW_FL_MAPPED);
    /* A live allocation holds it: not "past the end" of its neighbour. */
    CHECK_EQ(MwFlKind(MW_FL_WHERE_UNKNOWN, 0, va, 0, 0, 1), MW_FL_NEVER);
    /* No allocation. */
    CHECK_EQ(MwFlKind(MW_FL_WHERE_UNKNOWN, 0, 0, 0, 0, 1), MW_FL_PAST_END);
    CHECK_EQ(MwFlKind(MW_FL_WHERE_UNKNOWN, 0, 0, 0, 0, 0), MW_FL_FREE);
    CHECK_EQ(MwFlKind(MW_FL_WHERE_OUTSIDE, 0, 0, 0, 0, 0), MW_FL_OUTSIDE);
    CHECK_EQ(MwFlKind(MW_FL_WHERE_OUTSIDE, 0, va, 1, 1, 1), MW_FL_OUTSIDE);

    printf("fault-host: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
