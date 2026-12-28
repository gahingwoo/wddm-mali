// SPDX-License-Identifier: GPL-2.0-only
/* The tiler heap comes with the first batch that asks, once, whoever asks;
 * and with little memory a smaller one, or none and no crash. */
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct panfrost_bo { size_t size; };
struct panfrost_device { struct panfrost_bo *tiler_heap; pthread_mutex_t tiler_heap_lock; };
#define PAN_BO_INVISIBLE 1
#define PAN_BO_GROWABLE 2
static size_t room;             /* the largest buffer there is memory for */
static int made, refused;
static struct panfrost_bo *
panfrost_bo_create(struct panfrost_device *dev, size_t size, unsigned flags, const char *label)
{
    struct panfrost_bo *b;
    (void)dev; (void)label;
    if (size > room || flags != (PAN_BO_INVISIBLE | PAN_BO_GROWABLE)) { refused++; return NULL; }
    made++;
    b = malloc(sizeof(*b));
    b->size = size;
    return b;
}
static const char *file;        /* C:\mali\heap-mb */
static FILE *open_it(const char *p, const char *m)
{
    (void)m;
    return file && !strcmp(p, "C:\\mali\\heap-mb") ? fmemopen((void *)(size_t)file, strlen(file), "r") : NULL;
}
#define fopen open_it
#ifdef AS_WINDOWS
#define _WIN32 1
#define FULL 32u
#else
#define FULL 128u
#endif
#include "pan_tiler_heap.inc"

static int checks, fails;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; printf("FAIL %d: ", __LINE__); printf(__VA_ARGS__); puts(""); } } while (0)

static struct panfrost_device dev;
static void fresh(size_t mb) { free(dev.tiler_heap); dev.tiler_heap = NULL; room = mb << 20; made = refused = 0; }
static void *ask(void *p) { (void)p; return pan_tiler_heap_get(&dev); }
static unsigned mb(void) { struct panfrost_bo *b = pan_tiler_heap_get(&dev); return b ? (unsigned)(b->size >> 20) : 0; }

int main(void)
{
    pthread_t t[8];
    void *r[8];

    pthread_mutex_init(&dev.tiler_heap_lock, NULL);
    fresh(1024);
    CHECK(!dev.tiler_heap && !made, "nothing before a batch asks");
    for (int i = 0; i < 8; i++) pthread_create(&t[i], NULL, ask, NULL);
    for (int i = 0; i < 8; i++) pthread_join(t[i], &r[i]);
    for (int i = 0; i < 8; i++) CHECK(r[i] && r[i] == r[0], "thread %d has another heap", i);
    CHECK(made == 1 && mb() == FULL && made == 1, "%d made, %u MB", made, mb());

    fresh(FULL - 1);
    CHECK(mb() == FULL / 4 && refused == 1, "a quarter when there is no room for it: %u MB", mb());
    fresh(2);
    CHECK(mb() == 2, "2 MB: %u", mb());
    fresh(1);
    CHECK(mb() == 0 && !dev.tiler_heap, "none");
    room = 1024 << 20;
    CHECK(mb() == FULL, "and asked for again by the next batch");

    fresh(1024);
    file = "4\n";
#ifdef AS_WINDOWS
    CHECK(mb() == 4, "heap-mb 4: %u", mb());
    fresh(1024); file = "1"; CHECK(mb() == 32, "1 is too small: %u", mb());
    fresh(1024); file = "x"; CHECK(mb() == 32, "no number: %u", mb());
#else
    CHECK(mb() == 128, "not read on Linux: %u", mb());
#endif
    free(dev.tiler_heap);
    printf("heap-host: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
