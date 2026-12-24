// SPDX-License-Identifier: GPL-2.0
/* gpufw_calc.h: the firmware's GPU clock limit is taken only when it holds
 * together, and nothing comes out above the operating points, the
 * regulator's range or what the CRU gives. */
#include <stdio.h>

#include "../../drivers/maliwddm/gpufw_calc.h"

static int fails;
#define CHECK(cond, ...)                 \
    do {                                 \
        if (!(cond)) {                   \
            fails++;                     \
            printf("FAIL: " __VA_ARGS__); \
            printf("\n");                \
        }                                \
    } while (0)

int main(void)
{
    const MW_FW_GPU_SOC *s = &MwFwG52Soc;
    unsigned long top, rail;

    CHECK(s->N == 8 && s->Opp[s->N - 1].Mhz == 950, "mainline's table ends at 950 MHz");
    CHECK(MwFwGpuHardMaxUv(s) == 850000ul && MwFwGpuHardMaxUv(s) <= s->RegMaxUv,
          "850 mV, inside the regulator's 900 mV");
    for (unsigned i = 1; i < s->N; i++)
        CHECK(s->Opp[i].Mhz > s->Opp[i - 1].Mhz && s->Opp[i].Uv >= s->Opp[i - 1].Uv, "table rises at %u", i);
    CHECK(MwFwGpuRequiredUv(s, 594000000ul) == 700000ul, "594 MHz: 700 mV");
    CHECK(MwFwGpuRequiredUv(s, 702000000ul) == 775000ul, "702 MHz is held to the 800 MHz point");
    CHECK(MwFwGpuRequiredUv(s, 950000001ul) == 0, "above the table: nothing");

    CHECK(!MwFwGpuLimit(s, MW_FW_GPU_ABSENT, MW_FW_GPU_ABSENT, &top, &rail) && top == 600000000ul &&
          rail == 700000ul, "old firmware: 600 MHz");
    CHECK(MwFwGpuLimit(s, 800, 775000, &top, &rail) && top == 800000000ul && rail == 775000ul, "800 at 775 mV");
    CHECK(MwFwGpuLimit(s, 950, 850000, &top, &rail) && top == 950000000ul, "950 at 850 mV");
    CHECK(MwFwGpuLimit(s, 600, 750000, &top, &rail) && top == 600000000ul && rail == 750000ul,
          "the option at its default, said aloud");
    CHECK(!MwFwGpuLimit(s, 800, 750000, &top, &rail) && top == 600000000ul, "800 on 750 mV refused");
    CHECK(!MwFwGpuLimit(s, 951, 850000, &top, &rail), "above 950 MHz refused");
    CHECK(!MwFwGpuLimit(s, 950, 856250, &top, &rail), "above 850 mV refused");
    CHECK(!MwFwGpuLimit(s, 950, 900001, &top, &rail), "above the regulator's range refused");
    CHECK(!MwFwGpuLimit(s, 0, 850000, &top, &rail) && !MwFwGpuLimit(s, 800, 0, &top, &rail), "zeros refused");
    CHECK(!MwFwGpuLimit(s, 500, 775000, &top, &rail) && top == 600000000ul, "a limit below the default refused");

    /* The G52's ceiling: never above SPLL / 1, the safe clock when hot. */
    CHECK(MwFwG52TopHz(MW_FW_GPU_ABSENT, MW_FW_GPU_ABSENT, 0) == 600000000ul, "old firmware: 600");
    CHECK(MwFwG52TopHz(800, 775000, 0) == 702000000ul, "800 allowed: 702 from the CRU");
    CHECK(MwFwG52TopHz(950, 850000, 0) == 702000000ul, "950 allowed: still 702, no PVTPLL");
    CHECK(MwFwG52TopHz(700, 725000, 0) == 700000000ul, "700 allowed at 725 mV: a ceiling under SPLL / 1, so 594");
    CHECK(MwFwG52TopHz(800, 775000, 1) == 594000000ul, "hot: 594");
    CHECK(MwFwG52TopHz(600, 750000, 1) == 594000000ul, "hot at the default: 594");
    for (unsigned long mhz = 0; mhz <= 1300; mhz += 25)
        for (unsigned long uv = 500000ul; uv <= 1000000ul; uv += 6250ul)
            for (int hot = 0; hot < 2; hot++) {
                unsigned long t = MwFwG52TopHz(mhz, uv, hot);
                int taken = MwFwGpuLimit(s, mhz, uv, &top, &rail);

                CHECK(t <= MW_FW_G52_CRU_MAX_HZ && MwFwGpuRequiredUv(s, t) != 0 &&
                      MwFwGpuRequiredUv(s, t) <= rail && (!hot || t <= MW_FW_G52_SAFE_HZ),
                      "%lu MHz %lu uV hot %d gives %lu", mhz, uv, hot, t);
                CHECK(!taken || (uv <= 850000ul && mhz <= 950 && MwFwGpuRequiredUv(s, mhz * 1000000ul) <= uv),
                      "%lu MHz %lu uV taken", mhz, uv);
            }
    printf(fails ? "gpufw-host: %d FAILED\n" : "gpufw-host: ok\n", fails);
    return fails != 0;
}
