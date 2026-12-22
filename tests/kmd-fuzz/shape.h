/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Requests with the right shape and the wrong numbers. A table says what
 * each word of a request is (a handle, the place of an array, its count,
 * its stride, a size, an address, a time), and shape_fill makes one from
 * the fuzzer's bytes: mostly numbers a program would send, sometimes ones
 * at the edges, sometimes an array laid over the header or over another
 * array. Included by fuzz.c (Panthor), jm.c (Panfrost) and esc_csf.c.
 */
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

struct in {
    const uint8_t *p;
    size_t n;
};

static inline void get(struct in *i, void *to, size_t n)
{
    size_t k = n < i->n ? n : i->n;

    memset(to, 0, n);
    if (k)
        memcpy(to, i->p, k);
    i->p += k;
    i->n -= k;
}

static inline uint8_t get8(struct in *i) { uint8_t v; get(i, &v, 1); return v; }
static inline uint16_t get16(struct in *i) { uint16_t v; get(i, &v, 2); return v; }
static inline uint32_t get32(struct in *i) { uint32_t v; get(i, &v, 4); return v; }
static inline uint64_t get64v(struct in *i) { uint64_t v; get(i, &v, 8); return v; }

enum { SF_END, SF_ANY, SF_HANDLE, SF_ARRAY, SF_COUNT, SF_STRIDE, SF_FLAGS, SF_SIZE, SF_VA, SF_TIME, SF_SMALL };

#define NONE 0xff
struct sfield {
    uint8_t off, size, kind;
    /* SF_ARRAY: what is in it, and where its count and stride are */
    uint8_t count, stride;
    const struct shape *elem;
};
struct shape {
    uint32_t nr;
    uint16_t size;
    struct sfield f[13];
};
#define SF(T, m, k) { offsetof(T, m), sizeof(((T *)0)->m), k, NONE, NONE, NULL }
#define SA(T, m, c, e) { offsetof(T, m), sizeof(((T *)0)->m), SF_ARRAY, offsetof(T, c), NONE, e }
#define SAS(T, m, c, s, e) { offsetof(T, m), sizeof(((T *)0)->m), SF_ARRAY, offsetof(T, c), offsetof(T, s), e }

static const struct shape sh_handle = { 0, 4, { { 0, 4, SF_HANDLE, NONE, NONE, NULL } } };
static const struct shape sh_point = { 0, 8, { { 0, 8, SF_SMALL, NONE, NONE, NULL } } };

static inline uint64_t shape_pick(struct in *in, int kind, size_t len)
{
    static const uint64_t edge[] = { 0, 1, 7, 8, 63, 64, 65, 255, 256, 257, 4095, 4096, 4097, 65535, 65536, 0x10001,
                                     0x20000, 0x40000000, 0x40000001, 0x7fffffff, 0x80000000u, 0xfffffff8u,
                                     0xffffffffu, 0x100000000ull, 0x7fffffffffffffffull, 0x8000000000000000ull,
                                     0xfffffffffffff000ull, 0xffffffffffffffffull };
    uint8_t c = get8(in);

    if (c >= 0xe8)
        return edge[get8(in) % (sizeof(edge) / sizeof(edge[0]))];
    switch (kind) {
    case SF_HANDLE: return c < 0xc0 ? 1 + c % 5 : (uint64_t)(1 + c % 4) << 16 | (c & 3);
    case SF_COUNT:  return c % 6;
    case SF_STRIDE: return (uint64_t)(c % 9) * 8;
    case SF_FLAGS:  return c < 0x60 ? 0 : c < 0xc0 ? 1ull << (c & 31) : get32(in);
    case SF_SIZE:   return (uint64_t)(1 + c % 24) << (c & 1 ? 12 : 9);
    case SF_VA:     return (c & 1 ? 0x2000000ull : 0) + (uint64_t)get8(in) * 4096 + (c & 2 ? get8(in) : 0);
    case SF_TIME:   return c < 0x80 ? 0 : c * 1000ull;
    case SF_SMALL:  return c % 8;
    case SF_ARRAY:  return c < 0x80 ? c : len > c ? len - c : 0;
    default:        return get32(in);
    }
}

