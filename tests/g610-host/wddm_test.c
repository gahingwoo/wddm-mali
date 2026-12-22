// SPDX-License-Identifier: GPL-2.0
/*
 * csf-wddm-host: maliwddm's CSF backend (drivers/malicsf/csf_wddm.c, M4,
 * docs/G610-M4.md) on Linux, against the real arch10.8 mali_csffw.bin and
 * the simulated G610. What the WDDM side would do, without dxgkrnl: map
 * allocations at fixed VAs, submit DMA buffers with fences, poll for the
 * fences in order, reset after a hung job (group, then the MCU), heaps by
 * owner, DEV_QUERY through the escape's marshalling.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "kmd_os.h"
#include "../../drivers/malicsf/csf_wddm.h"

static int failures, checks;

#define CHECK(c) do { checks++; if (!(c)) { failures++; \
    fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define CHECK_EQ(a, b) do { unsigned long long _a = (unsigned long long)(a), _b = (unsigned long long)(b); \
    checks++; if (_a != _b) { failures++; \
    fprintf(stderr, "FAIL %s:%d: %s == 0x%llx, want 0x%llx\n", __FILE__, __LINE__, #a, _a, _b); } } while (0)

static u8 *fw;
static usize fw_size;

static struct sim_cfg good_cfg(void)
{
    struct sim_cfg c;

    memset(&c, 0, sizeof(c));
    c.gpu_id = 0xa8670005;
    c.mmu_features = 0x2830;
    c.shader_present = 0x50005;
    c.glb_version = 0x01050000;
    c.group_num = 8;
    c.check_frees = 1;
    c.clock_step_us = 1;                /* the clock moves between reads, as on the board */
    c.mmu_fault_stalls = 1;           /* the faulting access waits for the AS, as on the board */
    return c;
}

struct wctx {
    struct kmd_host h;
    struct csf_wddm w;
};

/* An "allocation": pages from the OS layer, mapped at a VA maliwddm chose. */
struct alloc {
    struct csf_mem mem;
    u64 va;
};

#define VA_STREAM       0x2000000ull        /* MK_VA_START: where maliwddm's allocator begins */
#define VA_DATA         0x2100000ull

static int alloc_map(struct wctx *t, struct alloc *a, u64 va, u64 size)
{
    memset(a, 0, sizeof(*a));
    if (t->h.os.mem_alloc(&t->h, size, 0, &a->mem))
        return -1;
    a->va = va;
    return csf_wddm_map(&t->w, va, a->mem.pa, size / 4096, 0);
}

static void alloc_free(struct wctx *t, struct alloc *a)
{
    csf_wddm_unmap(&t->w, a->va);
    t->h.os.mem_free(&t->h, &a->mem);
}

static u64 op(u32 o) { return (u64)o << 56; }

/* Store v at data: MOVE48, MOVE32, STORE_MULTIPLE, WAIT. */
static u32 stream_store(struct alloc *cs, u64 data, u32 v)
{
    u64 *s = cs->mem.kva;
    u32 n = 0;

    s[n++] = g610_cs_move48(80, data);
    s[n++] = g610_cs_move32(10, v);
    s[n++] = g610_cs_store_multiple(10, 80, 1, 0);
    s[n++] = g610_cs_wait(1);
    return n * 8;
}

/* Poll the way the WDDM worker does, letting the sim's clock run. */
static u32 poll_for(struct wctx *t, u32 rounds, u32 us)
{
    u32 fence = 0, got = 0;

    for (u32 i = 0; i < rounds; i++) {
        if (csf_wddm_poll(&t->w, &fence))
            got = fence;
        t->h.os.wait(&t->h, us);
    }
    return got;
}

static int start(struct wctx *t, struct sim_cfg c)
{
    memset(t, 0, sizeof(*t));
    kmd_host_init(&t->h, &c);
    log_reset();
    log_quiet = 1;
    return csf_wddm_init(&t->w, &t->h.dev, &t->h.os, fw, fw_size);
}

static void stop(struct wctx *t)
{
    csf_wddm_fini(&t->w);
    CHECK(t->h.sim.error == NULL);
    if (t->h.sim.error)
        fprintf(stderr, "  sim error: %s\n", t->h.sim.error);
    CHECK_EQ(sim_live_allocs(&t->h.sim), 0);
    sim_free_all(&t->h.sim);
}

static void test_bringup_and_jobs(void)
{
    struct wctx t;
    struct alloc cs, data;
    struct csf_wddm_cmd c = {0};
    struct csf_vm *vm;
    u32 fence = 0;

    puts("== csf_wddm: MCU up, one VM, one group with one queue, allocations at fixed VAs");
    CHECK_EQ(start(&t, good_cfg()), 0);
    CHECK_EQ(t.w.state, CSF_WDDM_UP);
    vm = csf_wddm_vm(&t.w);
    CHECK(vm != NULL);
    CHECK(vm->user_start <= 0x2000000ull && vm->user_end >= 0x100000000ull);
    CHECK_EQ(t.w.group, 1);
    CHECK_EQ(t.h.dev.slots[0].g == t.w.f.groups[0], 1);
    CHECK_EQ(t.h.sim.csg[0].starts, 1);
    CHECK_EQ(t.h.sim.csg[0].cs[0].ring_size, CSF_WDDM_RING);
    CHECK_EQ(t.h.sim.csg[0].ep_req & 0xffff, 0x0404);       /* every core of 0x50005 */
    CHECK_EQ(alloc_map(&t, &cs, VA_STREAM, 0x10000), 0);
    CHECK_EQ(alloc_map(&t, &data, VA_DATA, 0x1000), 0);
    CHECK_EQ(t.w.nmaps, 2);
    /* Outside the user range, and overlapping: refused. */
    CHECK_EQ(csf_wddm_map(&t.w, vm->user_end, cs.mem.pa, 1, 0), -MK_EINVAL);
    CHECK_EQ(csf_wddm_map(&t.w, VA_STREAM + 0x1000, cs.mem.pa, 1, 0), -MK_EINVAL);
    CHECK_EQ(csf_wddm_map(&t.w, VA_STREAM + 1, cs.mem.pa, 1, 0), -MK_EINVAL);

    puts("== csf_wddm: a DMA buffer's job runs from the KMD ring; fences complete in order");
    c.stream_addr = VA_STREAM;
    c.stream_size = stream_store(&cs, VA_DATA, 0x1234);
    c.queue = 0;
    CHECK_EQ(csf_wddm_submit(&t.w, 1, &c, 1), 0);
    CHECK_EQ(csf_wddm_submit(&t.w, 2, NULL, 0), 0);    /* a present: after fence 1 */
    CHECK_EQ(csf_wddm_busy(&t.w), 2);
    CHECK_EQ(csf_wddm_poll(&t.w, &fence), 1);
    CHECK_EQ(fence, 2);
    CHECK_EQ(csf_wddm_busy(&t.w), 0);
    CHECK_EQ(((u32 *)data.mem.kva)[0], 0x1234);
    CHECK_EQ(t.h.sim.csg[0].cs[0].calls, 1);
    CHECK_EQ(t.h.dev.jobs_done, 1);
    /* Two jobs in one DMA buffer: done when the second is. */
    {
        struct csf_wddm_cmd two[2] = {c, c};

        two[1].stream_size = stream_store(&cs, VA_DATA, 0x5678);
        two[0].stream_size = two[1].stream_size;
        CHECK_EQ(csf_wddm_submit(&t.w, 3, two, 2), 0);
        CHECK_EQ(poll_for(&t, 4, 100), 3);
        CHECK_EQ(((u32 *)data.mem.kva)[0], 0x5678);
        CHECK_EQ(t.w.jobs, 3);
    }
    /* Bad commands are refused whole. */
    c.stream_addr = VA_STREAM + 8;
    CHECK_EQ(csf_wddm_submit(&t.w, 4, &c, 1), -MK_EINVAL);
    c.stream_addr = VA_STREAM;
    c.queue = 1;
    CHECK_EQ(csf_wddm_submit(&t.w, 4, &c, 1), -MK_EINVAL);
    c.queue = 0;
    /* Mapped again at the same VA (VidMm paged it out and in): replaced. */
    CHECK_EQ(csf_wddm_map(&t.w, VA_DATA, data.mem.pa, 1, 0), 0);
    CHECK_EQ(t.w.nmaps, 2);
    /* The depth: CSF_WDDM_DEPTH in flight, then EBUSY. */
    for (u32 i = 0; i < CSF_WDDM_DEPTH; i++)
        CHECK_EQ(csf_wddm_submit(&t.w, 100 + i, NULL, 0), 0);
    CHECK_EQ(csf_wddm_submit(&t.w, 200, NULL, 0), -MK_EBUSY);
    CHECK_EQ(poll_for(&t, 1, 0), 100 + CSF_WDDM_DEPTH - 1);
    alloc_free(&t, &cs);
    alloc_free(&t, &data);
    CHECK_EQ(t.w.nmaps, 0);
    stop(&t);
}

