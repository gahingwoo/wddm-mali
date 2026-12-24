// SPDX-License-Identifier: GPL-2.0-only
/*
 * MwAfbc76Place (afbc76_calc.h): which Cluster window of the RK3576 can take
 * the primary, on layer-select values as rk3576_vop2_setup_layer_mixer
 * (Linux rockchip_vop2_reg.c) would write them.
 */
#include <stdio.h>
#include "afbc76_calc.h"

static int fails, checks;

#define CHECK(cond)                                                            \
    do {                                                                       \
        checks++;                                                              \
        if (!(cond)) {                                                         \
            fails++;                                                           \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);             \
        }                                                                      \
    } while (0)

/* Four layers, bottom first. */
#define SEL(a, b, c, d) ((mwh_u32)(a) | (mwh_u32)(b) << 4 | (mwh_u32)(c) << 8 | (mwh_u32)(d) << 12)

int main(void)
{
    unsigned c, lc, le;

    CHECK(R76A_CLUSTER(0) == 0x1000 && R76A_CLUSTER(1) == 0x1200);
    CHECK(R76A_OVL_LAYER_SEL(0) == 0x604 && R76A_OVL_LAYER_SEL(1) == 0x704 && R76A_OVL_LAYER_SEL(2) == 0x804);
    CHECK(MwAfbc76EsmartLayerId(0, 0) == 2 && MwAfbc76EsmartLayerId(0, 2) == 3);
    CHECK(MwAfbc76EsmartLayerId(0, 1) == 0xF && MwAfbc76EsmartLayerId(1, 0) == 0xF);
    CHECK(MwAfbc76EsmartLayerId(1, 1) == 2 && MwAfbc76EsmartLayerId(1, 3) == 3);
    CHECK(MwAfbc76EsmartLayerId(2, 3) == 3 && MwAfbc76EsmartLayerId(3, 0) == 0xF && MwAfbc76EsmartLayerId(0, 4) == 0xF);

    /* VP0: Cluster0, Cluster1, Esmart0, Esmart2. Both Clusters on VP0. */
    c = lc = le = 9;
    CHECK(MwAfbc76Place(0, SEL(0, 1, 2, 3), 0, 0, 0, &c, &lc, &le) == MW_AFBC76_OK);
    CHECK(c == 0 && lc == 0 && le == 2);
    CHECK(MwAfbc76Place(0, SEL(0, 1, 2, 3), 0, 0, 2, &c, &lc, &le) == MW_AFBC76_OK && c == 0 && le == 3);
    /* Cluster0 routed to VP1: the next one. */
    CHECK(MwAfbc76Place(0, SEL(0, 1, 2, 3), 1, 0, 0, &c, &lc, &le) == MW_AFBC76_OK && c == 1 && lc == 1 && le == 2);
    /* Neither routed here. Bits above 1:0 are not the port. */
    CHECK(MwAfbc76Place(0, SEL(0, 1, 2, 3), 1, 1, 0, &c, &lc, &le) == MW_AFBC76_NO_CLUSTER);
    CHECK(MwAfbc76Place(0, SEL(0, 1, 2, 3), 0xFFFFFFFC, 1, 0, &c, &lc, &le) == MW_AFBC76_OK && c == 0);
    /* The Esmart alone, at the bottom. */
    CHECK(MwAfbc76Place(0, SEL(2, 0xF, 0xF, 0xF), 0, 0, 0, &c, &lc, &le) == MW_AFBC76_NO_CLUSTER);
    /* A Cluster above the Esmart is of no use. */
    CHECK(MwAfbc76Place(0, SEL(2, 0, 0xF, 0xF), 0, 0, 0, &c, &lc, &le) == MW_AFBC76_NO_CLUSTER);
    /* Cluster1 under Esmart2, a layer off between. */
    c = lc = le = 9;
    CHECK(MwAfbc76Place(0, SEL(1, 0xF, 3, 0xF), 0, 0, 2, &c, &lc, &le) == MW_AFBC76_OK && c == 1 && lc == 0 && le == 2);
    /* The Esmart not on a layer; an Esmart VP0 cannot have; no such Esmart. */
    CHECK(MwAfbc76Place(0, 0xFFFF, 0, 0, 0, &c, &lc, &le) == MW_AFBC76_NO_PORT);
    CHECK(MwAfbc76Place(0, SEL(0, 1, 2, 3), 0, 0, 1, &c, &lc, &le) == MW_AFBC76_NO_PORT);
    CHECK(MwAfbc76Place(0, SEL(0, 1, 2, 3), 0, 0, 4, &c, &lc, &le) == MW_AFBC76_NO_PORT);

    /* VP1: Esmart1 is id 2, Esmart3 id 3; the Clusters have to say port 1. */
    CHECK(MwAfbc76Place(1, SEL(1, 2, 0xF, 0xF), 0, 1, 1, &c, &lc, &le) == MW_AFBC76_OK && c == 1 && lc == 0 && le == 1);
    CHECK(MwAfbc76Place(1, SEL(1, 2, 0xF, 0xF), 0, 0, 1, &c, &lc, &le) == MW_AFBC76_NO_CLUSTER);
    CHECK(MwAfbc76Place(1, SEL(0, 1, 2, 3), 1, 1, 3, &c, &lc, &le) == MW_AFBC76_OK && c == 0 && le == 3);
    CHECK(MwAfbc76Place(1, SEL(0, 1, 2, 3), 1, 1, 0, &c, &lc, &le) == MW_AFBC76_NO_PORT);

    /* VP2: Esmarts only, ids 0 to 3 are Esmarts there, not Clusters. */
    CHECK(MwAfbc76Place(2, SEL(0, 1, 2, 3), 2, 2, 2, &c, &lc, &le) == MW_AFBC76_NO_VP);
    CHECK(MwAfbc76Place(2, SEL(0xF, 0xF, 0xF, 0xF), 0, 0, 2, &c, &lc, &le) == MW_AFBC76_NO_PORT);
    CHECK(MwAfbc76Place(3, SEL(0, 1, 2, 3), 0, 0, 0, &c, &lc, &le) == MW_AFBC76_NO_PORT);

    printf("afbc76-host: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
