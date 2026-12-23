/*
 * DriverIncludes.h - what VideoBlit.cpp needs of the frontend's header of
 * this name, without Windows (tests/vp-host/blit.cpp).
 *
 * Copyright (c) 2026 Ga Hing Woo <gahing@gahingwoo.com>
 * SPDX-License-Identifier: GPL-2.0-only
 */
#ifndef DRIVER_INCLUDES_H
#define DRIVER_INCLUDES_H

#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef int32_t LONG;
typedef struct { LONG left, top, right, bottom; } RECT;

#include "pipe/p_context.h"
#include "pipe/p_screen.h"
#include "pipe/p_state.h"

#endif
