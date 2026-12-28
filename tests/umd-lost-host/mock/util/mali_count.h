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
#define MALI_COUNT_FLAG_STREAM_LINEAR 0x40u
#define MALI_COUNT_FLAG_UPLOAD_BATCH 0x80u
#define MALI_COUNT_FLAG_CHEAP_BATCH 0x1000000u
#define MALI_COUNT_FLAG_COPY_BATCH 0x8u
#define MALI_COUNT_FLAG_VALID      0x80000000u
enum { MALI_COUNT_GPU_WAIT = 8 };
enum { MALI_WHY_OTHER = 9, MALI_WHYS = 16 };
extern uint32_t mock_why[MALI_WHYS];
static inline void mali_why_add(unsigned k, uint32_t n) { mock_why[k] += n; }
static inline void mali_why_take(uint32_t *w) { memcpy(w, mock_why, sizeof(mock_why)); memset(mock_why, 0, sizeof(mock_why)); }
struct mali_count { uint64_t calls, bytes, ticks; };
extern uint32_t mock_count_flags;
enum { MALI_MEM_HIT = 0, MALI_MEM_BUSY = 1, MALI_MEM_NONE = 2 };
enum { MALI_DDI_DESTROY_RESOURCE, MALI_DDI_DESTROY_BIG, MALI_DDI_DESTROY_SRV, MALI_DDI_DESTROY_RTV,
       MALI_DDI_FLUSH, MALI_DDI_QUERY_DATA, MALI_DDI_AMORTIZED };
struct mali_mem { uint32_t tex, tex_made; uint64_t tex_bytes; uint32_t fetch[3], ddi[7], flush_flags; };
static inline void mali_mem_get(struct mali_mem *m) { *m = (struct mali_mem){7, 9, 70 << 20, {1, 2, 3}, {11, 12, 13, 14, 15, 16, 17}, 3}; }
static inline uint64_t mali_count_now(void) { return 0; }
static inline void mali_count_add(unsigned k, uint64_t b, uint64_t t) { (void)k; (void)b; (void)t; }
static inline void mali_count_take(struct mali_count *c) { memset(c, 0, MALI_COUNT_KINDS * sizeof(*c)); }
static inline void mali_count_give_back(const struct mali_count *c) { (void)c; }
static inline uint32_t mali_count_flags(void) { return mock_count_flags; }
static inline void mali_count_set_flags(uint32_t f) { mock_count_flags = f; }
