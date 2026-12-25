// SPDX-License-Identifier: GPL-2.0
/* gpufw_calc.h: the firmware's GPU clock limit is taken only when it holds
 * together, and nothing comes out above the operating points, the
 * regulator's range or what the CRU gives. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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
    /* The _DSD as Windows hands it over. */
    {
        unsigned char b[256], *q = b;
        unsigned long m, u;
        unsigned char *pkg, *p1, *p2;
#define ARG(type, len) (q[0] = (type), q[1] = 0, q[2] = (unsigned char)(len), q[3] = 0, q += 4)
        memset(b, 0xA5, sizeof(b));
        ARG(MW_FW_ARG_BUFFER, 16), memset(q, 0x11, 16), q += 16;
        pkg = q, ARG(MW_FW_ARG_PACKAGE, 0);
        p1 = q, ARG(MW_FW_ARG_PACKAGE, 0);
        ARG(MW_FW_ARG_STRING, sizeof(MW_FW_GPU_PROP_LIMIT)), memcpy(q, MW_FW_GPU_PROP_LIMIT, sizeof(MW_FW_GPU_PROP_LIMIT));
        q += sizeof(MW_FW_GPU_PROP_LIMIT);
        ARG(MW_FW_ARG_INTEGER, 4), q[0] = 0x20, q[1] = 0x03, q[2] = q[3] = 0, q += 4;     /* 800 */
        p1[2] = (unsigned char)(q - p1 - 4);
        p2 = q, ARG(MW_FW_ARG_PACKAGE, 0);
        ARG(MW_FW_ARG_STRING, sizeof(MW_FW_GPU_PROP_RAIL)), memcpy(q, MW_FW_GPU_PROP_RAIL, sizeof(MW_FW_GPU_PROP_RAIL));
        q += sizeof(MW_FW_GPU_PROP_RAIL);
        ARG(MW_FW_ARG_INTEGER, 8), memset(q, 0, 8), q[0] = 0x58, q[1] = 0xD3, q[2] = 0x0B, q += 8;   /* 775000 */
        p2[2] = (unsigned char)(q - p2 - 4);
        pkg[2] = (unsigned char)(q - pkg - 4);
        MwFwGpuParse(b, (unsigned long)(q - b), &m, &u);
        CHECK(m == 800 && u == 775000, "_DSD parsed: %lu MHz %lu uV", m, u);
        CHECK(MwFwG52TopHz(m, u, 0) == 702000000ul, "and gives 702 MHz");
        /* Cut anywhere: no read past the end (the sanitizer watches), and
         * never a value that was not whole. */
        for (unsigned long len = 0; len < (unsigned long)(q - b); len++) {
            unsigned char *c = malloc(len ? len : 1);

            memcpy(c, b, len);
            MwFwGpuParse(c, len, &m, &u);
            CHECK(m == MW_FW_GPU_ABSENT || m == 800, "cut at %lu: %lu MHz", len, m);
            CHECK(u == MW_FW_GPU_ABSENT, "cut at %lu: %lu uV", len, u);
            free(c);
        }
        /* Garbage of every byte value: only no crash is asked. */
        for (unsigned v = 0; v < 256; v++) {
            unsigned char *c = malloc(64);

            memset(c, (int)v, 64);
            MwFwGpuParse(c, 64, &m, &u);
            free(c);
        }
        b[0] = MW_FW_ARG_STRING;
        MwFwGpuParse(b, (unsigned long)(q - b), &m, &u);
        CHECK(m == MW_FW_GPU_ABSENT && u == MW_FW_GPU_ABSENT, "no UUID buffer first: nothing taken");
    }
    printf(fails ? "gpufw-host: %d FAILED\n" : "gpufw-host: ok\n", fails);
    return fails != 0;
}
