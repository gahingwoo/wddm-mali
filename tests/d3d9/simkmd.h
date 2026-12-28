// SPDX-License-Identifier: GPL-2.0
//
// simkmd.h: maliwddm as Microsoft's d3d9.dll sees it, in the test's process.
//
// kmd=sim answers the calls d3d9.dll makes to the kernel for a Mali-G52 and
// its driver, so that the user-mode driver runs on the runtime's callbacks as
// it does on a board: its allocations, submissions, locks and presents go
// through Microsoft's runtime and end here. No job runs: a submission is done
// at once and the pixels are whatever was in the buffer.
//
// The adapter and the device are the real ones of the machine (the Basic
// Render Driver); what is made on them for the Mali has handles of its own.
//
#pragma once

#include "maliwddm_abi.h"

namespace sim {

static bool on, trace;
struct Alloc { void *cpu; size_t size; UINT64 va; UINT flags, w, h, pitch; D3DKMT_HANDLE res; };
static std::vector<Alloc> allocs;
static UINT64 next_va = 0x2000000;
static UINT renders, presents, flips, primaries, bad, resources, modes;
static LONG live;
// A lost device: what was made before is answered with STATUS_DEVICE_REMOVED
// and D3DKMTGetDeviceState says lose_as. A new kernel device works.
static int lose_as;
static bool lost;
static UINT contexts, dead_contexts;
static D3DKMT_HANDLE sim_device, dead_device;
static const NTSTATUS REMOVED = (NTSTATUS)0xC00002B6;
static bool dead_context(D3DKMT_HANDLE c) { return (c - 0x47000001) / 4 < dead_contexts; }
static bool ours_context(D3DKMT_HANDLE c) { return (c - 0x47000001) / 4 < contexts; }
static bool dead(D3DKMT_HANDLE device) { return lost && device && device == dead_device; }
static SRWLOCK lock = SRWLOCK_INIT;
enum : D3DKMT_HANDLE { ALLOC = 0x45000000, RES = 0x46000000, CONTEXT = 0x47000001 };        // contexts: CONTEXT + 4 n

static Alloc *find(D3DKMT_HANDLE h)
{
    UINT i = (h - ALLOC) / 4;
    return (h & 0xff000003) == ALLOC && i < allocs.size() && allocs[i].cpu ? &allocs[i] : nullptr;
}

static void wrong(const char *what, UINT v)
{
    bad++;
    printf("INFO sim: WRONG %s (0x%x)\n", what, v);
}

#define SIM_REAL(name) static decltype(&name) real_##name

SIM_REAL(D3DKMTQueryAdapterInfo);
static NTSTATUS APIENTRY QueryAdapterInfo(const D3DKMT_QUERYADAPTERINFO *q)
{
    if (q->Type == KMTQAITYPE_UMDRIVERPRIVATE && q->PrivateDriverDataSize >= sizeof(MW_UMD_ADAPTER_INFO)) {
        MW_UMD_ADAPTER_INFO *u = (MW_UMD_ADAPTER_INFO *)q->pPrivateDriverData;
        memset(u, 0, sizeof *u);
        u->Magic = MW_UMD_INFO_MAGIC;
        u->Size = sizeof *u;
        u->Ddi = 101;
        u->D3D9 = 1;
        return 0;
    }
    return real_D3DKMTQueryAdapterInfo(q);
}

static NTSTATUS escape(void *data, UINT size)
{
    switch (size >= 4 ? *(UINT *)data : 0) {
    case MW_ESCAPE_GPU_INFO: {
        // The RK3576's G52, as win32-compat/malikm_drm.c has it for CI.
        static const UINT64 v[][2] = {{0, 0x7402}, {1, 0x1000}, {2, 7}, {3, 1}, {4, 1}, {6, 0xff}, {7, 7}, {8, 0x07120206},
                                      {9, 2}, {10, 0x209}, {11, 1}, {12, 0x2823}, {38, 1}};
        MW_ESCAPE_GPU_INFO_DATA *g = (MW_ESCAPE_GPU_INFO_DATA *)data;
        if (size < sizeof *g)
            return (NTSTATUS)0xC000000D;
        g->Count = MW_GPU_PARAMS;
        for (auto &p : v)
            g->Value[p[0]] = p[1];
        g->Valid = (1ull << 41) - 1;            // no clock to read
        return 0;
    }
    case MW_ESCAPE_ALLOC_INFO: {
        MW_ESCAPE_ALLOC_INFO_DATA *a = (MW_ESCAPE_ALLOC_INFO_DATA *)data;
        Alloc *x = find(a->hAllocation);
        if (!x) {
            wrong("allocation asked about", a->hAllocation);
            return (NTSTATUS)0xC000000D;
        }
        a->GpuVa = x->va;
        a->Size = x->size;
        return 0;
    }
    case MW_ESCAPE_WDDM: {
        MW_ESCAPE_WDDM_DATA *w = (MW_ESCAPE_WDDM_DATA *)data;
        w->WddmVersion = 0x1300;
        w->Needs = 0;
        return 0;
    }
    case MW_ESCAPE_UMD:
        ((MW_ESCAPE_UMD_DATA *)data)->Flags = MW_UMD_FLAG_VALID;
        return 0;
    case MW_ESCAPE_STATS:
        memset((char *)data + 4, 0, size - 4);
        ((MW_ESCAPE_STATS_DATA *)data)->GpuUp = 1;
        ((MW_ESCAPE_STATS_DATA *)data)->LastSubmittedFence = renders;
        ((MW_ESCAPE_STATS_DATA *)data)->LastCompletedFence = renders;
        return 0;
    default:
        return (NTSTATUS)0xC00000BB;            // STATUS_NOT_SUPPORTED
    }
}

SIM_REAL(D3DKMTEscape);
static NTSTATUS APIENTRY Escape(const D3DKMT_ESCAPE *e)
{
    if (e->Type != D3DKMT_ESCAPE_DRIVERPRIVATE)
        return real_D3DKMTEscape(e);
    if (dead(e->hDevice))
        return REMOVED;
    AcquireSRWLockExclusive(&lock);
    NTSTATUS st = escape(e->pPrivateDriverData, e->PrivateDriverDataSize);
    ReleaseSRWLockExclusive(&lock);
    return st;
}

static BYTE dma[4096];
static D3DDDI_ALLOCATIONLIST dma_allocs[2048];
static D3DDDI_PATCHLOCATIONLIST dma_patches[16];

SIM_REAL(D3DKMTCreateContext);
static NTSTATUS APIENTRY CreateContext(D3DKMT_CREATECONTEXT *c)
{
    if (dead(c->hDevice))
        return REMOVED;
    sim_device = c->hDevice;
    c->hContext = CONTEXT + 4 * contexts++;
    c->pCommandBuffer = dma;
    c->CommandBufferSize = sizeof dma;
    c->pAllocationList = dma_allocs;
    c->AllocationListSize = ARRAYSIZE(dma_allocs);
    c->pPatchLocationList = dma_patches;
    c->PatchLocationListSize = ARRAYSIZE(dma_patches);
    return 0;
}

SIM_REAL(D3DKMTDestroyContext);
static NTSTATUS APIENTRY DestroyContext(const D3DKMT_DESTROYCONTEXT *c)
{
    return ours_context(c->hContext) ? 0 : real_D3DKMTDestroyContext(c);
}

static NTSTATUS create(D3DKMT_CREATEALLOCATION *a, bool two)
{
    NTSTATUS st = 0;
    if (dead(a->hDevice))
        return REMOVED;
    AcquireSRWLockExclusive(&lock);
    if (a->Flags.CreateResource)
        a->hResource = RES + ++resources * 4;
    for (UINT i = 0; i < a->NumAllocations; i++) {
        const MW_ALLOCATION_INFO *pi = (const MW_ALLOCATION_INFO *)(two ? a->pAllocationInfo2[i].pPrivateDriverData
                                                                        : a->pAllocationInfo[i].pPrivateDriverData);
        UINT n = two ? a->pAllocationInfo2[i].PrivateDriverDataSize : a->pAllocationInfo[i].PrivateDriverDataSize;
        UINT primary = two ? a->pAllocationInfo2[i].Flags.Primary : a->pAllocationInfo[i].Flags.Primary;
        if (!pi || n < sizeof *pi || pi->Version != MW_ABI_VERSION || !pi->Size) {
            wrong("allocation without maliwddm's description, bytes", n);
            st = (NTSTATUS)0xC000000D;
            break;
        }
        Alloc x = {};
        x.size = (size_t)((pi->Size + 4095) & ~4095ull);
        x.cpu = VirtualAlloc(nullptr, x.size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        // Shader code stays within one 16 MB window, as maliwddm places it.
        if (!(pi->Flags & MW_ALLOC_NOEXEC) && next_va >> 24 != (next_va + x.size - 1) >> 24)
            next_va = (next_va + 0xffffff) & ~0xffffffull;
        x.va = next_va;
        next_va += (x.size + 0xffff) & ~0xffffull;
        x.flags = pi->Flags, x.w = pi->Width, x.h = pi->Height, x.pitch = pi->Pitch;
        x.res = a->hResource;
        if (!!primary != !!(pi->Flags & MW_ALLOC_PRIMARY))
            wrong("primary flag of one and not the other", pi->Flags);
        primaries += primary;
        if (trace || primary || pi->Width)
            printf("INFO sim: allocation 0x%x, %ux%u pitch %u flags 0x%x resource 0x%x\n",
                   (UINT)(ALLOC + allocs.size() * 4), pi->Width, pi->Height, pi->Pitch, pi->Flags, a->hResource);
        (two ? a->pAllocationInfo2[i].hAllocation : a->pAllocationInfo[i].hAllocation) = (D3DKMT_HANDLE)(ALLOC + allocs.size() * 4);
        allocs.push_back(x);
        live++;
    }
    ReleaseSRWLockExclusive(&lock);
    return st;
}

SIM_REAL(D3DKMTCreateAllocation);
static NTSTATUS APIENTRY CreateAllocation(D3DKMT_CREATEALLOCATION *a) { return create(a, false); }
SIM_REAL(D3DKMTCreateAllocation2);
static NTSTATUS APIENTRY CreateAllocation2(D3DKMT_CREATEALLOCATION *a) { return create(a, true); }

static bool destroy(D3DKMT_HANDLE res, const D3DKMT_HANDLE *list, UINT n)
{
    const bool ours = res ? (res & 0xff000000) == RES : n && (list[0] & 0xff000000) == ALLOC;
    if (!ours)
        return false;
    AcquireSRWLockExclusive(&lock);
    UINT done = 0;
    for (size_t i = 0; i < allocs.size(); i++) {
        bool it = res && allocs[i].res == res;
        for (UINT k = 0; !res && k < n; k++)
            it = it || list[k] == ALLOC + i * 4;
        if (it && allocs[i].cpu) {
            VirtualFree(allocs[i].cpu, 0, MEM_RELEASE);
            allocs[i].cpu = nullptr;
            done++;
            live--;
        }
    }
    ReleaseSRWLockExclusive(&lock);
    if (!done || (!res && done != n))
        wrong("destroyed something that is not there", res ? res : list[0]);
    return true;
}

SIM_REAL(D3DKMTDestroyAllocation);
static NTSTATUS APIENTRY DestroyAllocation(const D3DKMT_DESTROYALLOCATION *a)
{
    return destroy(a->hResource, a->phAllocationList, a->AllocationCount) ? 0 : real_D3DKMTDestroyAllocation(a);
}
SIM_REAL(D3DKMTDestroyAllocation2);
static NTSTATUS APIENTRY DestroyAllocation2(const D3DKMT_DESTROYALLOCATION2 *a)
{
    return destroy(a->hResource, a->phAllocationList, a->AllocationCount) ? 0 : real_D3DKMTDestroyAllocation2(a);
}

SIM_REAL(D3DKMTLock);
static NTSTATUS APIENTRY Lock(D3DKMT_LOCK *l)
{
    if (dead(l->hDevice))
        return REMOVED;
    Alloc *a = find(l->hAllocation);
    if (!a)
        return real_D3DKMTLock(l);
    l->pData = a->cpu;
    return 0;
}
SIM_REAL(D3DKMTUnlock);
static NTSTATUS APIENTRY Unlock(const D3DKMT_UNLOCK *u)
{
    return u->NumAllocations && find(u->phAllocations[0]) ? 0 : real_D3DKMTUnlock(u);
}

SIM_REAL(D3DKMTRender);
static NTSTATUS APIENTRY Render(D3DKMT_RENDER *r)
{
    if (dead_context(r->hContext))
        return REMOVED;
    if (lose_as && !lost && renders == 300) {
        printf("INFO sim: the GPU is reset, device state %d\n", lose_as);
        lost = true;
        dead_contexts = contexts;
        dead_device = sim_device;
        return REMOVED;
    }
    renders++;
    if (!ours_context(r->hContext))
        wrong("submission on context", r->hContext);
    if (r->CommandLength < sizeof(MW_COMMAND) || ((MW_COMMAND *)dma)->Type != MW_CMD_JOB)
        wrong("command of bytes", r->CommandLength);
    for (UINT i = 0; i < r->AllocationCount; i++)
        if (!find(dma_allocs[i].hAllocation))
            wrong("submission names allocation", dma_allocs[i].hAllocation);
    r->pNewCommandBuffer = dma;
    r->NewCommandBufferSize = sizeof dma;
    r->pNewAllocationList = dma_allocs;
    r->NewAllocationListSize = ARRAYSIZE(dma_allocs);
    r->pNewPatchLocationList = dma_patches;
    r->NewPatchLocationListSize = ARRAYSIZE(dma_patches);
    return 0;
}

SIM_REAL(D3DKMTSignalSynchronizationObject2);
static NTSTATUS APIENTRY SignalSynchronizationObject2(const D3DKMT_SIGNALSYNCHRONIZATIONOBJECT2 *s)
{
    if (dead_context(s->hContext))
        return REMOVED;
    if (!ours_context(s->hContext))
        return real_D3DKMTSignalSynchronizationObject2(s);
    if (s->Flags.EnqueueCpuEvent)
        SetEvent(s->CpuEventHandle);
    return 0;
}

SIM_REAL(D3DKMTPresent);
static NTSTATUS APIENTRY Present(D3DKMT_PRESENT *p)
{
    if (dead_context(p->hContext))
        return REMOVED;
    Alloc *a = find(p->hSource);
    presents++;
    flips += p->Flags.Flip;
    if (!ours_context(p->hContext))
        wrong("present on context", p->hContext);
    if (!a)
        wrong("present of allocation", p->hSource);
    else if (!a->w || !a->h || a->pitch < a->w * 4 || a->size < (size_t)a->pitch * a->h)
        wrong("present of an allocation without a size", p->hSource);
    else if (!p->Flags.Flip && ((UINT)p->SrcRect.right > a->w || (UINT)p->SrcRect.bottom > a->h))
        wrong("present past its allocation's size, right edge", p->SrcRect.right);
    if (p->Flags.Flip && a && !(a->flags & MW_ALLOC_PRIMARY))
        wrong("flip to an allocation that is no primary", p->hSource);
    if (presents <= 6 || trace)
        printf("INFO sim: present 0x%x -> 0x%x flags 0x%x window %p, %ld,%ld-%ld,%ld to %ld,%ld-%ld,%ld\n", p->hSource,
               p->hDestination, p->Flags.Value, (void *)p->hWindow, p->SrcRect.left, p->SrcRect.top, p->SrcRect.right,
               p->SrcRect.bottom, p->DstRect.left, p->DstRect.top, p->DstRect.right, p->DstRect.bottom);
    return 0;
}

SIM_REAL(D3DKMTSetDisplayMode);
static NTSTATUS APIENTRY SetDisplayMode(D3DKMT_SETDISPLAYMODE *m)
{
    Alloc *a = find(m->hPrimaryAllocation);
    if (!a)
        return real_D3DKMTSetDisplayMode(m);
    modes++;
    if (!(a->flags & MW_ALLOC_PRIMARY))
        wrong("display mode with an allocation that is no primary", m->hPrimaryAllocation);
    return 0;
}

SIM_REAL(D3DKMTGetDeviceState);
static NTSTATUS APIENTRY GetDeviceState(D3DKMT_GETDEVICESTATE *g)
{
    if (!dead(g->hDevice) || g->StateType != D3DKMT_DEVICESTATE_EXECUTION)
        return real_D3DKMTGetDeviceState(g);
    g->ExecutionState = (D3DKMT_DEVICEEXECUTION_STATE)lose_as;
    return 0;
}

struct Hook { const char *name; void *ours; void **real; };
#define SIM_HOOK(n) {"D3DKMT" #n, (void *)n, (void **)&real_D3DKMT##n}
static const Hook hooks[] = {
    SIM_HOOK(QueryAdapterInfo), SIM_HOOK(Escape), SIM_HOOK(CreateContext), SIM_HOOK(DestroyContext),
    SIM_HOOK(CreateAllocation), SIM_HOOK(CreateAllocation2), SIM_HOOK(DestroyAllocation), SIM_HOOK(DestroyAllocation2),
    SIM_HOOK(Lock), SIM_HOOK(Unlock), SIM_HOOK(Render), SIM_HOOK(SignalSynchronizationObject2), SIM_HOOK(Present),
    SIM_HOOK(SetDisplayMode), SIM_HOOK(GetDeviceState),
};

} // namespace sim
