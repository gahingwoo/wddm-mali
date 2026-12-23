// SPDX-License-Identifier: GPL-2.0
/* csfgpu.c whole, over a pretend csf_wddm: a GPU that finishes a node's
 * buffers when the test says so. Work() is one round of the worker. */
#include <stdio.h>
#include <stdlib.h>
#include <ntddk.h>
typedef struct { int Held; } ERESOURCE;
typedef struct { LARGE_INTEGER EndOfFile; } FILE_STANDARD_INFORMATION;
enum { DPFLTR_IHVDRIVER_ID, DPFLTR_ERROR_LEVEL, SYNCHRONIZE, FileStandardInformation, FILE_SHARE_READ,
       FILE_SYNCHRONOUS_IO_NONALERT, MM_DONT_ZERO_ALLOCATION, MM_ALLOCATE_FULLY_REQUIRED, NormalPagePriority,
       MdlMappingNoExecute };
#define STATUS_FILE_TOO_LARGE ((NTSTATUS)0xC0000904)
#define STATUS_END_OF_FILE ((NTSTATUS)0xC0000011)
#define STATUS_DEVICE_HARDWARE_ERROR ((NTSTATUS)0xC0000483)
#define STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER ((NTSTATUS)0xC01E0001)
void Between(void);     /* test.c: another processor gets in here */
#define KeEnterCriticalRegion() ((void)0)
#define KeLeaveCriticalRegion() ((void)0)
#define ExAcquireResourceExclusiveLite(r, w) ((r)->Held++, TRUE)
#define ExIsResourceAcquiredSharedLite(r) ((r)->Held)
#define ExReleaseResourceLite(r) ((r)->Held--, Between())
#include "../../drivers/maliwddm/csfgpu.c"

static struct { u32 fence, node; } q[CSF_WDDM_DEPTH];
static u32 nq;
unsigned GpuMay[2];             /* how many of the node's buffers may finish */

int csf_wddm_submit_node(struct csf_wddm *w, u32 fence, u32 node, u32 prio, const void *owner, const void *ctx,
                         const struct csf_wddm_cmd *cmds, u32 n)
{
    if (nq == CSF_WDDM_DEPTH)
        return -MK_EBUSY;
    q[nq].fence = fence;
    q[nq++].node = node;
    return 0;
}

int csf_wddm_poll(struct csf_wddm *w, u32 *fence)
{
    u32 i, n = 0, blocked = 0;

    w->done_mask = 0;
    for (i = 0; i < nq; i++) {
        u32 k = q[i].node;

        if (!(blocked & (1u << k)) && GpuMay[k]) {
            GpuMay[k]--;
            w->node_completed[k] = q[i].fence;
            w->done_mask |= 1u << k;
            continue;
        }
        blocked |= 1u << k;
        q[n++] = q[i];
    }
    nq = n;
    if (w->done_mask & 1)
        *fence = w->last_completed = w->node_completed[0];
    return w->done_mask & 1;
}

u32 csf_wddm_busy(const struct csf_wddm *w) { return nq; }
u32 csf_wddm_busy_node(const struct csf_wddm *w, u32 node)
{
    u32 n = 0;

    for (u32 i = 0; i < nq; i++)
        n += q[i].node == node;
    return n;
}
int csf_wddm_recover(struct csf_wddm *w, u32 *fence) { return 0; }
int csf_wddm_preempt(struct csf_wddm *w) { return 0; }
int csf_gpu_flush(struct csf_dev *d) { return 0; }

MW_CSF *WkNew(const MW_CSF_HOOKS *Hooks)
{
    static MW_CSF one;

    memset(&one, 0, sizeof(one));
    nq = GpuMay[0] = GpuMay[1] = 0;
    one.Hooks = *Hooks;
    one.LockReady = TRUE;
    one.W.nodes = 2;
    /* Nothing is published: no hive here. */
    one.PublishedAt = one.RecoverPublishedAt = one.OwnerPublishedAt = ~0ull >> 1;
    return &one;
}

void WkRound(MW_CSF *c) { Work(c); }
int WkLeft(MW_CSF *c) { return (int)(nq + c->InCount) + c->Busy; }