static void test_tdr(void)
{
    struct wctx t;
    struct alloc cs, hang, data;
    struct csf_wddm_cmd c = {0}, h = {0};
    struct sim_cfg cfg;
    u32 fence = 0;

    puts("== csf_wddm: a hung job holds its fence and the ones after it; a TDR makes a new group");
    cfg = good_cfg();
    cfg.stall_runs = 1;
    CHECK_EQ(start(&t, cfg), 0);
    CHECK_EQ(alloc_map(&t, &cs, VA_STREAM, 0x10000), 0);
    CHECK_EQ(alloc_map(&t, &hang, VA_STREAM + 0x10000, 0x1000), 0);
    CHECK_EQ(alloc_map(&t, &data, VA_DATA, 0x1000), 0);
    ((u64 *)hang.mem.kva)[0] = op(4);       /* RUN_COMPUTE, which never ends here */
    h.stream_addr = hang.va;
    h.stream_size = 8;
    h.queue = 0;
    c.stream_addr = VA_STREAM;
    c.stream_size = stream_store(&cs, VA_DATA, 7);
    c.queue = 0;
    CHECK_EQ(csf_wddm_submit(&t.w, 10, &c, 1), 0);
    CHECK_EQ(csf_wddm_submit(&t.w, 11, &h, 1), 0);
    CHECK_EQ(csf_wddm_submit(&t.w, 12, NULL, 0), 0);
    CHECK_EQ(poll_for(&t, 20, 1000), 10);
    CHECK_EQ(csf_wddm_busy(&t.w), 2);
    CHECK_EQ(t.w.state, CSF_WDDM_UP);
    /* Past the core's 5 s job timeout: the group ends; still nothing completes. */
    CHECK_EQ(poll_for(&t, 70, 100000), 0);
    CHECK_EQ(t.w.state, CSF_WDDM_UP | CSF_WDDM_HUNG);
    CHECK_EQ(t.h.dev.jobs_timed_out, 1);
    CHECK_EQ(csf_wddm_busy(&t.w), 2);
    /* Submissions after the group ended never complete either. */
    CHECK_EQ(csf_wddm_submit(&t.w, 13, &c, 1), 0);
    CHECK_EQ(poll_for(&t, 2, 1000), 0);
    CHECK_EQ(t.w.refused, 1);

    CHECK_EQ(csf_wddm_reset(&t.w), 0);
    CHECK_EQ(t.w.state, CSF_WDDM_UP);
    CHECK_EQ(t.w.reset_gen, 1);
    CHECK_EQ(t.w.resets_group, 1);
    CHECK_EQ(t.w.resets_full, 0);
    CHECK_EQ(csf_wddm_busy(&t.w), 0);
    CHECK_EQ(t.h.sim.csg[0].terminates, 1);
    CHECK(t.w.group != 0);
    /* The mappings stayed: the next job runs. */
    ((u32 *)data.mem.kva)[0] = 0;
    c.stream_size = stream_store(&cs, VA_DATA, 8);
    CHECK_EQ(csf_wddm_submit(&t.w, 14, &c, 1), 0);
    CHECK_EQ(poll_for(&t, 4, 100), 14);
    CHECK_EQ(((u32 *)data.mem.kva)[0], 8);

    puts("== csf_wddm: a TDR before the core's timeout (dxgkrnl's 2 s) ends the running job");
    CHECK_EQ(csf_wddm_submit(&t.w, 15, &h, 1), 0);
    CHECK_EQ(poll_for(&t, 20, 100000), 0);
    CHECK_EQ(t.w.state, CSF_WDDM_UP);
    CHECK_EQ(csf_wddm_reset(&t.w), 0);
    CHECK_EQ(t.w.resets_group, 2);
    c.stream_size = stream_store(&cs, VA_DATA, 9);
    CHECK_EQ(csf_wddm_submit(&t.w, 16, &c, 1), 0);
    CHECK_EQ(poll_for(&t, 4, 100), 16);
    CHECK_EQ(((u32 *)data.mem.kva)[0], 9);

    puts("== csf_wddm: the TDR test job (MW_CSF_OP_HANG) holds every fence after it until the reset");
    CHECK_EQ(csf_wddm_hang(&t.w), 0);
    CHECK_EQ(csf_wddm_hang(&t.w), -MK_EBUSY);
    c.stream_size = stream_store(&cs, VA_DATA, 11);
    CHECK_EQ(csf_wddm_submit(&t.w, 30, &c, 1), 0);
    CHECK_EQ(csf_wddm_submit(&t.w, 31, NULL, 0), 0);
    CHECK_EQ(poll_for(&t, 20, 1000), 0);
    {
        int slot = t.w.f.groups[t.w.group - 1]->slot;

        CHECK(slot >= 0);
        if (slot >= 0)
            CHECK_EQ(t.h.sim.csg[slot].cs[0].blocked, SIM_BLOCK_SYNC);     /* on the SYNC_WAIT64 */
    }
    CHECK_EQ(csf_wddm_reset(&t.w), 0);
    CHECK_EQ(t.w.hang.size, 0);
    CHECK_EQ(t.w.hangs, 1);
    c.stream_size = stream_store(&cs, VA_DATA, 12);
    CHECK_EQ(csf_wddm_submit(&t.w, 32, &c, 1), 0);
    CHECK_EQ(poll_for(&t, 4, 100), 32);
    CHECK_EQ(((u32 *)data.mem.kva)[0], 12);

    puts("== csf_wddm: TERMINATE never acknowledged: the MCU is rebooted, the VM rebuilt");
    CHECK_EQ(csf_wddm_submit(&t.w, 17, &h, 1), 0);
    CHECK_EQ(poll_for(&t, 2, 1000), 0);
    t.h.sim.cfg.csg_no_terminate_ack = 1;
    CHECK_EQ(csf_wddm_reset(&t.w), 0);
    t.h.sim.cfg.csg_no_terminate_ack = 0;
    CHECK_EQ(t.w.resets_full, 1);
    CHECK_EQ(t.w.state, CSF_WDDM_UP);
    CHECK_EQ(t.w.reset_gen, 4);
    CHECK_EQ(t.w.nmaps, 3);
    c.stream_size = stream_store(&cs, VA_DATA, 10);
    CHECK_EQ(csf_wddm_submit(&t.w, 18, &c, 1), 0);
    fence = poll_for(&t, 4, 100);
    CHECK_EQ(fence, 18);
    CHECK_EQ(((u32 *)data.mem.kva)[0], 10);
    alloc_free(&t, &cs);
    alloc_free(&t, &hang);
    alloc_free(&t, &data);
    stop(&t);
}

/*
 * DMA buffers back to back, the way copytest submits on the board: several
 * in the ring before the worker polls. The WDDM path completes and times out
 * jobs through the core's csf_service(), so the stale clock fixed in
 * c2f8d77 (the job that became the head in a pass killed by that pass) and
 * the doorbell retry of fd5e93b apply to it as to malicsf's ioctls.
 */
static void test_back_to_back(void)
{
    struct wctx t;
    struct alloc cs, hang, data;
    struct csf_wddm_cmd c[4] = {{0}}, h = {0};
    struct sim_cfg cfg;
    u32 fence = 10;
    u64 v = 0;

    puts("== csf_wddm: DMA buffers back to back (copytest), 6 rounds of 4, polled once per round");
    CHECK_EQ(start(&t, good_cfg()), 0);
    CHECK_EQ(alloc_map(&t, &cs, VA_STREAM, 0x10000), 0);
    CHECK_EQ(alloc_map(&t, &data, VA_DATA, 0x1000), 0);
    for (u32 r = 0; r < 6; r++) {
        for (u32 i = 0; i < 4; i++) {
            struct alloc part = cs;

            part.mem.kva = (u8 *)cs.mem.kva + i * 0x100;
            c[i].stream_addr = cs.va + i * 0x100;
            c[i].stream_size = stream_store(&part, data.va + i * 4, (r << 8) | i);
            c[i].queue = 0;
        }
        CHECK_EQ(csf_wddm_submit(&t.w, fence + 1, &c[0], 1), 0);
        CHECK_EQ(csf_wddm_submit(&t.w, fence + 2, &c[1], 2), 0);    /* two jobs, one fence */
        CHECK_EQ(csf_wddm_submit(&t.w, fence + 3, NULL, 0), 0);     /* a present */
        CHECK_EQ(csf_wddm_submit(&t.w, fence + 4, &c[3], 1), 0);
        fence += 4;
        CHECK_EQ(poll_for(&t, 4, 100), fence);
        CHECK_EQ(csf_wddm_busy(&t.w), 0);
        for (u32 i = 0; i < 4; i++)
            CHECK_EQ(((u32 *)data.mem.kva)[i], (r << 8) | i);
    }
    CHECK_EQ(t.w.jobs, 6 * 4);
    CHECK_EQ(t.h.dev.jobs_done, 6 * 4);
    CHECK_EQ(t.h.dev.jobs_timed_out, 0);
    CHECK_EQ(t.w.state, CSF_WDDM_UP);
    CHECK_EQ(t.w.refused, 0);
    alloc_free(&t, &cs);
    alloc_free(&t, &data);
    stop(&t);

    /* c2f8d77 through the worker: A completes and B, behind it in the ring
     * and still running, becomes the head in the same csf_service() pass.
     * B must not be timed out by that pass's clock reading. */
    puts("== csf_wddm: the DMA buffer whose job becomes the head in a poll is not timed out by it");
    cfg = good_cfg();
    cfg.stall_runs = 1;
    CHECK_EQ(start(&t, cfg), 0);
    CHECK_EQ(alloc_map(&t, &cs, VA_STREAM, 0x10000), 0);
    CHECK_EQ(alloc_map(&t, &hang, VA_STREAM + 0x10000, 0x1000), 0);
    CHECK_EQ(alloc_map(&t, &data, VA_DATA, 0x1000), 0);
    ((u64 *)hang.mem.kva)[0] = op(4);       /* RUN_COMPUTE, which never ends here */
    h.stream_addr = hang.va;
    h.stream_size = 8;
    h.queue = 0;
    c[0].stream_addr = VA_STREAM;
    c[0].stream_size = stream_store(&cs, VA_DATA, 7);
    c[0].queue = 0;
    CHECK_EQ(csf_wddm_submit(&t.w, 1, &c[0], 1), 0);
    CHECK_EQ(csf_wddm_submit(&t.w, 2, &h, 1), 0);
    CHECK_EQ(csf_wddm_poll(&t.w, &fence), 1);
    CHECK_EQ(fence, 1);
    CHECK_EQ(((u32 *)data.mem.kva)[0], 7);
    CHECK_EQ(t.h.dev.jobs_timed_out, 0);
    CHECK_EQ(t.w.state, CSF_WDDM_UP);
    /* Half a second of polling: B is still running, nothing has ended. */
    CHECK_EQ(poll_for(&t, 50, 10000), 0);
    CHECK_EQ(t.h.dev.jobs_timed_out, 0);
    CHECK_EQ(t.w.state, CSF_WDDM_UP);
    CHECK_EQ(csf_wddm_busy(&t.w), 1);
    /* It still times out 5 s on, with an age that is a time. */
    CHECK_EQ(poll_for(&t, 60, 100000), 0);
    CHECK_EQ(t.h.dev.jobs_timed_out, 1);
    CHECK(log_get("CsfToUs", &v) && v > 5000000 && v < 6000000);
    CHECK_EQ(t.w.state, CSF_WDDM_UP | CSF_WDDM_HUNG);
    CHECK_EQ(csf_wddm_reset(&t.w), 0);
    CHECK_EQ(t.w.state, CSF_WDDM_UP);
    alloc_free(&t, &cs);
    alloc_free(&t, &hang);
    alloc_free(&t, &data);
    stop(&t);

    /* fd5e93b through the worker: a lost user doorbell is rung again, the
     * DMA buffer completes, and no TDR is needed. Nothing is submitted
     * behind it, whose doorbell would make the firmware look at the ring. */
    puts("== csf_wddm: a lost doorbell is rung again, and the next DMA buffer is not held up");
    cfg = good_cfg();
    CHECK_EQ(start(&t, cfg), 0);
    CHECK_EQ(alloc_map(&t, &cs, VA_STREAM, 0x10000), 0);
    CHECK_EQ(alloc_map(&t, &data, VA_DATA, 0x1000), 0);
    c[0].stream_addr = VA_STREAM;
    c[0].stream_size = stream_store(&cs, VA_DATA, 0x11);
    CHECK_EQ(csf_wddm_submit(&t.w, 1, &c[0], 1), 0);
    CHECK_EQ(poll_for(&t, 2, 100), 1);
    t.h.sim.cfg.drop_user_doorbells = 1;
    {
        struct alloc part = cs;

        part.mem.kva = (u8 *)cs.mem.kva + 0x100;
        c[1].stream_addr = VA_STREAM + 0x100;
        c[1].stream_size = stream_store(&part, VA_DATA + 4, 0x22);
        c[1].queue = 0;
    }
    CHECK_EQ(csf_wddm_submit(&t.w, 2, &c[1], 1), 0);
    CHECK_EQ(poll_for(&t, 50, 10000), 2);   /* no later doorbell to cover for it */
    CHECK_EQ(((u32 *)data.mem.kva)[1], 0x22);
    CHECK_EQ(t.h.dev.doorbell_retries, 1);
    CHECK_EQ(csf_wddm_submit(&t.w, 3, &c[0], 1), 0);
    CHECK_EQ(poll_for(&t, 2, 100), 3);
    CHECK_EQ(t.h.dev.jobs_timed_out, 0);
    CHECK_EQ(t.w.state, CSF_WDDM_UP);
    alloc_free(&t, &cs);
    alloc_free(&t, &data);
    stop(&t);
}

