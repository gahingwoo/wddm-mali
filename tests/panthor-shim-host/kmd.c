// SPDX-License-Identifier: GPL-2.0
/* See kmd.h. Built with the kernel side's headers (tests/g610-host/mock). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../g610-host/kmd_os.h"
#include "../../drivers/malicsf/csf_wddm.h"
#include "../../include/maliwddm_abi.h"
#include "kmd.h"

#define ALLOCS 512
#define PACKETS 256

static struct kmd_host host;
static struct csf_wddm w;
static u8 *fw;
static struct {
    struct csf_mem mem;
    u64 va;
} allocs[ALLOCS];
static u64 next_va;
static int device;              /* its address is the WDDM device */

/* dxgkrnl's queue: renders waiting for their turn. */
static struct {
    MW_CSF_COMMAND c[MW_MAX_CSF_COMMANDS];
    u32 n, fence;
} packets[PACKETS];
static u32 phead, pcount, next_fence, done_fence, submitted_fence;

uint32_t kmd_depth = 2, kmd_lose;
struct kmd_seen kmd_seen;

int kmd_start(const char *path, int client_groups)
{
    struct sim_cfg c;
    FILE *f = fopen(path, "rb");
    long n;

    if (!f)
        return -1;
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    fw = malloc((size_t)n);
    if (!fw || fread(fw, 1, (size_t)n, f) != (size_t)n)
        return -1;
    fclose(f);
    memset(&c, 0, sizeof(c));
    c.gpu_id = 0xa8670005;
    c.mmu_features = 0x2830;
    c.shader_present = 0x50005;
    c.glb_version = 0x01050000;
    c.group_num = 8;
    c.check_frees = 1;
    c.clock_step_us = 1;
    c.mmu_fault_stalls = 1;
    memset(&host, 0, sizeof(host));
    memset(&w, 0, sizeof(w));
    kmd_host_init(&host, &c);
    log_reset();
    log_quiet = 1;
    if (csf_wddm_init(&w, &host.dev, &host.os, fw, (usize)n))
        return -1;
    w.client_max = client_groups ? CSF_WDDM_CLIENTS : 0;
    /* PROCESS_AS=1: the same calls with G610ProcessAs (memory.c, command.c) */
    if (getenv("PROCESS_AS") && (csf_wddm_set_process_as(&w) || csf_wddm_join(&w, &device, &device)))
        return -1;
    w.flush_mode = CSF_WDDM_FLUSH_NO_SKIP;
    /* SKIP_STATE=1: the setting CsfSkipState (csfgpu.c) */
    w.skip_state = getenv("SKIP_STATE") != NULL;
    memset(allocs, 0, sizeof(allocs));
    memset(&kmd_seen, 0, sizeof(kmd_seen));
    next_va = 0x2000000ull;
    phead = pcount = next_fence = done_fence = submitted_fence = 0;
    return 0;
}

void kmd_stop(void)
{
    for (u32 i = 0; i < ALLOCS; i++)
        if (allocs[i].va)
            kmd_free(i + 1);
    csf_wddm_fini(&w);
    if (host.sim.error) {
        fprintf(stderr, "sim error: %s\n", host.sim.error);
        exit(1);
    }
    if (sim_live_allocs(&host.sim)) {
        fprintf(stderr, "the KMD leaked %u allocations\n", (unsigned)sim_live_allocs(&host.sim));
        exit(1);
    }
    sim_free_all(&host.sim);
    free(fw);
}

uint32_t kmd_alloc(uint64_t size, uint32_t flags, uint64_t *va, void **cpu)
{
    u32 i;

    size = (size + 4095) & ~4095ull;
    for (i = 0; i < ALLOCS && allocs[i].va; i++)
        ;
    if (i == ALLOCS || host.os.mem_alloc(&host, size, 0, &allocs[i].mem))
        return 0;
    if (csf_wddm_open(&w, &device, next_va))
        return 0;
    /* memory.c: MW_ALLOC_GPU_UNCACHED to csf_wddm_map */
    if (csf_wddm_map(&w, next_va, allocs[i].mem.pa, size / 4096,
                     (flags & MW_ALLOC_GPU_UNCACHED) ? CSF_BIND_MAP_UNCACHED : 0))
        return 0;
    if (flags & MW_ALLOC_GPU_UNCACHED)
        kmd_seen.uncached++;
    allocs[i].va = next_va;
    next_va += size;
    *va = allocs[i].va;
    *cpu = allocs[i].mem.kva;
    return i + 1;
}

void kmd_free(uint32_t h)
{
    csf_wddm_close(&w, &device, allocs[h - 1].va);
    csf_wddm_unmap(&w, allocs[h - 1].va);
    csf_wddm_forget(&w, allocs[h - 1].va);
    host.os.mem_free(&host, &allocs[h - 1].mem);
    memset(&allocs[h - 1], 0, sizeof(allocs[0]));
}

