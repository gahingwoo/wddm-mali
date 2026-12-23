// SPDX-License-Identifier: GPL-2.0
/* MW_ESCAPE_CSF for esc.c: csfgpu.c's own MwCsfEscape over the malicsf core
 * and the stub hardware of stub.c. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "stub.h"
#include "shape_csf.h"
#include "esc.h"
#include "maliwddm_abi.h"

struct _MW_CSF {
    struct stub St;
    struct csf_wddm W;
    u32 Fence;
};
#define Dev St.dev
#define OsLock(c) (c)->St.os.lock(&(c)->St)
#define LockFor(c, op) ((void)(op), OsLock(c))
#define OsUnlock(c) (c)->St.os.unlock(&(c)->St)
#define Log(c, n, v) ((void)(c), (void)(v))

#include "esc_csf.inc"

static struct _MW_CSF one;

MW_CSF *EscCsfStart(ULONG How)
{
    memset(&one, 0, sizeof(one));
    stub_init(&one.St, 24u << 20);
    if (csf_wddm_init(&one.W, &one.St.dev, &one.St.os, NULL, 0)) {
        csf_wddm_fini(&one.W);
        stub_drain(&one.St);
        return NULL;
    }
    one.W.isolate = How & 1;
    one.W.client_max = How & 2 ? CSF_WDDM_CLIENTS : 0;
    return &one;
}

void EscCsfStop(MW_CSF *C)
{
    csf_wddm_fini(&C->W);
    if (C->St.allocs && !C->St.mcu_dead && !C->St.mmu_dead) {
        fprintf(stderr, "esc: %u of the core's allocations left\n", C->St.allocs);
        abort();
    }
    stub_drain(&C->St);
}

/* Between the escapes: a buffer of some program, the worker, a reset, a
 * device that goes. */
void EscCsfWork(MW_CSF *C, const uint8_t *P, size_t N)
{
    struct in in = { P, N };
    static int owner;
    u32 f = 0, k;
    u8 what = get8(&in);

    OsLock(C);
    switch (what % 6) {
    case 0:
        (void)csf_wddm_submit_owned(&C->W, ++C->Fence, &owner, NULL, 0);
        break;
    case 1:
        for (k = 0; k < CSF_FILE_GROUPS; k++) {
            struct csf_group *g = C->W.f.groups[k];

            if (g)
                stub_seqno(g, 0, g->queues[0]->submitted, 0);
        }
        (void)csf_wddm_poll(&C->W, &f);
        break;
    case 2:
        (void)csf_wddm_reset(&C->W);
        break;
    case 3:
        (void)csf_wddm_recover(&C->W, &f);
        break;
    case 4:
        C->St.left = get32(&in) & 0xffffff;
        break;
    default:
        if (what >= 0xf0)
            C->St.mcu_dead = 1;
        (void)csf_wddm_poll(&C->W, &f);
        break;
    }
    OsUnlock(C);
}

int EscCsfOwns(MW_CSF *C, ULONG64 V)
{
    u32 k;

    if (V >= (ULONG64)(uintptr_t)C && V < (ULONG64)(uintptr_t)(C + 1))
        return 1;
    for (k = 0; k < C->St.nlive; k++)
        if (V == (ULONG64)(uintptr_t)C->St.live[k])
            return 1;
    return 0;
}

const char *EscCsfError(MW_CSF *C)
{
    if (C->St.locked)
        return "the core's lock is still held";
    return C->St.error;
}

size_t EscCsfRequest(const uint8_t *P, size_t N, uint8_t *Out, size_t Cap, ULONG *Nr)
{
    struct in in = { P, N };
    const struct shape *s = &csf_shapes[get8(&in) % NSHAPES];
    size_t n = shape_len(&in, s), tail = s->size;

    if (n > Cap)
        n = Cap;
    *Nr = s->nr;
    shape_fill(&in, Out, n, 0, s, &tail, 0);
    return n;
}