/* m5test csf probe's core: where the GPU writes a VA, against what the page
 * tables and maliwddm's list say. */
static void test_probe(void)
{
    struct wctx t;
    struct alloc a, b;
    struct csf_wddm_probe p;
    u32 i;

    puts("== csf_wddm: the write probe: PTE, maliwddm's page, a GPU store read back by the CPU");
    CHECK_EQ(start(&t, good_cfg()), 0);
    CHECK_EQ(alloc_map(&t, &a, VA_DATA, 0x2000), 0);
    CHECK_EQ(csf_wddm_probe(&t.w, VA_DATA + 0x1040, 0x5eed1234, &p), 0);
    CHECK_EQ(p.pte & 0xfffffffff000ull, a.mem.pa[1]);
    CHECK_EQ(p.rec_pa, a.mem.pa[1] + 0x40);
    for (i = 0; i < 10 && !csf_wddm_probe_done(&t.w, &p); i++)
        poll_for(&t, 1, 100);
    CHECK_EQ(p.done, 1);
    CHECK_EQ(p.control, ~0x5eed1234u);
    CHECK_EQ(((u32 *)a.mem.kva)[0x1040 / 4], 0x5eed1234);
    CHECK_EQ(t.w.state, CSF_WDDM_UP);

    /* VidMm moved it: unmapped, then mapped at the same VA on other pages.
     * The next store lands in the new pages, not the old. */
    CHECK_EQ(alloc_map(&t, &b, VA_DATA + 0x10000, 0x2000), 0);
    csf_wddm_unmap(&t.w, VA_DATA + 0x10000);
    csf_wddm_unmap(&t.w, VA_DATA);
    CHECK_EQ(csf_wddm_map(&t.w, VA_DATA, b.mem.pa, 2, 0), 0);
    CHECK_EQ(csf_wddm_probe(&t.w, VA_DATA + 0x1040, 0x0badf00d, &p), 0);
    CHECK_EQ(p.rec_pa, b.mem.pa[1] + 0x40);
    for (i = 0; i < 10 && !csf_wddm_probe_done(&t.w, &p); i++)
        poll_for(&t, 1, 100);
    CHECK_EQ(p.done, 1);
    CHECK_EQ(((u32 *)b.mem.kva)[0x1040 / 4], 0x0badf00d);
    CHECK_EQ(((u32 *)a.mem.kva)[0x1040 / 4], 0x5eed1234);

    /* Not mapped: no job, no fault. */
    CHECK_EQ(csf_wddm_probe(&t.w, VA_DATA + 0x20000, 1, &p), -MK_EFAULT);
    CHECK_EQ(p.pte, 0);
    CHECK_EQ(t.h.dev.mmu_faults, 0);
    /* Fences submitted after a probe complete after it. */
    CHECK_EQ(csf_wddm_probe(&t.w, VA_DATA, 2, &p), 0);
    CHECK_EQ(csf_wddm_submit(&t.w, 7, NULL, 0), 0);
    CHECK_EQ(poll_for(&t, 4, 100), 7);
    CHECK_EQ(((u32 *)b.mem.kva)[0], 2);
    csf_wddm_unmap(&t.w, VA_DATA);
    t.h.os.mem_free(&t.h, &a.mem);
    t.h.os.mem_free(&t.h, &b.mem);
    stop(&t);
}

static void test_mmu_fault(void)
{
    struct wctx t;
    struct alloc cs, data;
    struct csf_wddm_cmd c = {0};

    puts("== csf_wddm: an MMU fault ends the group; the reset makes the shared VM usable again");
    CHECK_EQ(start(&t, good_cfg()), 0);
    CHECK_EQ(alloc_map(&t, &cs, VA_STREAM, 0x10000), 0);
    CHECK_EQ(alloc_map(&t, &data, VA_DATA, 0x1000), 0);
    c.stream_addr = VA_STREAM;
    c.stream_size = stream_store(&cs, 0x7000000000ull, 1);     /* nothing there */
    c.queue = 0;
    CHECK_EQ(csf_wddm_submit(&t.w, 1, &c, 1), 0);
    CHECK_EQ(poll_for(&t, 4, 1000), 0);
    CHECK_EQ(t.h.dev.mmu_faults, 1);
    CHECK_EQ(t.w.state, CSF_WDDM_UP | CSF_WDDM_HUNG);
    CHECK_EQ(csf_wddm_vm(&t.w)->unusable, 1);
    CHECK_EQ(csf_wddm_reset(&t.w), 0);
    CHECK_EQ(t.w.resets_group, 1);
    CHECK_EQ(csf_wddm_vm(&t.w)->unusable, 0);
    c.stream_size = stream_store(&cs, VA_DATA, 3);
    CHECK_EQ(csf_wddm_submit(&t.w, 2, &c, 1), 0);
    CHECK_EQ(poll_for(&t, 4, 100), 2);
    CHECK_EQ(((u32 *)data.mem.kva)[0], 3);
    alloc_free(&t, &cs);
    alloc_free(&t, &data);
    stop(&t);

    /* The hardware: the faulting access is held until the AS is disabled,
     * and the CSG cannot acknowledge TERMINATE before that. The board
     * (2026-12-16): without the disable every MMU fault became a full
     * reset, which loses the UMDs' tiler heaps, whose VAs they keep using
     * (faults at 0x8000058xxxxx, TDR after TDR). */
    puts("== csf_wddm: an MMU fault on hardware that holds the access: a group reset, heaps kept");
    {
        struct sim_cfg cfg = good_cfg();
        struct csf_heap_create_args hc;
        static int owner;
        struct csf_vm *vm;

        cfg.mmu_fault_stalls = 1;
        CHECK_EQ(start(&t, cfg), 0);
        CHECK_EQ(alloc_map(&t, &cs, VA_STREAM, 0x10000), 0);
        CHECK_EQ(alloc_map(&t, &data, VA_DATA, 0x1000), 0);
        memset(&hc, 0, sizeof(hc));
        hc.initial_chunk_count = 1;
        hc.chunk_size = 256 << 10;
        hc.max_chunks = 4;
        hc.target_in_flight = 1;
        CHECK_EQ(csf_wddm_drm(&t.w, &owner, MALIKM_NR_PANTHOR_TILER_HEAP_CREATE, (u8 *)&hc, sizeof(hc)), 0);
        c.stream_addr = VA_STREAM;
        c.stream_size = stream_store(&cs, 0x7000000000ull, 1);
        c.queue = 0;
        CHECK_EQ(csf_wddm_submit(&t.w, 1, &c, 1), 0);
        CHECK_EQ(poll_for(&t, 4, 1000), 0);
        CHECK_EQ(t.h.dev.mmu_faults, 1);
        CHECK_EQ(t.w.state, CSF_WDDM_UP | CSF_WDDM_HUNG);
        CHECK_EQ(csf_wddm_reset(&t.w), 0);
        CHECK_EQ(t.w.resets_group, 1);
        CHECK_EQ(t.w.resets_full, 0);
        vm = csf_wddm_vm(&t.w);
        CHECK(vm != NULL);
        if (vm) {
            CHECK_EQ(vm->heaps[hc.handle & 0xffff].used, 1);
            CHECK_EQ(csf_vm_lookup(&t.h.dev, vm, hc.tiler_heap_ctx_gpu_va) != 0, 1);
            CHECK_EQ(csf_vm_lookup(&t.h.dev, vm, hc.first_heap_chunk_gpu_va) != 0, 1);
        }
        /* The AS translates again: the next job runs. */
        c.stream_size = stream_store(&cs, VA_DATA, 4);
        CHECK_EQ(csf_wddm_submit(&t.w, 2, &c, 1), 0);
        CHECK_EQ(poll_for(&t, 4, 100), 2);
        CHECK_EQ(((u32 *)data.mem.kva)[0], 4);
        alloc_free(&t, &cs);
        alloc_free(&t, &data);
        stop(&t);
    }
}

