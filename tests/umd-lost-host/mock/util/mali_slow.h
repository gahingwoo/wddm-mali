/* SPDX-License-Identifier: GPL-2.0-only */
#pragma once
#include <stdint.h>
static inline uint64_t mali_slow_now(void) { return 0; }
#define MALI_SLOW(t0, op, ...) do { (void)(t0); } while (0)
