/*
 * vpnew.h - the tests of UmdVideoProcessor 1 (vpnew.cpp).
 *
 * Copyright (c) 2026 Ga Hing Woo <gahing@gahingwoo.com>
 * SPDX-License-Identifier: GPL-2.0-only
 */

#ifndef VPNEW_H
#define VPNEW_H

#include <d3d11.h>

/* bound: how many codes from the exact value a sample may be, beyond its
 * rounding; below 0 each case's own limit for a Mali (vpcases.h). 0 everything as it has to be, 2 not. */
int vpnew_run(ID3D11Device *dev, ID3D11DeviceContext *ctx, double bound);
/* Blits a second, each of them waited for; divide makes the pictures
 * smaller (CI). */
int vpnew_bench(ID3D11Device *dev, ID3D11DeviceContext *ctx, unsigned divide);

#endif