/*
 * The board (2026-12-16, 00b0e13): TDR after TDR, every one with fences
 * queued behind a group the GPU had ended (CsfCsFatal 0x3149,
 * CS_INSTR_INVALID on a HEAP_OPERATION), and dxgkrnl's preemption request
 * never answered because the queue never drained. A group that ended by
 * itself is now replaced at once and its fences complete; a DMA buffer
 * built before the last reset does not run.
 */
static void test_recover(void)
{
    struct wctx t;
    struct alloc cs, data;
    struct csf_wddm_cmd c = {0};
    u32 fence = 0;

    puts("== csf_wddm: a group the GPU ended is replaced at once; its queued fences complete");
    CHECK_EQ(start(&t, good_cfg()), 0);
    CHECK_EQ(alloc_map(&t, &cs, VA_STREAM, 0x10000), 0);
    CHECK_EQ(alloc_map(&t, &data, VA_DATA, 0x1000), 0);
    CHECK_EQ(csf_wddm_recover(&t.w, &fence), 0);           /* nothing ended: nothing happens */
    CHECK_EQ(t.w.recoveries, 0);
    CHECK_EQ(t.w.reset_gen, 0);
    c.stream_addr = VA_STREAM;
    c.stream_size = stream_store(&cs, 0x7000000000ull, 1);     /* nothing there: an MMU fault */
    CHECK_EQ(csf_wddm_submit(&t.w, 1, &c, 1), 0);
    CHECK_EQ(poll_for(&t, 4, 1000), 0);
    CHECK_EQ(t.w.state, CSF_WDDM_UP | CSF_WDDM_HUNG);
    c.stream_size = stream_store(&cs, VA_DATA, 2);
    CHECK_EQ(csf_wddm_submit(&t.w, 2, &c, 1), 0);              /* refused by the ended group */
    CHECK_EQ(csf_wddm_submit(&t.w, 3, NULL, 0), 0);
    CHECK_EQ(poll_for(&t, 2, 1000), 0);
    CHECK_EQ(csf_wddm_busy(&t.w), 3);
    CHECK_EQ(csf_wddm_recover(&t.w, &fence), 1);
    CHECK_EQ(fence, 3);
    CHECK_EQ(t.w.last_completed, 3);
    CHECK_EQ(csf_wddm_busy(&t.w), 0);
    CHECK_EQ(t.w.state, CSF_WDDM_UP);
    CHECK_EQ(t.w.recoveries, 1);
    CHECK_EQ(t.w.reset_gen, 1);
    CHECK_EQ(t.w.resets_group, 1);
    CHECK_EQ(t.w.resets_full, 0);
    CHECK_EQ(((u32 *)data.mem.kva)[0], 0);
    CHECK_EQ(poll_for(&t, 2, 100), 0);                         /* nothing completes twice */

    puts("== csf_wddm: a DMA buffer built before the last reset does not run; its fence still completes");
    c.stream_size = stream_store(&cs, VA_DATA, 5);
    c.gen = 0 + 1;                                             /* made at reset_gen 0 */
    CHECK_EQ(csf_wddm_submit(&t.w, 4, &c, 1), 0);
    CHECK_EQ(poll_for(&t, 4, 100), 4);
    CHECK_EQ(t.w.stale, 1);
    CHECK_EQ(((u32 *)data.mem.kva)[0], 0);
    c.gen = 1 + 1;                                             /* made since */
    CHECK_EQ(csf_wddm_submit(&t.w, 5, &c, 1), 0);
    CHECK_EQ(poll_for(&t, 4, 100), 5);
    CHECK_EQ(((u32 *)data.mem.kva)[0], 5);
    c.stream_size = stream_store(&cs, VA_DATA, 6);
    c.gen = 0;                                                 /* not known: runs */
    CHECK_EQ(csf_wddm_submit(&t.w, 6, &c, 1), 0);
    CHECK_EQ(poll_for(&t, 4, 100), 6);
    CHECK_EQ(((u32 *)data.mem.kva)[0], 6);
    CHECK_EQ(t.w.stale, 1);
    alloc_free(&t, &cs);
    alloc_free(&t, &data);
    stop(&t);
}

/*
 * CsfIsolate (docs/G610-M4.md, TDR): one device's hung or faulting job
 * ends the group; only that device's contexts start again, the others'
 * work runs on the new group. The engine reset (DxgkDdiResetEngine) keeps
 * the firmware and names the aborted packet; dxgkrnl resubmits the rest
 * with new fences. The worker's own recovery puts them back itself.
 */
static void test_isolate(void)
{
    static int dev_a, dev_b;        /* two WDDM devices: a guilty, b innocent */
    struct wctx t;
    struct alloc cs, cs2, hang, data;
    struct csf_wddm_cmd c = {0}, h = {0}, b = {0};
    struct sim_cfg cfg;
    u32 fence = 0, aborted = 0;

    puts("== csf_wddm isolate: an engine reset ends the group, only the hung job's device starts again");
    cfg = good_cfg();
    cfg.stall_runs = 1;
    CHECK_EQ(start(&t, cfg), 0);
    t.w.isolate = 1;
    CHECK_EQ(alloc_map(&t, &cs, VA_STREAM, 0x10000), 0);
    CHECK_EQ(alloc_map(&t, &cs2, VA_STREAM + 0x20000, 0x1000), 0);
    CHECK_EQ(alloc_map(&t, &hang, VA_STREAM + 0x10000, 0x1000), 0);
    CHECK_EQ(alloc_map(&t, &data, VA_DATA, 0x1000), 0);
    ((u64 *)hang.mem.kva)[0] = op(4);       /* RUN_COMPUTE, which never ends here */
    h.stream_addr = hang.va;
    h.stream_size = 8;
    h.gen = 0 + 1;
    c.stream_addr = VA_STREAM;
    c.stream_size = stream_store(&cs, VA_DATA, 7);
    c.gen = 0 + 1;
    b.stream_addr = cs2.va;
    b.stream_size = stream_store(&cs2, VA_DATA + 4, 0xb0);
    b.gen = 0 + 1;
    CHECK_EQ(csf_wddm_gen(&t.w, &dev_a), 0);
    CHECK_EQ(csf_wddm_submit_owned(&t.w, 10, &dev_b, &c, 1), 0);
    CHECK_EQ(csf_wddm_submit_owned(&t.w, 11, &dev_a, &h, 1), 0);
    CHECK_EQ(csf_wddm_submit_owned(&t.w, 12, &dev_b, &b, 1), 0);
    CHECK_EQ(csf_wddm_submit_owned(&t.w, 13, NULL, NULL, 0), 0);    /* a present */
    CHECK_EQ(poll_for(&t, 20, 1000), 10);
    CHECK_EQ(csf_wddm_busy(&t.w), 3);
    CHECK_EQ(csf_wddm_reset_engine(&t.w, &aborted), 0);
    CHECK_EQ(aborted, 11);
    CHECK_EQ(csf_wddm_busy(&t.w), 0);
    CHECK_EQ(t.w.state, CSF_WDDM_UP);
    CHECK_EQ(t.w.reset_gen, 0);
    CHECK_EQ(csf_wddm_gen(&t.w, &dev_a), 1);
    CHECK_EQ(csf_wddm_gen(&t.w, &dev_b), 0);
    CHECK_EQ(t.w.resets_engine, 1);
    CHECK_EQ(t.w.resets_full, 0);
    CHECK_EQ(t.w.isolated, 1);
    CHECK_EQ(t.h.sim.csg[0].terminates, 1);
    CHECK_EQ(((u32 *)data.mem.kva)[1], 0);                         /* 12 never ran */
    /* dxgkrnl resubmits what came after the aborted packet, new fences: b's runs, a's old one is stale. */
    CHECK_EQ(csf_wddm_submit_owned(&t.w, 20, &dev_b, &b, 1), 0);
    CHECK_EQ(poll_for(&t, 4, 100), 20);
    CHECK_EQ(((u32 *)data.mem.kva)[1], 0xb0);
    c.stream_size = stream_store(&cs, VA_DATA, 9);
    CHECK_EQ(csf_wddm_submit_owned(&t.w, 21, &dev_a, &c, 1), 0);
    CHECK_EQ(poll_for(&t, 4, 100), 21);
    CHECK_EQ(t.w.stale, 1);
    CHECK_EQ(((u32 *)data.mem.kva)[0], 7);
    c.gen = 1 + 1;                                                  /* a's context, made again */
    CHECK_EQ(csf_wddm_submit_owned(&t.w, 22, &dev_a, &c, 1), 0);
    CHECK_EQ(poll_for(&t, 4, 100), 22);
    CHECK_EQ(((u32 *)data.mem.kva)[0], 9);

    puts("== csf_wddm isolate: the TDR test job blames the device that asked for it");
    CHECK_EQ(csf_wddm_hang(&t.w), 0);
    t.w.hang_owner = &dev_b;
    b.stream_size = stream_store(&cs2, VA_DATA + 4, 0xb1);
    CHECK_EQ(csf_wddm_submit_owned(&t.w, 23, &dev_a, &c, 1), 0);
    CHECK_EQ(poll_for(&t, 4, 1000), 0);
    CHECK_EQ(csf_wddm_reset_engine(&t.w, &aborted), 0);
    CHECK_EQ(aborted, 0);                           /* no packet of dxgkrnl's: 23 waited behind it */
    CHECK_EQ(csf_wddm_gen(&t.w, &dev_b), 1);
    CHECK_EQ(csf_wddm_gen(&t.w, &dev_a), 1);
    CHECK_EQ(t.w.hang.size, 0);
    /* m5test escapes on the adapter (no device): everyone's generation, as without isolate. */
    CHECK_EQ(csf_wddm_hang(&t.w), 0);
    CHECK_EQ(poll_for(&t, 2, 1000), 0);
    CHECK_EQ(csf_wddm_reset_engine(&t.w, &aborted), 0);
    CHECK_EQ(t.w.reset_gen, 1);
    CHECK_EQ(csf_wddm_gen(&t.w, NULL), 1);
    CHECK_EQ(csf_wddm_gen(&t.w, &dev_a), 2);

    puts("== csf_wddm isolate: TERMINATE not acknowledged: the engine reset fails, the adapter reset reboots the MCU");
    h.gen = 2 + 1;
    CHECK_EQ(csf_wddm_submit_owned(&t.w, 24, &dev_a, &h, 1), 0);
    CHECK_EQ(poll_for(&t, 2, 1000), 0);
    t.h.sim.cfg.csg_no_terminate_ack = 1;
    CHECK_EQ(csf_wddm_reset_engine(&t.w, &aborted), -MK_EIO);
    CHECK_EQ(aborted, 24);
    CHECK_EQ(t.w.resets_full, 0);
    CHECK_EQ(csf_wddm_reset(&t.w), 0);              /* DxgkDdiResetFromTimeout */
    t.h.sim.cfg.csg_no_terminate_ack = 0;
    CHECK_EQ(t.w.resets_full, 1);
    CHECK_EQ(t.w.reset_gen, 2);
    CHECK_EQ(csf_wddm_gen(&t.w, &dev_b), 3);        /* everyone's moved */
    csf_wddm_owner_gone(&t.w, &dev_a);
    CHECK_EQ(csf_wddm_gen(&t.w, &dev_a), 2);
    alloc_free(&t, &cs);
    alloc_free(&t, &cs2);
    alloc_free(&t, &hang);
    alloc_free(&t, &data);
    stop(&t);

    puts("== csf_wddm isolate: an MMU fault: the worker's recovery runs the other device's work again");
    CHECK_EQ(start(&t, good_cfg()), 0);
    t.w.isolate = 1;
    CHECK_EQ(alloc_map(&t, &cs, VA_STREAM, 0x10000), 0);
    CHECK_EQ(alloc_map(&t, &cs2, VA_STREAM + 0x20000, 0x1000), 0);
    CHECK_EQ(alloc_map(&t, &data, VA_DATA, 0x1000), 0);
    c.stream_addr = VA_STREAM;
    c.stream_size = stream_store(&cs, 0x7000000000ull, 1);         /* nothing there */
    c.gen = 0 + 1;
    b.stream_size = stream_store(&cs2, VA_DATA + 4, 0x31);
    b.gen = 0 + 1;
    CHECK_EQ(csf_wddm_submit_owned(&t.w, 30, &dev_a, &c, 1), 0);
    CHECK_EQ(poll_for(&t, 4, 1000), 0);
    CHECK_EQ(t.w.state, CSF_WDDM_UP | CSF_WDDM_HUNG);
    CHECK_EQ(csf_wddm_submit_owned(&t.w, 31, &dev_b, &b, 1), 0);   /* refused by the ended group */
    CHECK_EQ(csf_wddm_submit_owned(&t.w, 32, &dev_a, &b, 1), 0);   /* the guilty device's next */
    CHECK_EQ(csf_wddm_submit_owned(&t.w, 33, NULL, NULL, 0), 0);
    CHECK_EQ(poll_for(&t, 2, 1000), 0);
    CHECK_EQ(csf_wddm_recover(&t.w, &fence), 1);
    CHECK_EQ(fence, 30);
    CHECK_EQ(t.w.replayed, 3);
    CHECK_EQ(t.w.reset_gen, 0);
    CHECK_EQ(csf_wddm_gen(&t.w, &dev_a), 1);
    CHECK_EQ(csf_wddm_gen(&t.w, &dev_b), 0);
    CHECK_EQ(t.w.state, CSF_WDDM_UP);
    CHECK_EQ(csf_wddm_vm(&t.w)->unusable, 0);
    CHECK_EQ(poll_for(&t, 4, 100), 33);
    CHECK_EQ(((u32 *)data.mem.kva)[1], 0x31);
    CHECK_EQ(t.w.stale, 1);                         /* 32 ran nothing */
    CHECK_EQ(t.h.sim.csg[0].cs[0].calls + t.h.sim.csg[1].cs[0].calls >= 1, 1);
    alloc_free(&t, &cs);
    alloc_free(&t, &cs2);
    alloc_free(&t, &data);
    stop(&t);
}

