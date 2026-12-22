/* SPDX-License-Identifier: GPL-2.0 */
/*
 * What drivers/malicsf needs below it, for the fuzzer and its tests: host
 * memory, a clock that only moves when it is looked at, registers that
 * answer at once, and an MCU that acknowledges every request. Unlike
 * tests/g610-host it needs no firmware file, and it runs no streams: what a
 * stream could write (the queues' sync objects, a tiler heap event) the
 * caller writes itself (stub_seqno, stub_oom).
 */
#pragma once
#include "../../drivers/malicsf/csf.h"
#include "../../drivers/malicsf/csf_wddm.h"

struct stub {
    struct csf_os os;           /* the plat's ctx is this struct */
    struct csf_dev dev;
    u32 *shared;                /* the CSG and CS interfaces */
    u64 now, step;
    u64 left;                   /* bytes of device memory there still are */
    u32 allocs;                 /* live allocations of every kind */
    void **live;                /* the ones with memory, to free at the end */
    u32 nlive, caplive;
    int mmu_dead;               /* the MMU never answers a command again */
    int flush_dead;             /* the cache flush before an UNLOCK never finishes */
    int mcu_dead;               /* the MCU acknowledges nothing */
    int locked;
    void (*in_wait)(struct stub *s);    /* what another thread does while one waits */
    const char *error;          /* a rule was broken */
};

void stub_init(struct stub *s, u64 memory);
/* Frees everything still there: the driver keeps what a GPU that stopped
 * answering may still use. */
void stub_drain(struct stub *s);
/* csf_init of the hand-made device; also what csf_wddm_init calls. */
int stub_up(struct stub *s);
/* A page of [pa, pa + size) still mapped in an address space the GPU uses? */
int stub_mapped(struct stub *s, u64 pa, u64 size);
void stub_seqno(struct csf_group *g, u32 q, u64 v, u32 status);
void stub_oom(struct stub *s, u32 slot, u32 cs, u64 heap, u32 vt_start, u32 vt_end, u32 frag_end);