static inline void shape_put(uint8_t *b, size_t len, size_t at, size_t size, uint64_t v)
{
    if (at <= len && size <= len - at)
        memcpy(b + at, &v, size);       /* little endian, as the board */
}

/* One struct at `at`; *tail is where the next array may go. */
static inline void shape_fill(struct in *in, uint8_t *b, size_t len, size_t at, const struct shape *s, size_t *tail,
                              int depth)
{
    const struct sfield *f;

    for (f = s->f; f < s->f + 13 && f->kind != SF_END; f++) {
        uint32_t n, i;
        size_t to;
        uint8_t how;

        if (f->kind != SF_ARRAY) {
            shape_put(b, len, at + f->off, f->size, shape_pick(in, f->kind, len));
            continue;
        }
        how = get8(in);
        if (how >= 0xd0 || !f->elem) {
            shape_put(b, len, at + f->off, f->size, shape_pick(in, SF_ARRAY, len));
            if (f->count != NONE)
                shape_put(b, len, at + f->count, 4, shape_pick(in, SF_COUNT, len));
            if (f->stride != NONE)
                shape_put(b, len, at + f->stride, 4, shape_pick(in, SF_STRIDE, len));
            continue;
        }
        n = how % 5;
        /* over the header, or over what is already there, now and then */
        to = how >= 0xa0 ? (size_t)get8(in) % (len + 1) & ~(size_t)3 : *tail;
        shape_put(b, len, at + f->off, f->size, n ? to : 0);
        shape_put(b, len, at + f->count, 4, n);
        if (f->stride != NONE)
            shape_put(b, len, at + f->stride, 4, f->elem->size);
        if (to == *tail)
            *tail += (size_t)n * f->elem->size;
        for (i = 0; i < n && depth < 3; i++)
            shape_fill(in, b, len, to + (size_t)i * f->elem->size, f->elem, tail, depth + 1);
    }
}

/* The length of a request of this shape: with room for arrays, or short. */
static inline size_t shape_len(struct in *in, const struct shape *s)
{
    uint8_t c = get8(in);

    if (c >= 0xf0)
        return (size_t)(c & 15) < s->size ? s->size - (size_t)(c & 15) - 1 : 0;
    return s->size + (size_t)(c >> 1) * 4;
}

/* The words of an answer that the driver changed (was: the request; what a
 * program sent it may get back, and the fuzzer can learn an address from
 * the comparisons below). Not instrumented for that reason too. */
#if defined(__clang__)
#define NO_COVERAGE __attribute__((no_sanitize("coverage")))
#else
#define NO_COVERAGE
#endif
static inline NO_COVERAGE int shape_word(const uint8_t *b, const uint8_t *was, size_t len, size_t *i, uint64_t *v)
{
    for (; *i + 8 <= len; *i += 8) {
        if (!memcmp(b + *i, was + *i, 8))
            continue;
        memcpy(v, b + *i, 8);
        *i += 8;
        if (*v >= 1ull << 40 && *v < 1ull << 48)        /* where a Linux program's memory is */
            return 1;
    }
    return 0;
}

static inline uint8_t *shape_copy(const uint8_t *b, size_t len)
{
    uint8_t *c = (uint8_t *)malloc(len + !len);

    if (!c)
        abort();
    memcpy(c, b, len);
    return c;
}

/* A request with plain values: every handle and count 1, each array right
 * behind the struct. */
static inline void shape_plain(uint8_t *b, size_t len, const struct shape *s, uint64_t v)
{
    const struct sfield *f;

    for (f = s->f; f < s->f + 13 && f->kind != SF_END; f++) {
        shape_put(b, len, f->off, f->size, f->kind == SF_ARRAY ? s->size : v);
        if (f->kind == SF_ARRAY && f->count != NONE)
            shape_put(b, len, f->count, 4, v);
        if (f->kind == SF_ARRAY && f->stride != NONE)
            shape_put(b, len, f->stride, 4, f->elem->size);
    }
}