static void test_escape(void)
{
    struct wctx t;
    int owner_a, owner_b;
    struct csf_heap_create_args hc;
    struct csf_heap_destroy_args hd;
    struct csf_vm *vm;

    puts("== csf_wddm: DEV_QUERY as the escape carries it; heaps belong to the device that made them");
    CHECK_EQ(start(&t, good_cfg()), 0);
    {
        /* The struct, then the array, its pointer an offset (malikm_panthor.c). */
        struct {
            struct csf_dev_query q;
            u32 info[64];
        } m;

        memset(&m, 0, sizeof(m));
        m.q.type = CSF_QUERY_GPU_INFO;
        m.q.size = sizeof(m.info);
        m.q.pointer = sizeof(m.q);
        CHECK_EQ(csf_wddm_drm(&t.w, &owner_a, MALIKM_NR_PANTHOR_DEV_QUERY, (u8 *)&m, sizeof(m)), 0);
        CHECK_EQ(m.info[0], 0xa8670005);
    }
    memset(&hc, 0, sizeof(hc));
    hc.vm_id = 99;              /* the UMD's own number: the KMD puts its VM in */
    hc.initial_chunk_count = 1;
    hc.chunk_size = 256 << 10;
    hc.max_chunks = 4;
    hc.target_in_flight = 1;
    CHECK_EQ(csf_wddm_drm(&t.w, NULL, MALIKM_NR_PANTHOR_TILER_HEAP_CREATE, (u8 *)&hc, sizeof(hc)), -MK_EINVAL);
    CHECK_EQ(csf_wddm_drm(&t.w, &owner_a, MALIKM_NR_PANTHOR_TILER_HEAP_CREATE, (u8 *)&hc, sizeof(hc)), 0);
    CHECK_EQ(hc.vm_id, t.w.vm_id);
    CHECK(hc.tiler_heap_ctx_gpu_va >= csf_wddm_vm(&t.w)->kernel_start);
    vm = csf_wddm_vm(&t.w);
    CHECK_EQ(vm->heaps[hc.handle & 0xffff].used, 1);
    hd.handle = hc.handle;
    hd.pad = 0;
    CHECK_EQ(csf_wddm_drm(&t.w, &owner_b, MALIKM_NR_PANTHOR_TILER_HEAP_DESTROY, (u8 *)&hd, sizeof(hd)),
             -MK_EINVAL);
    CHECK_EQ(vm->heaps[hc.handle & 0xffff].used, 1);
    csf_wddm_owner_gone(&t.w, &owner_a);
    CHECK_EQ(vm->heaps[hc.handle & 0xffff].used, 0);
    CHECK_EQ(csf_wddm_drm(&t.w, &owner_a, MALIKM_NR_PANTHOR_TILER_HEAP_DESTROY, (u8 *)&hd, sizeof(hd)),
             -MK_EINVAL);
    CHECK_EQ(csf_wddm_drm(&t.w, &owner_a, MALIKM_NR_PANTHOR_VM_CREATE, (u8 *)&hd, sizeof(hd)), -MK_ENOSYS);
    {
        struct csf_vm_get_state_args st = {7, 1};

        CHECK_EQ(csf_wddm_drm(&t.w, &owner_a, MALIKM_NR_PANTHOR_VM_GET_STATE, (u8 *)&st, sizeof(st)), 0);
        CHECK_EQ(st.state, 0);
    }
    stop(&t);
}

/* ---- client groups (Vulkan) ---- */

static u8 client_priority = 1;

/* GROUP_CREATE as the shim sends panvk's: n queues of 64 KiB, every core. */
static s32 client_make(struct wctx *t, const void *owner, u32 n, u32 *handle)
{
    struct {
        struct csf_group_create_args a;
        struct csf_queue_create q[8];
    } m;
    s32 r;

    memset(&m, 0, sizeof(m));
    for (u32 i = 0; i < n; i++) {
        m.q[i].priority = 1;
        m.q[i].ringbuf_size = 65536;
    }
    m.a.queues.stride = sizeof(m.q[0]);
    m.a.queues.count = n;
    m.a.queues.array = sizeof(m.a);
    m.a.max_compute_cores = m.a.max_fragment_cores = 4;
    m.a.max_tiler_cores = 1;
    m.a.priority = client_priority;
    m.a.compute_core_mask = m.a.fragment_core_mask = 0x50005;
    m.a.tiler_core_mask = 1;
    m.a.vm_id = 77;             /* the UMD's own number */
    r = csf_wddm_drm(&t->w, owner, MALIKM_NR_PANTHOR_GROUP_CREATE, (u8 *)&m, sizeof(m));
    *handle = r ? 0 : m.a.group_handle;
    return r;
}

static s32 client_state(struct wctx *t, const void *owner, u32 handle)
{
    struct csf_group_get_state_args a = {handle, 0, 0, 0};
    s32 r = csf_wddm_drm(&t->w, owner, MALIKM_NR_PANTHOR_GROUP_GET_STATE, (u8 *)&a, sizeof(a));

    CHECK_EQ(a.group_handle, handle);
    return r ? r : (s32)a.state;
}

/* A stream at offset of the stream allocation, built instruction by
 * instruction. SW_*: words in the data allocation. */
struct strm {
    struct alloc *cs;
    u32 off, n;
};

static struct strm strm_at(struct alloc *cs, u32 off)
{
    struct strm s = {cs, off, 0};

    return s;
}

static void emit(struct strm *s, u64 ins)
{
    ((u64 *)((u8 *)s->cs->mem.kva + s->off))[s->n++] = ins;
}

static void emit_store(struct strm *s, u64 va, u32 v)
{
    emit(s, g610_cs_move48(80, va));
    emit(s, g610_cs_move32(10, v));
    emit(s, g610_cs_store_multiple(10, 80, 1, 0));
    emit(s, g610_cs_wait(1));
}

static void emit_add(struct strm *s, u64 va)
{
    emit(s, g610_cs_move48(80, va));
    emit(s, g610_cs_move48(82, 1));
    emit(s, g610_cs_sync_add64(80, 82, 0, 0, 0, 0));
}

/* SYNC_WAIT64 until [va] > v. */
static void emit_wait(struct strm *s, u64 va, u32 v)
{
    emit(s, g610_cs_move48(80, va));
    emit(s, g610_cs_move48(82, v));
    emit(s, op(53) | 80ull << 40 | 82ull << 32 | 1ull << 28);
}