/* csfgpu.c MwCsfEscape */
int kmd_escape(void *data, uint32_t size)
{
    MW_ESCAPE_CSF_DATA *d = data;

    if (size < sizeof(*d) || d->Code != MW_ESCAPE_CSF)
        return -1;
    d->GpuId = host.dev.info.gpu_id;
    d->ResetGen = csf_wddm_gen(&w, &device);
    d->State = ((w.state & CSF_WDDM_UP) ? MW_CSF_STATE_UP : 0) |
               ((w.state & CSF_WDDM_HUNG) ? MW_CSF_STATE_HUNG : 0) |
               (w.client_max != 0 ? MW_CSF_STATE_GROUPS : 0) |
               (w.skip_state ? MW_CSF_STATE_SKIP : 0) |
               (csf_wddm_client_lost(&w, &device) ? MW_CSF_STATE_LOST : 0);
    if (d->Op == MW_CSF_OP_INFO) {
        d->Result = 0;
        return 0;
    }
    if (d->Op == MW_CSF_OP_GROUP) {
        MW_CSF_GROUP_DATA *g = (MW_CSF_GROUP_DATA *)(d + 1);
        struct csf_wddm_client cl;

        if (d->Size < sizeof(*g) || d->Size > size - sizeof(*d))
            return -1;
        d->Result = csf_wddm_client_count(&w, &device, d->Nr, &cl);
        if (d->Result == 0) {
            g->Ran = cl.ran;
            g->Dropped = cl.dropped;
            g->Ended = cl.ended;
            g->Rendered = cl.rendered;
        }
        return 0;
    }
    if (d->Op != MW_CSF_OP_DRM || d->Size > size - sizeof(*d))
        return -1;
    d->Result = csf_wddm_drm(&w, &device, d->Nr, (u8 *)(d + 1), d->Size);
    return 0;
}

/* The worker: buffers as dxgkrnl hands them over, then what is done. */
static void work(void)
{
    u32 fence = 0;

    for (;;) {
        while (pcount && csf_wddm_busy(&w) < kmd_depth) {
            struct csf_wddm_cmd c[MW_MAX_CSF_COMMANDS];

            if (kmd_lose) {
                /* A device in an error state: dxgkrnl throws the buffer
                 * away and its events are set all the same. */
                if (csf_wddm_busy(&w))
                    break;
                done_fence = submitted_fence = packets[phead].fence;
                phead = (phead + 1) % PACKETS;
                pcount--;
                kmd_lose--;
                continue;
            }

            for (u32 i = 0; i < packets[phead].n; i++) {
                const MW_CSF_COMMAND *m = &packets[phead].c[i];

                c[i].stream_addr = m->StreamAddr;
                c[i].stream_size = m->StreamSize;
                c[i].queue = m->Queue & MW_CSF_QUEUE_MASK;
                c[i].gen = m->Gen;
                c[i].client = m->Group;
                c[i].after_all = (m->Queue & MW_CSF_QUEUE_AFTER_ALL) != 0;
                c[i].state = i == 0 && (m->Queue & MW_CSF_QUEUE_STATE) != 0;
            }
            if (csf_wddm_submit_full(&w, packets[phead].fence, 0, &device, NULL, c, packets[phead].n)) {
                fprintf(stderr, "csf_wddm_submit_full refused a render\n");
                exit(1);
            }
            submitted_fence = packets[phead].fence;
            phead = (phead + 1) % PACKETS;
            pcount--;
        }
        if (!csf_wddm_poll(&w, &fence))
            break;
        done_fence = fence;
    }
    kmd_seen.drops = w.client_dropped;
    kmd_seen.skipped = w.state_skipped;
    kmd_seen.jobs = w.jobs;
}

/* command.c MwRender's checks */
int kmd_render(const void *cmds, uint32_t size)
{
    const MW_CSF_COMMAND *c = cmds;
    u32 n = size / sizeof(*c), group = 0, queues = 1, at = (phead + pcount) % PACKETS;

    if (n > MW_MAX_CSF_COMMANDS || size % sizeof(*c) || pcount == PACKETS)
        return -1;
    for (u32 i = 0; i < n; i++) {
        if (i == 0 && c[i].Group != 0) {
            group = c[i].Group;
            queues = csf_wddm_client_queues(&w, &device, group);
        }
        if (c[i].Group != group || (c[i].Queue & MW_CSF_QUEUE_MASK) >= queues ||
            (c[i].Queue & ~(group != 0 ? MW_CSF_QUEUE_MASK | MW_CSF_QUEUE_AFTER_ALL :
                            w.skip_state ? MW_CSF_QUEUE_STATE : 0u)) != 0)
            return -1;      /* without CsfSkipState as a KMD from before it: the mark is refused */
        kmd_seen.state += (c[i].Queue & MW_CSF_QUEUE_STATE) != 0;
        if (c[i].Type != MW_CMD_CSF || c[i].StreamAddr == 0 || (c[i].StreamAddr & 63) != 0 ||
            c[i].StreamSize == 0 || (c[i].StreamSize & 7) != 0)
            return -1;
        packets[at].c[i] = c[i];
        kmd_seen.after_all += (c[i].Queue & MW_CSF_QUEUE_AFTER_ALL) != 0;
        kmd_seen.own += group != 0;
    }
    csf_wddm_client_rendered(&w, &device, group, n);
    kmd_seen.renders++;
    kmd_seen.cmds += n;
    if (n > kmd_seen.most)
        kmd_seen.most = n;
    packets[at].n = n;
    packets[at].fence = ++next_fence;
    pcount++;
    return 0;
}

uint32_t kmd_waiting(void)
{
    return pcount;
}

uint64_t kmd_done(void)
{
    return done_fence;
}

void kmd_run(void)
{
    work();
    host.os.wait(&host, 100);
    work();
}

/* DxgkDdiResetEngine: what the KMD had is dropped and counts as done. */
void kmd_reset(void)
{
    (void)csf_wddm_reset(&w);
    done_fence = submitted_fence;
    kmd_seen.group_resets++;
}
