/* SPDX-License-Identifier: GPL-2.0-only */
/* What a batch of uploads loads and stores, against each on its own. */
#include <stdio.h>
#include <stdlib.h>
#include "pan_upload.inc"

static int checks, fails;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; \
    printf("FAIL line %d: %s: ", __LINE__, #c); printf(__VA_ARGS__); printf("\n"); } } while (0)

int main(void)
{
    const struct pan_upload_box none = {~0u, ~0u, 0, 0};
    struct pan_upload_box have = none;
    unsigned batches = 1;

    CHECK(pan_upload_joins(none, (struct pan_upload_box){0, 0, 4096, 4096}), "the first");
    /* Glyphs side by side in an atlas: one batch. */
    for (unsigned i = 0; i < 20; i++) {
        struct pan_upload_box g = {i * 24, 0, i * 24 + 20, 32};
        if (!pan_upload_joins(have, g))
            batches++;
        have.x0 = have.x0 < g.x0 ? have.x0 : g.x0;
        have.y0 = 0;
        have.x1 = g.x1;
        have.y1 = 32;
    }
    CHECK(batches == 1, "%u batches", batches);
    /* Two glyphs in opposite corners of a large one: not the whole atlas. */
    CHECK(!pan_upload_joins((struct pan_upload_box){0, 0, 32, 32}, (struct pan_upload_box){4000, 4000, 4032, 4032}),
          "16 million pixels for 2048");
    CHECK(pan_upload_joins((struct pan_upload_box){0, 0, 32, 32}, (struct pan_upload_box){200, 200, 232, 232}),
          "a small texture");
    /* Whatever comes: never more than twice the pixels, beyond a small area
     * for each batch. */
    srand(1);
    for (int t = 0; t < 2000; t++) {
        uint64_t drawn = 0;
        have = none;
        for (int i = 0; i < 30; i++) {
            unsigned x = (unsigned)rand() % 4000, y = (unsigned)rand() % 4000;
            struct pan_upload_box b = {x, y, x + 1 + (unsigned)rand() % 96, y + 1 + (unsigned)rand() % 96};
            if (pan_upload_joins(have, b) && pan_upload_area(have)) {
                struct pan_upload_box u = {have.x0 < b.x0 ? have.x0 : b.x0, have.y0 < b.y0 ? have.y0 : b.y0,
                                           have.x1 > b.x1 ? have.x1 : b.x1, have.y1 > b.y1 ? have.y1 : b.y1};
                const uint64_t limit = 2 * (pan_upload_area(have) + pan_upload_area(b));
                CHECK(pan_upload_area(u) <= (limit > PAN_UPLOAD_SMALL ? limit : PAN_UPLOAD_SMALL), "%llu",
                      (unsigned long long)pan_upload_area(u));
                have = u;
            } else {
                have = b;
            }
            drawn += pan_upload_area(b);
        }
        CHECK(drawn > 0, "nothing");
    }
    printf("upload-host: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