/* [to] = [from], for "the job before it had run". */
static void emit_copy(struct strm *s, u64 from, u64 to)
{
    emit(s, g610_cs_move48(80, from));
    emit(s, op(20) | 10ull << 48 | 80ull << 40 | 1ull << 16);   /* LOAD_MULTIPLE r10 */
    emit(s, g610_cs_wait(1));
    emit(s, g610_cs_move48(80, to));
    emit(s, g610_cs_store_multiple(10, 80, 1, 0));
    emit(s, g610_cs_wait(1));
}

static struct csf_wddm_cmd strm_cmd(const struct strm *s, u32 client, u32 queue, u32 after_all)
{
    struct csf_wddm_cmd c;

    memset(&c, 0, sizeof(c));
    c.stream_addr = s->cs->va + s->off;
    c.stream_size = s->n * 8;
    c.client = client;
    c.queue = queue;
    c.after_all = after_all;
    return c;
}

static void test_client_groups(void)
{
    struct wctx t;
    struct alloc cs, data;
    struct csf_wddm_cmd c[3];
    struct strm v, f, k;
    volatile u32 *d;
    int owner_a, owner_b, slot;
    u32 g1 = 0, g2 = 0, h[4], fence;

    puts("== csf_wddm: client groups are refused until allowed; one belongs to its device");
    CHECK_EQ(start(&t, good_cfg()), 0);
    CHECK_EQ(alloc_map(&t, &cs, VA_STREAM, 0x10000), 0);
    CHECK_EQ(alloc_map(&t, &data, VA_DATA, 0x1000), 0);
    d = data.mem.kva;
    CHECK_EQ(client_make(&t, &owner_a, 3, &g1), -MK_EPERM);
    t.w.client_max = CSF_WDDM_CLIENTS;
    CHECK_EQ(client_make(&t, NULL, 3, &g1), -MK_EINVAL);
    CHECK_EQ(client_make(&t, &owner_a, 1, &g1), -MK_EINVAL);    /* one queue: the shared group's */
    CHECK_EQ(client_make(&t, &owner_a, 5, &g1), -MK_EINVAL);
    CHECK_EQ(client_make(&t, &owner_a, 3, &g1), 0);
    CHECK(g1 != 0);
    CHECK_EQ(csf_wddm_client_queues(&t.w, &owner_a, g1), 3);
    CHECK_EQ(csf_wddm_client_queues(&t.w, &owner_b, g1), 0);
    CHECK_EQ(csf_wddm_client_queues(&t.w, &owner_a, 0), 0);
    CHECK_EQ(client_state(&t, &owner_a, g1), 0);
    CHECK_EQ(client_state(&t, &owner_b, g1), -MK_EINVAL);
    slot = t.w.f.groups[t.w.clients[0].group - 1]->slot;
    CHECK(slot > 0);

    puts("== csf_wddm: streams of one DMA buffer that wait for each other both ways, on three queues");
    v = strm_at(&cs, 0);                /* waits for the compute stream, then lets it go on */
    emit_wait(&v, VA_DATA + 0x100, 0);
    emit_store(&v, VA_DATA, 1);
    emit_add(&v, VA_DATA + 0x140);
    f = strm_at(&cs, 0x400);            /* after both */
    emit_wait(&f, VA_DATA + 0x180, 0);
    emit_store(&f, VA_DATA + 4, 2);
    k = strm_at(&cs, 0x800);
    emit_add(&k, VA_DATA + 0x100);
    emit_wait(&k, VA_DATA + 0x140, 0);
    emit_copy(&k, VA_DATA, VA_DATA + 8);
    emit_add(&k, VA_DATA + 0x180);
    c[0] = strm_cmd(&v, g1, 0, 1);      /* after_all must not make them wait for each other */
    c[1] = strm_cmd(&f, g1, 1, 1);
    c[2] = strm_cmd(&k, g1, 2, 1);
    CHECK_EQ(csf_wddm_submit_owned(&t.w, 1, &owner_a, c, 3), 0);
    CHECK_EQ(csf_wddm_submit_owned(&t.w, 2, &owner_a, NULL, 0), 0);
    CHECK_EQ(poll_for(&t, 10, 100), 2);
    CHECK_EQ(d[0], 1);
    CHECK_EQ(d[1], 2);
    CHECK_EQ(d[2], 1);
    CHECK_EQ(t.w.client_jobs, 3);
    CHECK_EQ(t.h.sim.csg[slot].cs[0].calls, 1);
    CHECK_EQ(t.h.sim.csg[slot].cs[1].calls, 1);
    CHECK_EQ(t.h.sim.csg[slot].cs[2].calls, 1);
    /* A DMA buffer is for one group. */
    c[1].client = 0;
    CHECK_EQ(csf_wddm_submit_owned(&t.w, 3, &owner_a, c, 2), -MK_EINVAL);
    c[1] = strm_cmd(&f, 0, 1, 0);
    CHECK_EQ(csf_wddm_submit_owned(&t.w, 3, &owner_a, &c[1], 1), -MK_EINVAL);

    puts("== csf_wddm: after_all holds a job until everything before it, on another queue and group, is done");
    CHECK_EQ(client_make(&t, &owner_a, 3, &g2), 0);
    memset(data.mem.kva, 0, 4096);
    v = strm_at(&cs, 0);
    emit_wait(&v, VA_DATA + 0x100, 0);
    emit_store(&v, VA_DATA, 0x55);
    k = strm_at(&cs, 0x400);
    emit_copy(&k, VA_DATA, VA_DATA + 4);
    f = strm_at(&cs, 0x800);
    emit_copy(&f, VA_DATA, VA_DATA + 8);
    c[0] = strm_cmd(&v, g1, 0, 0);
    CHECK_EQ(csf_wddm_submit_owned(&t.w, 10, &owner_a, c, 1), 0);
    c[0] = strm_cmd(&k, g1, 2, 1);
    CHECK_EQ(csf_wddm_submit_owned(&t.w, 11, &owner_a, c, 1), 0);
    c[0] = strm_cmd(&f, g2, 2, 1);
    CHECK_EQ(csf_wddm_submit_owned(&t.w, 12, &owner_a, c, 1), 0);
    CHECK_EQ(poll_for(&t, 10, 100), 0);
    CHECK_EQ(csf_wddm_busy(&t.w), 3);
    CHECK_EQ(t.h.sim.csg[slot].cs[2].calls, 1);         /* not in the ring yet */
    /* The shared group runs meanwhile (and lets the first go here); its
     * fence still comes last. */
    v = strm_at(&cs, 0xc00);
    emit_store(&v, VA_DATA + 12, 0x77);
    c[0] = strm_cmd(&v, 0, 0, 0);
    CHECK_EQ(csf_wddm_submit_owned(&t.w, 13, &owner_a, c, 1), 0);
    CHECK_EQ(poll_for(&t, 10, 100), 0);
    CHECK_EQ(d[3], 0x77);
    v = strm_at(&cs, 0x1000);
    emit_add(&v, VA_DATA + 0x100);
    c[0] = strm_cmd(&v, 0, 0, 0);
    CHECK_EQ(csf_wddm_submit_owned(&t.w, 14, &owner_a, c, 1), 0);
    CHECK_EQ(poll_for(&t, 20, 100), 14);
    CHECK_EQ(d[0], 0x55);
    CHECK_EQ(d[1], 0x55);
    CHECK_EQ(d[2], 0x55);

    puts("== csf_wddm: a client group's fatal error ends that group alone; its fences complete");
    v = strm_at(&cs, 0);
    emit_wait(&v, VA_DATA + 0x200, 0);  /* never: ended with the group */
    k = strm_at(&cs, 0x400);
    emit(&k, op(200));                  /* no such instruction */
    f = strm_at(&cs, 0x800);
    emit_store(&f, VA_DATA + 16, 0x99);
    c[0] = strm_cmd(&v, g1, 0, 0);
    c[1] = strm_cmd(&k, g1, 2, 0);
    CHECK_EQ(csf_wddm_submit_owned(&t.w, 20, &owner_a, c, 2), 0);
    c[0] = strm_cmd(&f, 0, 0, 0);
    CHECK_EQ(csf_wddm_submit_owned(&t.w, 21, &owner_a, c, 1), 0);
    CHECK_EQ(poll_for(&t, 10, 100), 21);
    CHECK_EQ(d[4], 0x99);
    CHECK(client_state(&t, &owner_a, g1) & CSF_GROUP_STATE_FATAL_FAULT);
    CHECK_EQ(client_state(&t, &owner_a, g2), 0);
    CHECK_EQ(t.w.state, CSF_WDDM_UP);
    CHECK_EQ(t.w.reset_gen, 0);
    /* What still comes for it does not run; its fence completes. */
    f = strm_at(&cs, 0x800);
    emit_store(&f, VA_DATA + 16, 0x9a);
    c[0] = strm_cmd(&f, g1, 1, 0);
    CHECK_EQ(csf_wddm_submit_owned(&t.w, 22, &owner_a, c, 1), 0);
    CHECK_EQ(poll_for(&t, 4, 100), 22);
    CHECK_EQ(d[4], 0x99);
    CHECK_EQ(t.w.client_dropped, 1);

    puts("== csf_wddm: at most four; they go with their device, and a late DMA buffer finds nothing");
    CHECK_EQ(client_make(&t, &owner_b, 3, &h[0]), 0);
    CHECK_EQ(client_make(&t, &owner_b, 2, &h[1]), 0);
    CHECK_EQ(client_make(&t, &owner_b, 3, &h[2]), -MK_ENOSPC);
    CHECK_EQ(t.w.clients_refused, 1);
    csf_wddm_owner_gone(&t.w, &owner_a);
    CHECK_EQ(csf_wddm_client_queues(&t.w, &owner_a, g1), 0);
    CHECK_EQ(csf_wddm_client_queues(&t.w, &owner_a, g2), 0);
    CHECK_EQ(csf_wddm_client_queues(&t.w, &owner_b, h[0]), 3);
    CHECK_EQ(client_make(&t, &owner_b, 3, &h[2]), 0);
    CHECK(h[2] != g1 && h[2] != g2);
    c[0].client = g2;
    CHECK_EQ(csf_wddm_submit_owned(&t.w, 30, &owner_b, c, 1), 0);
    CHECK_EQ(poll_for(&t, 4, 100), 30);
    CHECK_EQ(d[4], 0x99);
    {
        struct csf_group_destroy_args a = {h[2], 0};

        CHECK_EQ(csf_wddm_drm(&t.w, &owner_a, MALIKM_NR_PANTHOR_GROUP_DESTROY, (u8 *)&a, sizeof(a)), -MK_EINVAL);
        CHECK_EQ(csf_wddm_drm(&t.w, &owner_b, MALIKM_NR_PANTHOR_GROUP_DESTROY, (u8 *)&a, sizeof(a)), 0);
        CHECK_EQ(csf_wddm_drm(&t.w, &owner_b, MALIKM_NR_PANTHOR_GROUP_DESTROY, (u8 *)&a, sizeof(a)), -MK_EINVAL);
    }

    puts("== csf_wddm: a TDR ends client groups too; an unacknowledged TERMINATE of one is a full reset");
    v = strm_at(&cs, 0);
    emit_wait(&v, VA_DATA + 0x200, 0);
    c[0] = strm_cmd(&v, h[0], 0, 0);
    CHECK_EQ(csf_wddm_submit_owned(&t.w, 40, &owner_b, c, 1), 0);
    CHECK_EQ(poll_for(&t, 4, 100), 0);
    CHECK_EQ(csf_wddm_reset(&t.w), 0);
    CHECK_EQ(t.w.resets_group, 1);
    CHECK_EQ(csf_wddm_client_queues(&t.w, &owner_b, h[0]), 0);
    CHECK_EQ(client_make(&t, &owner_b, 3, &h[0]), 0);
    c[0].client = h[0];
    CHECK_EQ(csf_wddm_submit_owned(&t.w, 41, &owner_b, c, 1), 0);
    CHECK_EQ(poll_for(&t, 4, 100), 0);
    t.h.sim.cfg.csg_no_terminate_ack = 1;
    csf_wddm_owner_gone(&t.w, &owner_b);
    CHECK_EQ(poll_for(&t, 4, 100), 0);  /* the GPU may still be in its memory */
    CHECK_EQ(t.w.state, CSF_WDDM_UP | CSF_WDDM_HUNG);
    fence = 0;
    CHECK_EQ(csf_wddm_recover(&t.w, &fence), 1);
    t.h.sim.cfg.csg_no_terminate_ack = 0;
    CHECK_EQ(fence, 41);
    CHECK_EQ(t.w.resets_full, 1);
    CHECK_EQ(t.w.state, CSF_WDDM_UP);

    puts("== csf_wddm: an MMU fault of a client group is everyone's (one VM): recovered, and it starts again");
    CHECK_EQ(client_make(&t, &owner_b, 3, &h[0]), 0);
    v = strm_at(&cs, 0);
    emit_store(&v, 0x7000000000ull, 1);
    c[0] = strm_cmd(&v, h[0], 1, 0);
    CHECK_EQ(csf_wddm_submit_owned(&t.w, 50, &owner_b, c, 1), 0);
    CHECK_EQ(poll_for(&t, 4, 1000) == 50 || (t.w.state & CSF_WDDM_HUNG), 1);
    CHECK_EQ(t.w.state, CSF_WDDM_UP | CSF_WDDM_HUNG);
    (void)csf_wddm_recover(&t.w, &fence);
    CHECK_EQ(t.w.state, CSF_WDDM_UP);
    CHECK_EQ(client_state(&t, &owner_b, h[0]), -MK_EINVAL);
    CHECK_EQ(client_make(&t, &owner_b, 3, &h[0]), 0);
    v = strm_at(&cs, 0);
    emit_store(&v, VA_DATA + 20, 0x42);
    c[0] = strm_cmd(&v, h[0], 1, 1);
    CHECK_EQ(csf_wddm_submit_owned(&t.w, 51, &owner_b, c, 1), 0);
    CHECK_EQ(poll_for(&t, 4, 100), 51);
    CHECK_EQ(d[5], 0x42);
    alloc_free(&t, &cs);
    alloc_free(&t, &data);
    stop(&t);
}

