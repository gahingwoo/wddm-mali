/* SPDX-License-Identifier: GPL-2.0-only */
/* Mesa patch's util/mali_count.h: the names, and a merge flag to test with. */
#pragma once
#include <stdint.h>
#include <string.h>
#define MALI_COUNT_KINDS 12
#define MALI_COUNT_FLAG_COPY_GPU   0x1u
#define MALI_COUNT_FLAG_READBACK_1 0x2u
#define MALI_COUNT_FLAG_MERGE_SUBMIT 0x4u
#define MALI_COUNT_FLAG_GL_ASYNC 0x10u
#define MALI_COUNT_FLAG_COPY_BATCH 0x8u
#define MALI_COUNT_FLAG_GL_31      0x100u
#define MALI_COUNT_FLAG_GL_33      0x200u
#define MALI_COUNT_FLAG_GL_40      0x300u
#define MALI_COUNT_FLAG_GL_MASK    0x300u
#define MALI_COUNT_FLAG_VALID      0x80000000u
enum { MALI_COUNT_GPU_WAIT = 8 };
struct mali_count { uint64_t calls, bytes, ticks; };
extern uint32_t mock_count_flags;
static inline uint64_t mali_count_now(void) { return 0; }
static inline void mali_count_add(unsigned k, uint64_t b, uint64_t t) { (void)k; (void)b; (void)t; }
static inline void mali_count_take(struct mali_count *c) { memset(c, 0, MALI_COUNT_KINDS * sizeof(*c)); }
static inline void mali_count_give_back(const struct mali_count *c) { (void)c; }
static inline uint32_t mali_count_flags(void) { return mock_count_flags; }
static inline void mali_count_set_flags(uint32_t f) { mock_count_flags = f; }
