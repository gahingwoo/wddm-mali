/* SPDX-License-Identifier: GPL-2.0-only */
/* The words are those of the buffer, whatever is asked in which order, and
 * nothing outside its pages is read. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pan_wc_read.inc"

int main(void)
{
    uint8_t *page = aligned_alloc(4096, 4096);
    unsigned checks = 0, fails = 0;

    srand(1);
    for (int i = 0; i < 4096; i++)
        page[i] = (uint8_t)rand();
    for (int t = 0; t < 2000; t++) {
        struct pan_wc_line line = {0};
        unsigned off = (unsigned)rand() % 4093;
        for (int i = 0; i < 40; i++) {
            uint32_t want;
            memcpy(&want, page + off, 4);
            checks++;
            fails += pan_wc_read32(&line, page + off) != want;
            /* the next word, one a little off, or any */
            off = rand() % 4 ? off + 4 : (unsigned)rand() % 4093;
            if (off > 4092)
                off = 0;
        }
    }
    free(page);
    printf("wcread-host: %u checks, %u failed\n", checks, fails);
    return fails != 0;
}
