/* SPDX-License-Identifier: GPL-2.0-only */
#pragma once
#include <windows.h>
static inline int64_t os_time_get_nano(void) { return (int64_t)GetTickCount64() * 1000000; }