/* Client groups beside G610Csg 1's two lanes, with CsfIsolate: who loses
 * what when a group ends, and what goes on. */
static void test_client_isolate(void)
{
    struct wctx t;
    struct alloc cs, data;
    struct csf_wddm_cmd c;
    struct strm hold, bad, go, far, v;
    volatile u32 *d;
    int app, vk_a, vk_b, dwm;
    u32 ga = 0, gb = 0, x = 0, fence = 0, aborted = 0;

    puts("== csf_wddm: client groups beside two lanes; not at HIGH priority, not with G610Csg 2");
    CHECK_EQ(start(&t, good_cfg()), 0);
    CHECK_EQ(alloc_map(&t, &cs, VA_STREAM, 0x10000), 0);
    CHECK_EQ(alloc_map(&t, &data, VA_DATA, 0x1000), 0);
    d = data.mem.kva;
    t.w.isolate = 1;
    t.w.client_max = CSF_WDDM_CLIENTS;
    CHECK_EQ(csf_wddm_set_lanes(&t.w, 2), 0);
    t.w.preempt = 1;
    CHECK_EQ(client_make(&t, &vk_a, 3, &ga), -MK_EPERM);
    t.w.preempt = 0;
    client_priority = 2;
    CHECK_EQ(client_make(&t, &vk_a, 3, &ga), -MK_EINVAL);
    client_priority = 1;
    CHECK_EQ(client_make(&t, &vk_a, 3, &ga), 0);
    CHECK_EQ(client_make(&t, &vk_b, 3, &gb), 0);

    hold = strm_at(&cs, 0);             /* until word 64 moves */
    emit_wait(&hold, VA_DATA + 0x100, 0);
    emit_store(&hold, VA_DATA, 1);
    go = strm_at(&cs, 0x200);
    emit_add(&go, VA_DATA + 0x100);
    bad = strm_at(&cs, 0x400);
    emit(&bad, op(200));
    far = strm_at(&cs, 0x600);
    emit_store(&far, 0x7000000000ull, 1);
    v = strm_at(&cs, 0x800);
    emit_store(&v, VA_DATA + 4, 2);

    puts("== csf_wddm: isolation: a lane's fatal error leaves a Vulkan group running");
    c = strm_cmd(&hold, ga, 0, 0);
    CHECK_EQ(csf_wddm_submit_full(&t.w, 1, 0, &vk_a, NULL, &c, 1), 0);
    c = strm_cmd(&bad, 0, 0, 0);
    CHECK_EQ(csf_wddm_submit_full(&t.w, 2, 0, &app, NULL, &c, 1), 0);
    c = strm_cmd(&v, 0, 0, 0);
    CHECK_EQ(csf_wddm_submit_full(&t.w, 3, 1, &dwm, NULL, &c, 1), 0);
    CHECK_EQ(poll_for(&t, 4, 100), 0);
    CHECK_EQ(d[1], 2);                  /* dwm's ran meanwhile */
    CHECK_EQ(t.w.state, CSF_WDDM_UP | CSF_WDDM_HUNG);
    CHECK_EQ(csf_wddm_recover(&t.w, &fence), 0);        /* all behind fence 1 */
    CHECK_EQ(csf_wddm_busy(&t.w), 3);
    CHECK_EQ(csf_wddm_gen(&t.w, &app), 1);
    CHECK_EQ(csf_wddm_gen(&t.w, &vk_a), 0);
    CHECK_EQ(csf_wddm_gen(&t.w, &dwm), 0);
    CHECK_EQ(client_state(&t, &vk_a, ga), 0);
    c = strm_cmd(&go, 0, 0, 0);
    CHECK_EQ(csf_wddm_submit_full(&t.w, 4, 1, &dwm, NULL, &c, 1), 0);
    CHECK_EQ(poll_for(&t, 10, 100), 4);
    CHECK_EQ(d[0], 1);
    CHECK_EQ(t.w.clients_lost, 0);

    puts("== csf_wddm: isolation: a Vulkan group's own error needs no recovery and moves no generation");
    c = strm_cmd(&bad, ga, 2, 0);
    CHECK_EQ(csf_wddm_submit_full(&t.w, 5, 0, &vk_a, NULL, &c, 1), 0);
    CHECK_EQ(poll_for(&t, 4, 100), 5);
    CHECK_EQ(t.w.state, CSF_WDDM_UP);
    CHECK(client_state(&t, &vk_a, ga) & CSF_GROUP_STATE_FATAL_FAULT);
    CHECK_EQ(csf_wddm_gen(&t.w, &vk_a), 0);
    CHECK_EQ(client_make(&t, &vk_a, 3, &x), 0);

    puts("== csf_wddm: isolation: an MMU fault takes every Vulkan group, and says so to their devices only");
    c = strm_cmd(&far, x, 1, 0);
    CHECK_EQ(csf_wddm_submit_full(&t.w, 6, 0, &vk_a, NULL, &c, 1), 0);
    (void)poll_for(&t, 4, 1000);
    CHECK_EQ(t.w.state, CSF_WDDM_UP | CSF_WDDM_HUNG);
    (void)csf_wddm_recover(&t.w, &fence);
    CHECK_EQ(csf_wddm_busy(&t.w), 0);
    CHECK_EQ(t.w.last_completed, 6);
    CHECK_EQ(t.w.state, CSF_WDDM_UP);
    CHECK_EQ(t.w.resets_full, 0);
    CHECK_EQ(t.w.clients_lost, 2);
    CHECK_EQ(csf_wddm_gen(&t.w, &vk_a), 1);     /* once: ga had ended before */
    CHECK_EQ(csf_wddm_gen(&t.w, &vk_b), 1);
    CHECK_EQ(csf_wddm_gen(&t.w, &app), 1);
    CHECK_EQ(csf_wddm_gen(&t.w, &dwm), 0);
    CHECK_EQ(csf_wddm_client_queues(&t.w, &vk_b, gb), 0);
    CHECK(client_state(&t, &vk_a, ga) & CSF_GROUP_STATE_FATAL_FAULT);
    csf_wddm_owner_gone(&t.w, &vk_a);
    CHECK_EQ(client_make(&t, &vk_a, 3, &ga), 0);
    CHECK_EQ(client_make(&t, &vk_b, 3, &gb), 0);

    puts("== csf_wddm: isolation: ResetEngine blames the Vulkan group that hangs; an idle one stays");
    ((volatile u32 *)data.mem.kva)[0x100 / 4] = 0;
    d[1] = 0;
    c = strm_cmd(&hold, ga, 0, 0);
    CHECK_EQ(csf_wddm_submit_full(&t.w, 10, 0, &vk_a, NULL, &c, 1), 0);
    c = strm_cmd(&v, 0, 0, 0);
    CHECK_EQ(csf_wddm_submit_full(&t.w, 11, 1, &dwm, NULL, &c, 1), 0);
    CHECK_EQ(poll_for(&t, 4, 100), 0);
    CHECK_EQ(d[1], 2);
    CHECK_EQ(csf_wddm_reset_engine(&t.w, &aborted), 0);
    CHECK_EQ(aborted, 10);
    CHECK_EQ(csf_wddm_busy(&t.w), 0);
    CHECK_EQ(csf_wddm_gen(&t.w, &vk_a), 1);     /* its device went and came: 0, then this */
    CHECK_EQ(csf_wddm_gen(&t.w, &vk_b), 1);
    CHECK_EQ(csf_wddm_gen(&t.w, &dwm), 0);
    CHECK_EQ(csf_wddm_client_queues(&t.w, &vk_a, ga), 0);
    CHECK_EQ(client_state(&t, &vk_b, gb), 0);
    CHECK_EQ(t.w.clients_lost, 2);
    /* What dxgkrnl sends again: the Vulkan buffer finds nothing, dwm's runs. */
    d[1] = 0;
    c = strm_cmd(&hold, ga, 0, 0);
    c.gen = 1;
    CHECK_EQ(csf_wddm_submit_full(&t.w, 12, 0, &vk_a, NULL, &c, 1), 0);
    c = strm_cmd(&v, 0, 0, 0);
    CHECK_EQ(csf_wddm_submit_full(&t.w, 13, 1, &dwm, NULL, &c, 1), 0);
    c = strm_cmd(&v, gb, 1, 1);
    CHECK_EQ(csf_wddm_submit_full(&t.w, 14, 0, &vk_b, NULL, &c, 1), 0);
    CHECK_EQ(poll_for(&t, 4, 100), 14);
    CHECK_EQ(d[1], 2);

    puts("== csf_wddm: isolation: ResetEngine for a lane's hang ends a busy Vulkan group: nothing runs after it");
    CHECK_EQ(client_make(&t, &vk_a, 3, &ga), 0);
    c = strm_cmd(&hold, 0, 0, 0);
    CHECK_EQ(csf_wddm_submit_full(&t.w, 20, 0, &app, NULL, &c, 1), 0);
    c = strm_cmd(&hold, gb, 0, 0);
    CHECK_EQ(csf_wddm_submit_full(&t.w, 21, 0, &vk_b, NULL, &c, 1), 0);
    CHECK_EQ(poll_for(&t, 4, 100), 0);
    CHECK_EQ(csf_wddm_reset_engine(&t.w, &aborted), 0);
    CHECK_EQ(aborted, 20);
    CHECK_EQ(csf_wddm_gen(&t.w, &app), 2);
    CHECK_EQ(csf_wddm_gen(&t.w, &vk_b), 2);
    CHECK_EQ(csf_wddm_gen(&t.w, &vk_a), 1);
    CHECK_EQ(t.w.clients_lost, 3);
    CHECK_EQ(client_state(&t, &vk_a, ga), 0);
    /* Nothing is on the GPU that Busy (and the clock governor) does not
     * count. */
    for (u32 i = 0; i < CSF_FILE_GROUPS; i++)
        CHECK(!t.w.f.groups[i] || !csf_group_busy(t.w.f.groups[i]));

    puts("== csf_wddm: isolation: a Vulkan group that is not let go fails ResetEngine; the full reset is everyone's");
    c = strm_cmd(&hold, ga, 0, 0);
    CHECK_EQ(csf_wddm_submit_full(&t.w, 30, 0, &vk_a, NULL, &c, 1), 0);
    CHECK_EQ(poll_for(&t, 4, 100), 0);
    t.h.sim.cfg.csg_no_terminate_ack = 1;
    CHECK_EQ(csf_wddm_reset_engine(&t.w, &aborted), -MK_EIO);
    CHECK_EQ(csf_wddm_reset_engine(&t.w, &aborted), -MK_EIO);
    CHECK_EQ(csf_wddm_reset(&t.w), 0);
    t.h.sim.cfg.csg_no_terminate_ack = 0;
    CHECK_EQ(t.w.resets_full, 1);
    CHECK_EQ(t.w.lanes, 2);
    CHECK_EQ(csf_wddm_gen(&t.w, &dwm), 1);
    CHECK_EQ(client_make(&t, &vk_a, 3, &ga), 0);
    /* The same through the worker's recovery, with nothing else wrong. */
    t.h.sim.cfg.csg_no_terminate_ack = 1;
    csf_wddm_owner_gone(&t.w, &vk_a);
    CHECK_EQ(t.w.state, CSF_WDDM_UP | CSF_WDDM_HUNG);
    CHECK_EQ(csf_wddm_recover(&t.w, &fence), 0);
    t.h.sim.cfg.csg_no_terminate_ack = 0;
    CHECK_EQ(t.w.resets_full, 2);
    CHECK_EQ(t.w.state, CSF_WDDM_UP);
    d[1] = 0;
    c = strm_cmd(&v, 0, 0, 0);
    CHECK_EQ(csf_wddm_submit_full(&t.w, 40, 1, &dwm, NULL, &c, 1), 0);
    CHECK_EQ(poll_for(&t, 4, 100), 40);
    CHECK_EQ(d[1], 2);

    puts("== csf_wddm: stop with a Vulkan group's work on the GPU");
    CHECK_EQ(client_make(&t, &vk_a, 3, &ga), 0);
    c = strm_cmd(&hold, ga, 0, 0);
    CHECK_EQ(csf_wddm_submit_full(&t.w, 41, 0, &vk_a, NULL, &c, 1), 0);
    CHECK_EQ(poll_for(&t, 2, 100), 0);
    alloc_free(&t, &cs);
    alloc_free(&t, &data);
    stop(&t);
}

