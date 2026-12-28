/*
 * umdfix_calc.h - which Direct3D 11 corrections the UMD gets
 * (docs/dev/D3D11-FL11.md), and which OpenGL version (docs/dev/OPENGL-4.md).
 * No kernel headers: tests/umdfix-host.
 *
 * On the RK3588 UmdD3D11Fixes is 111 where it is not set, and UmdCompute
 * follows it: one value, UmdD3D11Fixes 0, takes both back. 16, feature level
 * 11_0 for every application, is not in it: geometry and tessellation
 * shaders are missing. The other chips have not run the tests: 0.
 *
 * Copyright (c) 2026 Ga Hing Woo <gahing@gahingwoo.com>
 * SPDX-License-Identifier: GPL-2.0-only
 */
#pragma once

#include "../../include/maliwddm_abi.h"

#define MW_UMD_FIX_DEFAULT_RK3588   0x6Fu   /* 1 + 2 + 4 + 8 + 32 + 64 */

/* The default to read each of the two settings with. Fixes: as set, or the
 * default of the first. */
static __inline unsigned long MwUmdFixesDefault(int Rk3588)
{
    return Rk3588 ? MW_UMD_FIX_DEFAULT_RK3588 : 0;
}

static __inline unsigned long MwUmdComputeDefault(int Rk3588, unsigned long Fixes)
{
    return Rk3588 && (Fixes & MW_UMD_FIX_NEED_COMPUTE) != 0 ? 1 : 0;
}

/* What the UMD is told. */
static __inline unsigned long MwUmdFixes(unsigned long Fixes, unsigned long Compute)
{
    Fixes &= MW_UMD_FIX_ALL;
    return Compute == 1 ? Fixes : Fixes & ~(unsigned long)MW_UMD_FIX_NEED_COMPUTE;
}

/* UmdGlVersion, as the UMD is told it. Not set, or a version there is not:
 * no flag, and the UMD has its own default, 3.1. */
static __inline unsigned long MwUmdGlFlags(unsigned long Version)
{
    return Version == 31 ? MW_UMD_FLAG_GL_31 :
           Version == 33 ? MW_UMD_FLAG_GL_33 :
           Version == 40 ? MW_UMD_FLAG_GL_40 : 0;
}
