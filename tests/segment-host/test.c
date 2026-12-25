// SPDX-License-Identifier: GPL-2.0
/* segment-host: the size of the GPU's segment (drivers/maliwddm/segment_calc.h). */
#include <stdio.h>
#include "../../drivers/maliwddm/segment_calc.h"

static unsigned checks, failures;
#define CHECK(c) do { checks++; if (!(c)) { failures++; printf("FAIL %d: %s\n", __LINE__, #c); } } while (0)

int main(void)
{
    /* Off, or no idea of the RAM: what it always was. */
    for (unsigned ram = 0; ram < 40000; ram += 7)
        CHECK(MwSegmentMb(0, ram) == 1024);
    CHECK(MwSegmentMb(1, 0) == 1024);
    /* The boards: what Windows sees of 2, 4, 8, 16 and 32 GB. */
    CHECK(MwSegmentMb(1, 1900) == 1024);
    CHECK(MwSegmentMb(1, 3800) == 1536 && MwSegmentMb(1, 4096) == 1536);
    CHECK(MwSegmentMb(1, 7700) == 3072 && MwSegmentMb(1, 8192) == 3072);
    CHECK(MwSegmentMb(1, 15900) == 3072 && MwSegmentMb(1, 32000) == 3072);
    CHECK(MwSegmentMb(1, 0xffffffffu) == 3072);
    /* Never less than before, never less with more RAM, and room for
     * addresses of what is not resident. */
    for (unsigned ram = 1, last = 0; ram < 40000; ram++) {
        unsigned mb = MwSegmentMb(1, ram);
        CHECK(mb >= 1024 && mb >= last && mb <= 3072 && mb % 128 == 0);
        last = mb;
    }
    /* As asked, within bounds. */
    CHECK(MwSegmentMb(2, 8192) == 256 && MwSegmentMb(2048, 0) == 2048 && MwSegmentMb(2100, 4096) == 2048);
    CHECK(MwSegmentMb(4096, 16384) == 3584 && MwSegmentMb(0xffffffffu, 16384) == 3584);
    printf("%u checks, %u failed\n", checks, failures);
    return failures != 0;
}