static u8 *slurp(const char *path, usize *size)
{
    FILE *f = fopen(path, "rb");
    u8 *b;
    long n;

    if (!f)
        return NULL;
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    b = malloc((usize)n);
    if (b && fread(b, 1, (usize)n, f) != (usize)n) {
        free(b);
        b = NULL;
    }
    fclose(f);
    *size = (usize)n;
    return b;
}

/* StopDevice ends the core while other threads may be waiting for its lock:
 * dxgkrnl's TDR (reset), VidMm (map, unmap), an escape. What they do once
 * they have it must find nothing to do: a reset there booted the MCU again,
 * with nobody left to stop it before the driver's memory went. */
static void test_after_fini(void)
{
    struct wctx t;
    struct alloc a;
    struct csf_wddm_cmd c = {0};
    struct csf_wddm_probe p;
    u32 fence = 0, aborted = 0;
    int owner;
    u8 b[64] = {0};

    puts("== csf_wddm: after the end nothing starts again");
    CHECK_EQ(start(&t, good_cfg()), 0);
    CHECK_EQ(alloc_map(&t, &a, 0x2000000, 4096), 0);
    c.stream_addr = a.va;
    c.stream_size = 8;
    CHECK_EQ(csf_wddm_submit_owned(&t.w, 1, &owner, &c, 1), 0);
    csf_wddm_fini(&t.w);
    CHECK_EQ(sim_live_allocs(&t.h.sim), 1);         /* the test's own */
    CHECK_EQ(t.h.sim.mcu_status, 0);

    CHECK_EQ(csf_wddm_reset(&t.w), -MK_ENODEV);
    CHECK_EQ(t.h.sim.mcu_status, 0);
    CHECK_EQ(t.w.state, 0);
    CHECK(csf_wddm_reset_engine(&t.w, &aborted) != 0);
    CHECK_EQ(csf_wddm_map(&t.w, 0x3000000, a.mem.pa, 1, 0), -MK_ENODEV);
    CHECK_EQ(t.w.nmaps, 0);
    csf_wddm_unmap(&t.w, a.va);
    CHECK_EQ(csf_wddm_submit_owned(&t.w, 2, &owner, &c, 1), -MK_ENODEV);
    CHECK_EQ(csf_wddm_poll(&t.w, &fence), 0);
    CHECK_EQ(csf_wddm_recover(&t.w, &fence), 0);
    CHECK_EQ(csf_wddm_preempt(&t.w), 0);
    CHECK_EQ(csf_wddm_hang(&t.w), -MK_ENODEV);
    CHECK_EQ(csf_wddm_probe(&t.w, a.va, 1, &p), -MK_ENODEV);
    CHECK(csf_wddm_drm(&t.w, &owner, MALIKM_NR_PANTHOR_DEV_QUERY, b, sizeof(b)) != 0);
    csf_wddm_context_gone(&t.w, &owner);
    csf_wddm_owner_gone(&t.w, &owner);
    csf_wddm_fini(&t.w);
    CHECK_EQ(t.h.sim.mcu_status, 0);
    alloc_free(&t, &a);
    CHECK_EQ(sim_live_allocs(&t.h.sim), 0);
    sim_free_all(&t.h.sim);
}

int main(int argc, char **argv)
{
    const char *path = argc > 1 ? argv[1] : getenv("G610_FW");

    if (!path || !(fw = slurp(path, &fw_size))) {
        fprintf(stderr, "usage: %s path/to/arch10.8/mali_csffw.bin\n", argv[0]);
        return 2;
    }
    test_bringup_and_jobs();
    test_tdr();
    test_back_to_back();
    test_probe();
    test_mmu_fault();
    test_recover();
    test_isolate();
    test_escape();
    test_client_groups();
    test_client_isolate();
    test_after_fini();
    free(fw);
    printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
