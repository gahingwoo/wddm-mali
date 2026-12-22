/* SPDX-License-Identifier: GPL-2.0 */
/* Between esc.c (maliwddm's side) and esc_csf.c (malicsf's): the two cannot
 * share a file, as in the driver (csfgpu.h). */
#pragma once
#include <stdint.h>
#include <stddef.h>
#include "ntddk.h"
#include "../../drivers/maliwddm/csfgpu.h"

MW_CSF *EscCsfStart(ULONG How);
void EscCsfStop(MW_CSF *C);
void EscCsfWork(MW_CSF *C, const uint8_t *P, size_t N);
/* 1: V is an address of the core's memory. */
int EscCsfOwns(MW_CSF *C, ULONG64 V);
const char *EscCsfError(MW_CSF *C);
/* A request behind an MW_ESCAPE_CSF_DATA, from the fuzzer's bytes: its
 * number and its length, at most Cap. */
size_t EscCsfRequest(const uint8_t *P, size_t N, uint8_t *Out, size_t Cap, ULONG *Nr);
