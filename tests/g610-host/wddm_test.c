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
/* The firmware's order of the groups: each has a place of its own, the
 * high lane the first, and those with work take turns (panthor's tick). */
static void test_priorities(void)
{
    struct wctx t;
    struct alloc cs, data;
    struct strm s;
    struct csf_wddm_cmd c;
    int owner;
    u32 vk = 0, i, lane_first = 0, client_first = 0, turns;
    volatile u32 *word;

    puts("== csf_wddm: no two groups at one CSG priority; the busy ones of one kind take turns");
    CHECK_EQ(start(&t, good_cfg()), 0);
    t.w.isolate = 1;
    t.w.client_max = CSF_WDDM_CLIENTS;
    CHECK_EQ(csf_wddm_set_lanes(&t.w, 2), 0);
    CHECK_EQ(alloc_map(&t, &cs, VA_STREAM, 0x1000), 0);
    CHECK_EQ(alloc_map(&t, &data, VA_DATA, 0x1000), 0);
    word = data.mem.kva;
    CHECK_EQ(client_make(&t, &owner, 3, &vk), 0);
    turns = t.h.dev.prio_rotations;
    (void)poll_for(&t, 8, 6000);
    CHECK_EQ(t.h.dev.prio_rotations, turns);            /* nobody has work */
    s = strm_at(&cs, 0);
    emit_wait(&s, data.va, 0);
    emit_store(&s, data.va + 0x10, 1);
    c = strm_cmd(&s, 0, 0, 0);
    CHECK_EQ(csf_wddm_submit_owned(&t.w, 1, &owner, &c, 1), 0);
    s = strm_at(&cs, 0x200);
    emit_wait(&s, data.va, 0);
    emit_store(&s, data.va + 0x14, 2);
    c = strm_cmd(&s, vk, 0, 0);
    CHECK_EQ(csf_wddm_submit_owned(&t.w, 2, &owner, &c, 1), 0);
    for (i = 0; i < 20; i++) {
        const struct csf_group *l = t.w.f.groups[t.w.group - 1], *h = t.w.f.groups[t.w.high_group - 1];
        const struct csf_group *g = t.w.f.groups[t.w.clients[0].group - 1];
        u32 lp, hp, gp;

        (void)poll_for(&t, 1, 6000);
        CHECK(l->slot >= 0 && h->slot >= 0 && g->slot >= 0);
        if (l->slot < 0 || h->slot < 0 || g->slot < 0)
            break;
        lp = t.h.sim.csg[l->slot].ep_req >> 28;
        hp = t.h.sim.csg[h->slot].ep_req >> 28;
        gp = t.h.sim.csg[g->slot].ep_req >> 28;
        CHECK_EQ(hp, 15);
        CHECK(lp != gp && lp >= 13 && gp >= 13 && lp < 15 && gp < 15);
        lane_first += lp > gp;
        client_first += gp > lp;
    }
    CHECK(lane_first >= 5 && client_first >= 5);
    word[0] = 1;
    CHECK_EQ(poll_for(&t, 6, 100), 2);
    CHECK_EQ(word[4], 1);
    CHECK_EQ(word[5], 2);
    alloc_free(&t, &cs);
    alloc_free(&t, &data);
    stop(&t);
}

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

/* ---- an address space per process (G610ProcessAs) ---- */

/* The same tests on the shared layout, where every isolation check must
 * fail (`csf-wddm-host fw shared`): what they show is the setting's doing. */
static int shared_layout;

#define PROCS 10

struct proc {
    int dev;                            /* its address is the WDDM device */
    struct alloc cs, data;
    u32 fence;
};

static int proc_start(struct wctx *t, struct sim_cfg c, u32 lanes)
{
    int r = start(t, c);

    if (r)
        return r;
    t->w.isolate = 1;
    t->w.client_max = CSF_WDDM_CLIENTS;
    if (lanes > 1)
        CHECK_EQ(csf_wddm_set_lanes(&t->w, lanes), 0);
    return shared_layout ? 0 : csf_wddm_set_process_as(&t->w);
}

/* Process i: a device, a stream page and a data page, open in it alone. */
static void proc_make(struct wctx *t, struct proc *p, u32 i)
{
    memset(p, 0, sizeof(*p));
    CHECK_EQ(csf_wddm_join(&t->w, &p->dev, p), 0);
    /* Opened before VidMm maps it, and after. */
    CHECK_EQ(csf_wddm_open(&t->w, &p->dev, VA_STREAM + i * 0x10000), 0);
    CHECK_EQ(alloc_map(t, &p->cs, VA_STREAM + i * 0x10000, 0x1000), 0);
    CHECK_EQ(alloc_map(t, &p->data, VA_DATA + i * 0x10000, 0x1000), 0);
    CHECK_EQ(csf_wddm_open(&t->w, &p->dev, p->data.va), 0);
}

static void proc_free(struct wctx *t, struct proc *p)
{
    csf_wddm_forget(&t->w, p->cs.va);
    csf_wddm_forget(&t->w, p->data.va);
    alloc_free(t, &p->cs);
    alloc_free(t, &p->data);
}

/* One DMA buffer of p's that stores v at va. */
static int proc_store(struct wctx *t, struct proc *p, u32 fence, u32 prio, u64 va, u32 v)
{
    struct csf_wddm_cmd c = {0};

    c.stream_addr = p->cs.va;
    c.stream_size = stream_store(&p->cs, va, v);
    c.gen = csf_wddm_gen(&t->w, &p->dev) + 1;
    return csf_wddm_submit_full(&t->w, fence, prio, &p->dev, NULL, &c, 1);
}

static u32 word(const struct proc *p, u32 i)
{
    return ((volatile u32 *)p->data.mem.kva)[i];
}

/* The worker: poll, and recover what ended. The newest fence done. */
static u32 work_for(struct wctx *t, u32 rounds)
{
    u32 f = 0, got = 0;

    for (u32 i = 0; i < rounds; i++) {
        if (csf_wddm_poll(&t->w, &f))
            got = f;
        if ((t->w.state & CSF_WDDM_HUNG) && csf_wddm_recover(&t->w, &f) && (t->w.done_mask & 1))
            got = f;
        t->h.os.wait(&t->h, 100);
    }
    return got;
}

static struct csf_vm *proc_vm(struct wctx *t, const struct proc *p)
{
    for (const struct csf_wddm_owner *o = t->w.owners; o; o = o->next)
        if (o->owner == &p->dev)
            return o->space->vm_id ? csf_vm_get(&t->w.f, o->space->vm_id) : NULL;
    return csf_wddm_vm(&t->w);
}

static void test_process_isolation(void)
{
    struct wctx t;
    struct proc a, b;
    struct alloc surf;
    int b2;
    struct csf_heap_create_args hc;

    puts("== process_as: a process's address does not resolve in another");
    CHECK_EQ(proc_start(&t, good_cfg(), 1), 0);
    proc_make(&t, &a, 0);
    proc_make(&t, &b, 1);
    CHECK_EQ(proc_store(&t, &a, 1, 0, a.data.va, 0xa1), 0);
    CHECK_EQ(proc_store(&t, &b, 2, 0, b.data.va, 0xb1), 0);
    CHECK_EQ(work_for(&t, 6), 2);
    CHECK_EQ(word(&a, 0), 0xa1);
    CHECK_EQ(word(&b, 0), 0xb1);
    CHECK(csf_vm_lookup(&t.h.dev, proc_vm(&t, &a), a.data.va) != 0);
    CHECK_EQ(csf_vm_lookup(&t.h.dev, proc_vm(&t, &b), a.data.va), 0);
    CHECK_EQ(csf_vm_lookup(&t.h.dev, proc_vm(&t, &a), b.data.va), 0);
    CHECK_EQ(proc_store(&t, &b, 3, 0, a.data.va, 0xbad), 0);
    CHECK_EQ(work_for(&t, 6), 3);
    CHECK_EQ(word(&a, 0), 0xa1);                        /* not written */
    CHECK_EQ(csf_wddm_gen(&t.w, &b.dev), 1);            /* it faulted */
    CHECK_EQ(csf_wddm_gen(&t.w, &a.dev), 0);

    puts("== process_as: its rings, sync objects and tiler heaps are its own too");
    memset(&hc, 0, sizeof(hc));
    hc.initial_chunk_count = 1;
    hc.chunk_size = 256 << 10;
    hc.max_chunks = 4;
    hc.target_in_flight = 1;
    CHECK_EQ(csf_wddm_drm(&t.w, &a.dev, MALIKM_NR_PANTHOR_TILER_HEAP_CREATE, (u8 *)&hc, sizeof(hc)), 0);
    CHECK(csf_vm_lookup(&t.h.dev, proc_vm(&t, &a), hc.tiler_heap_ctx_gpu_va) != 0);
    CHECK(csf_vm_lookup(&t.h.dev, proc_vm(&t, &a), hc.tiler_heap_ctx_gpu_va) !=
          csf_vm_lookup(&t.h.dev, proc_vm(&t, &b), hc.tiler_heap_ctx_gpu_va));

    puts("== process_as: a surface both open is in both, at one address; closed, it is gone from one");
    CHECK_EQ(csf_wddm_open(&t.w, &a.dev, VA_DATA + 0x800000), 0);
    CHECK_EQ(alloc_map(&t, &surf, VA_DATA + 0x800000, 0x1000), 0);
    CHECK_EQ(csf_wddm_open(&t.w, &b.dev, surf.va), 0);
    CHECK_EQ(proc_store(&t, &a, 4, 0, surf.va, 5), 0);
    CHECK_EQ(proc_store(&t, &b, 5, 0, surf.va + 4, 6), 0);
    CHECK_EQ(work_for(&t, 6), 5);
    CHECK_EQ(((u32 *)surf.mem.kva)[0], 5);
    CHECK_EQ(((u32 *)surf.mem.kva)[1], 6);
    /* A second device of b's process: open twice, closed once, still there. */
    CHECK_EQ(csf_wddm_join(&t.w, &b2, &b), 0);
    CHECK_EQ(csf_wddm_open(&t.w, &b2, surf.va), 0);
    csf_wddm_close(&t.w, &b2, surf.va);
    CHECK(csf_vm_lookup(&t.h.dev, proc_vm(&t, &b), surf.va) != 0);
    csf_wddm_close(&t.w, &b.dev, surf.va);
    CHECK_EQ(csf_vm_lookup(&t.h.dev, proc_vm(&t, &b), surf.va), 0);
    CHECK(csf_vm_lookup(&t.h.dev, proc_vm(&t, &a), surf.va) != 0);
    csf_wddm_owner_gone(&t.w, &b2);
    CHECK(csf_vm_lookup(&t.h.dev, proc_vm(&t, &b), b.data.va) != 0);

    puts("== process_as: VidMm's unmap reaches every process; the address does not come back by itself");
    CHECK_EQ(csf_wddm_open(&t.w, &b.dev, surf.va), 0);
    csf_wddm_unmap(&t.w, surf.va);
    CHECK_EQ(csf_vm_lookup(&t.h.dev, proc_vm(&t, &a), surf.va), 0);
    CHECK_EQ(csf_vm_lookup(&t.h.dev, proc_vm(&t, &b), surf.va), 0);
    csf_wddm_forget(&t.w, surf.va);
    CHECK_EQ(csf_wddm_map(&t.w, surf.va, surf.mem.pa, 1, 0), 0);    /* another allocation's now */
    CHECK_EQ(csf_vm_lookup(&t.h.dev, proc_vm(&t, &a), surf.va), 0);
    alloc_free(&t, &surf);

    if (!shared_layout) {
        int nobody;
        struct csf_wddm_cmd c = {0};

        puts("== process_as: a device that was not announced runs nothing");
        c.stream_addr = a.cs.va;
        c.stream_size = stream_store(&a.cs, a.data.va, 0xbad);
        CHECK_EQ(csf_wddm_submit_owned(&t.w, 6, &nobody, &c, 1), 0);
        CHECK_EQ(work_for(&t, 2), 6);
        CHECK_EQ(word(&a, 0), 0xa1);
        CHECK_EQ(t.w.space_no_owner, 1);
    }
    csf_wddm_owner_gone(&t.w, &b.dev);
    csf_wddm_owner_gone(&t.w, &a.dev);
    if (!shared_layout)
        CHECK_EQ(t.w.nspaces, 0);
    proc_free(&t, &a);
    proc_free(&t, &b);
    stop(&t);
}

static void test_process_slots(void)
{
    struct wctx t;
    struct proc p[PROCS];
    struct csf_wddm_cmd c;
    struct alloc vkcs;
    struct strm s;
    u32 fence = 0, vk = 0, order_ok = 1;

    puts("== process_as: more processes than address spaces: all run, in order, the idle ones give way");
    CHECK_EQ(proc_start(&t, good_cfg(), 2), 0);
    for (u32 i = 0; i < PROCS; i++)
        proc_make(&t, &p[i], i);
    /* A Vulkan group of process 0, with state in its registers. */
    CHECK_EQ(client_make(&t, &p[0].dev, 3, &vk), 0);
    CHECK_EQ(csf_wddm_open(&t.w, &p[0].dev, VA_STREAM + 0x800000), 0);
    CHECK_EQ(alloc_map(&t, &vkcs, VA_STREAM + 0x800000, 0x1000), 0);
    s = strm_at(&vkcs, 0);
    emit(&s, g610_cs_move48(80, p[0].data.va + 0x40));
    emit(&s, g610_cs_move32(10, 0x77));
    c = strm_cmd(&s, vk, 0, 0);
    CHECK_EQ(csf_wddm_submit_full(&t.w, ++fence, 0, &p[0].dev, NULL, &c, 1), 0);
    CHECK_EQ(work_for(&t, 4), fence);
    for (u32 round = 0; round < 3; round++) {
        u32 first = fence;

        for (u32 i = 0; i < PROCS; i++)
            CHECK_EQ(proc_store(&t, &p[i], ++fence, i == 1, p[i].data.va, 0x100 * round + i), 0);
        for (u32 n = 0; n < 60 && csf_wddm_busy(&t.w); n++) {
            u32 f = work_for(&t, 1);

            if (f && f < first)
                order_ok = 0;
        }
        CHECK_EQ(csf_wddm_busy(&t.w), 0);
        CHECK_EQ(t.w.last_completed, fence);
        for (u32 i = 0; i < PROCS; i++)
            CHECK_EQ(word(&p[i], 0), 0x100 * round + i);
    }
    CHECK(order_ok);
    CHECK_EQ(t.w.state, CSF_WDDM_UP);
    CHECK_EQ(t.h.dev.jobs_failed, 0);
    CHECK_EQ(t.w.resets_group + t.w.resets_full, 0);
    CHECK(t.w.nspaces == PROCS);
    CHECK(t.w.space_evicts >= 6);
    {
        u32 owned = 0;

        for (u32 as = 1; as < 8; as++)
            owned += t.h.dev.as_owner[as] != NULL;
        CHECK_EQ(owned, 7);
    }
    /* The Vulkan group was put off its slot on the way: its registers came back. */
    CHECK(client_state(&t, &p[0].dev, vk) == 0);
    s = strm_at(&vkcs, 0x200);
    emit(&s, g610_cs_store_multiple(10, 80, 1, 0));
    emit(&s, g610_cs_wait(1));
    c = strm_cmd(&s, vk, 0, 0);
    CHECK_EQ(csf_wddm_submit_full(&t.w, ++fence, 0, &p[0].dev, NULL, &c, 1), 0);
    CHECK_EQ(work_for(&t, 10), fence);
    CHECK_EQ(word(&p[0], 0x10), 0x77);

    puts("== process_as: a busy group keeps its slot; what does not fit waits its turn");
    {
        struct strm hold = strm_at(&vkcs, 0x400);

        emit_wait(&hold, p[0].data.va + 0x80, 0);
        emit_store(&hold, p[0].data.va + 0x84, 9);
        c = strm_cmd(&hold, vk, 1, 0);
        CHECK_EQ(csf_wddm_submit_full(&t.w, ++fence, 0, &p[0].dev, NULL, &c, 1), 0);
        for (u32 i = 2; i < PROCS; i++)
            CHECK_EQ(proc_store(&t, &p[i], ++fence, 0, p[i].data.va, 0x900 + i), 0);
        CHECK_EQ(work_for(&t, 40), 0);              /* all behind the one that waits */
        for (u32 i = 2; i < PROCS; i++)
            CHECK_EQ(word(&p[i], 0), 0x900 + i);    /* and all ran */
        ((volatile u32 *)p[0].data.mem.kva)[0x20] = 1;
        CHECK_EQ(work_for(&t, 10), fence);
        CHECK_EQ(word(&p[0], 0x21), 9);
    }
    puts("== process_as: stop with everything open");
    alloc_free(&t, &vkcs);
    for (u32 i = 0; i < PROCS; i++)
        proc_free(&t, &p[i]);
    stop(&t);
}

static void test_process_fault(void)
{
    struct wctx t;
    struct proc a, b;
    struct alloc vkcs;
    struct csf_wddm_cmd c;
    struct strm hold;
    u32 vk = 0, vka = 0;

    puts("== process_as: a fault in one process leaves the others' running work alone");
    CHECK_EQ(proc_start(&t, good_cfg(), 2), 0);
    proc_make(&t, &a, 0);
    proc_make(&t, &b, 1);
    CHECK_EQ(csf_wddm_open(&t.w, &b.dev, VA_STREAM + 0x800000), 0);
    CHECK_EQ(alloc_map(&t, &vkcs, VA_STREAM + 0x800000, 0x1000), 0);
    CHECK_EQ(client_make(&t, &b.dev, 3, &vk), 0);
    CHECK_EQ(client_make(&t, &a.dev, 3, &vka), 0);
    hold = strm_at(&vkcs, 0);
    emit_wait(&hold, b.data.va + 0x80, 0);
    emit_store(&hold, b.data.va + 0x84, 9);
    c = strm_cmd(&hold, vk, 0, 0);
    CHECK_EQ(csf_wddm_submit_full(&t.w, 1, 0, &b.dev, NULL, &c, 1), 0);     /* running */
    CHECK_EQ(proc_store(&t, &a, 2, 0, 0x7000000000ull, 1), 0);              /* nothing there */
    CHECK_EQ(proc_store(&t, &b, 3, 0, b.data.va, 0xb3), 0);                 /* waits its turn */
    CHECK_EQ(proc_store(&t, &b, 4, 1, b.data.va, 0xb3), 0);
    (void)work_for(&t, 10);
    CHECK_EQ(word(&b, 0), 0xb3);
    CHECK_EQ(client_state(&t, &b.dev, vk), 0);
    CHECK_EQ(csf_wddm_client_queues(&t.w, &a.dev, vka), 0);     /* its own went with it */
    CHECK_EQ(csf_wddm_gen(&t.w, &a.dev), 2);                    /* the job, and the group */
    CHECK_EQ(csf_wddm_gen(&t.w, &b.dev), 0);
    CHECK_EQ(csf_wddm_busy(&t.w), 4);                           /* 1 still runs */
    ((volatile u32 *)b.data.mem.kva)[0x20] = 1;
    CHECK_EQ(work_for(&t, 6), 4);
    CHECK_EQ(word(&b, 0x21), 9);
    CHECK_EQ(t.h.dev.mmu_faults, 1);
    CHECK_EQ(t.w.resets_full, 0);
    CHECK_EQ(t.w.state, CSF_WDDM_UP);
    /* The process that faulted goes on, its page tables whole. */
    CHECK_EQ(proc_store(&t, &a, 5, 0, a.data.va, 0xa5), 0);
    CHECK_EQ(work_for(&t, 6), 5);
    CHECK_EQ(word(&a, 0), 0xa5);

    puts("== process_as: a Vulkan group's fault, with no lane on its process");
    CHECK_EQ(client_make(&t, &a.dev, 3, &vka), 0);
    CHECK_EQ(proc_store(&t, &b, 6, 0, b.data.va, 0xb6), 0);
    CHECK_EQ(work_for(&t, 6), 6);
    c.stream_addr = a.cs.va;
    c.stream_size = stream_store(&a.cs, b.data.va, 0xbad);
    c.client = vka;
    c.queue = 0;
    c.gen = csf_wddm_gen(&t.w, &a.dev) + 1;
    c.after_all = 0;
    CHECK_EQ(csf_wddm_submit_full(&t.w, 7, 0, &a.dev, NULL, &c, 1), 0);
    CHECK_EQ(work_for(&t, 6), 7);
    CHECK_EQ(word(&b, 0), 0xb6);
    CHECK_EQ(client_state(&t, &b.dev, vk), 0);
    CHECK_EQ(csf_wddm_gen(&t.w, &b.dev), 0);
    CHECK_EQ(csf_wddm_gen(&t.w, &a.dev), 3);
    CHECK_EQ(t.w.state, CSF_WDDM_UP);
    /* Its lane's idle group ended with it, and is made again. */
    CHECK_EQ(proc_store(&t, &a, 70, 0, a.data.va, 0xa7), 0);
    CHECK_EQ(work_for(&t, 6), 70);
    CHECK_EQ(word(&a, 0), 0xa7);
    CHECK_EQ(csf_wddm_gen(&t.w, &a.dev), 3);

    puts("== process_as: the TDR test's job blames who asked; engine and adapter resets; an MCU reboot");
    {
        u32 aborted = 0, before = csf_wddm_gen(&t.w, &b.dev);

        CHECK_EQ(csf_wddm_hang(&t.w), 0);
        t.w.hang_owner = &a.dev;
        CHECK_EQ(proc_store(&t, &b, 8, 0, b.data.va, 0xb8), 0);
        CHECK_EQ(work_for(&t, 6), 0);
        CHECK_EQ(csf_wddm_reset_engine(&t.w, &aborted), 0);
        CHECK_EQ(csf_wddm_gen(&t.w, &b.dev), before);
        CHECK_EQ(csf_wddm_busy(&t.w), 0);
        CHECK_EQ(proc_store(&t, &b, 9, 0, b.data.va, 0xb9), 0);
        CHECK_EQ(work_for(&t, 6), 9);
        CHECK_EQ(word(&b, 0), 0xb9);
        CHECK_EQ(csf_wddm_hang(&t.w), 0);
        t.h.sim.cfg.csg_no_terminate_ack = 1;
        CHECK_EQ(csf_wddm_reset(&t.w), 0);
        t.h.sim.cfg.csg_no_terminate_ack = 0;
        CHECK_EQ(t.w.resets_full, 1);
        CHECK_EQ(proc_store(&t, &a, 10, 0, a.data.va, 0xaa), 0);
        CHECK_EQ(proc_store(&t, &b, 11, 1, b.data.va, 0xbb), 0);
        CHECK_EQ(work_for(&t, 8), 11);
        CHECK_EQ(word(&a, 0), 0xaa);
        CHECK_EQ(word(&b, 0), 0xbb);
        CHECK_EQ(csf_vm_lookup(&t.h.dev, proc_vm(&t, &b), a.data.va), 0);
    }
    puts("== process_as: the write probe runs as a process that has the address");
    {
        struct csf_wddm_probe o;

        CHECK_EQ(csf_wddm_probe(&t.w, a.data.va + 8, 0x1234, &o), 0);
        (void)work_for(&t, 4);
        CHECK_EQ(csf_wddm_probe_done(&t.w, &o), 1);
        CHECK_EQ(o.control, ~0x1234u);
        CHECK_EQ(word(&a, 2), 0x1234);
        CHECK_EQ(csf_wddm_probe(&t.w, VA_DATA + 0x900000, 1, &o), -MK_EFAULT);
    }
    alloc_free(&t, &vkcs);
    proc_free(&t, &a);
    proc_free(&t, &b);
    stop(&t);
}

static void test_process_exit(void)
{
    struct wctx t;
    struct proc a, b;
    struct alloc hang;
    struct csf_wddm_cmd h = {0};
    struct sim_cfg cfg = good_cfg();
    int a2;
    u32 gen;

    puts("== process_as: a process goes with a job running and one waiting: its fences complete, others run");
    cfg.stall_runs = 1;
    CHECK_EQ(proc_start(&t, cfg, 1), 0);
    proc_make(&t, &a, 0);
    proc_make(&t, &b, 1);
    CHECK_EQ(csf_wddm_open(&t.w, &a.dev, VA_STREAM + 0x800000), 0);
    CHECK_EQ(alloc_map(&t, &hang, VA_STREAM + 0x800000, 0x1000), 0);
    ((u64 *)hang.mem.kva)[0] = op(4);
    h.stream_addr = hang.va;
    h.stream_size = 8;
    CHECK_EQ(csf_wddm_submit_owned(&t.w, 1, &a.dev, &h, 1), 0);
    CHECK_EQ(proc_store(&t, &b, 2, 0, b.data.va, 0xb2), 0);
    CHECK_EQ(proc_store(&t, &a, 3, 0, a.data.va, 0xa3), 0);
    CHECK_EQ(work_for(&t, 4), 0);
    csf_wddm_owner_gone(&t.w, &a.dev);
    /* Its memory goes at once: the sim checks no live AS still maps it. */
    proc_free(&t, &a);
    alloc_free(&t, &hang);
    CHECK_EQ(work_for(&t, 8), 3);
    CHECK_EQ(word(&b, 0), 0xb2);
    CHECK_EQ(csf_wddm_gen(&t.w, &b.dev), 0);
    CHECK_EQ(csf_wddm_busy(&t.w), 0);
    CHECK_EQ(t.w.state, CSF_WDDM_UP);
    CHECK_EQ(t.w.resets_group + t.w.resets_full, 0);
    if (!shared_layout)
        CHECK_EQ(t.w.nspaces, 1);

    puts("== process_as: one device of two goes: the other's queued work runs, the one cut short is told");
    proc_make(&t, &a, 0);
    CHECK_EQ(csf_wddm_join(&t.w, &a2, &a), 0);
    CHECK_EQ(csf_wddm_open(&t.w, &a2, VA_STREAM + 0x800000), 0);
    CHECK_EQ(alloc_map(&t, &hang, VA_STREAM + 0x800000, 0x1000), 0);
    ((u64 *)hang.mem.kva)[0] = op(4);
    gen = csf_wddm_gen(&t.w, &a.dev);
    CHECK_EQ(csf_wddm_submit_owned(&t.w, 10, &a2, &h, 1), 0);
    CHECK_EQ(proc_store(&t, &a, 11, 0, a.data.va, 0xab), 0);
    CHECK_EQ(work_for(&t, 4), 0);
    csf_wddm_owner_gone(&t.w, &a2);
    CHECK_EQ(work_for(&t, 8), 11);
    CHECK_EQ(word(&a, 0), 0xab);
    CHECK_EQ(csf_wddm_gen(&t.w, &a.dev), gen);

    puts("== process_as: the same with the other's job running: it is cut short, and told");
    CHECK_EQ(csf_wddm_join(&t.w, &a2, &a), 0);
    CHECK_EQ(csf_wddm_submit_owned(&t.w, 12, &a.dev, &h, 1), 0);
    CHECK_EQ(csf_wddm_submit_owned(&t.w, 13, &a2, &h, 1), 0);
    CHECK_EQ(proc_store(&t, &a, 14, 0, a.data.va, 0xac), 0);
    CHECK_EQ(work_for(&t, 4), 0);
    csf_wddm_owner_gone(&t.w, &a2);
    CHECK_EQ(work_for(&t, 8), 14);
    CHECK_EQ(csf_wddm_gen(&t.w, &a.dev), gen + 1);

    puts("== process_as: the firmware keeps the group: its memory waits for the MCU's reboot");
    CHECK_EQ(csf_wddm_submit_owned(&t.w, 20, &a.dev, &h, 1), 0);
    CHECK_EQ(work_for(&t, 2), 0);
    t.h.sim.cfg.csg_no_terminate_ack = 1;
    csf_wddm_owner_gone(&t.w, &a.dev);
    CHECK_EQ(t.w.full_next, 1);
    CHECK_EQ(proc_store(&t, &b, 21, 0, b.data.va, 0xb5), 0);
    (void)work_for(&t, 2);
    t.h.sim.cfg.csg_no_terminate_ack = 0;
    CHECK_EQ(t.w.resets_full, 1);
    CHECK_EQ(csf_wddm_busy(&t.w), 0);
    if (!shared_layout)
        CHECK_EQ(t.w.nspaces, 1);
    CHECK_EQ(proc_store(&t, &b, 22, 0, b.data.va, 0xb6), 0);
    CHECK_EQ(work_for(&t, 6), 22);
    CHECK_EQ(word(&b, 0), 0xb6);
    csf_wddm_owner_gone(&t.w, &b.dev);
    alloc_free(&t, &hang);
    proc_free(&t, &a);
    proc_free(&t, &b);
    stop(&t);
}

/* Not only the CSG slots run out: group handles (64) and page tables (128). */
static void test_process_many(void)
{
    enum { MANY = 134 };
    static struct proc p[MANY];
    struct wctx t;
    u32 fence = 0, ran = 0, told = 0, i;

    puts("== process_as: 134 processes: the ones without page tables are told, and hold nobody up");
    CHECK_EQ(proc_start(&t, good_cfg(), 2), 0);
    for (i = 0; i < MANY; i++) {
        proc_make(&t, &p[i], i);
        CHECK_EQ(proc_store(&t, &p[i], ++fence, 0, p[i].data.va, 0x500 + i), 0);
        CHECK_EQ(proc_store(&t, &p[i], ++fence, 1, p[i].data.va + 4, 0x700 + i), 0);
        (void)work_for(&t, 12);
        CHECK_EQ(t.w.last_completed, fence);
    }
    for (i = 0; i < MANY; i++) {
        int ok = word(&p[i], 0) == 0x500 + i && word(&p[i], 1) == 0x700 + i;

        ran += ok;
        told += csf_wddm_gen(&t.w, &p[i].dev) != 0;
        CHECK(ok || (!word(&p[i], 0) && !word(&p[i], 1) && csf_wddm_gen(&t.w, &p[i].dev)));
    }
    CHECK_EQ(ran, CSF_FILE_VMS - 1);        /* the backend's own is one */
    CHECK_EQ(told, MANY - ran);
    CHECK_EQ(t.w.resets_group + t.w.resets_full, 0);
    CHECK_EQ(t.w.state, CSF_WDDM_UP);

    puts("== process_as: one goes, and the next has its place; one with many allocations");
    csf_wddm_owner_gone(&t.w, &p[3].dev);
    for (i = 0; i < 200; i++)
        CHECK_EQ(csf_wddm_open(&t.w, &p[MANY - 1].dev, VA_DATA + 0x2000000 - i * 0x1000), 0);
    CHECK_EQ(proc_store(&t, &p[MANY - 1], ++fence, 0, p[MANY - 1].data.va, 7), 0);
    CHECK_EQ(work_for(&t, 12), fence);
    CHECK_EQ(word(&p[MANY - 1], 0), 7);
    for (i = 0; i < MANY; i++)
        proc_free(&t, &p[i]);
    stop(&t);
}

/* The firmware does not answer the SUSPEND of an eviction. */
static void test_process_evict_fails(void)
{
    struct wctx t;
    struct proc p[PROCS];
    u32 fence = 0, i;

    puts("== process_as: an idle group that will not suspend is terminated; its process goes on");
    CHECK_EQ(proc_start(&t, good_cfg(), 1), 0);
    for (i = 0; i < PROCS; i++)
        proc_make(&t, &p[i], i);
    t.h.sim.cfg.csg_no_suspend_ack = 1;
    for (i = 0; i < 2 * PROCS; i++) {
        CHECK_EQ(proc_store(&t, &p[i % PROCS], ++fence, 0, p[i % PROCS].data.va, 0x300 + i), 0);
        CHECK_EQ(work_for(&t, 12), fence);
        CHECK_EQ(word(&p[i % PROCS], 0), 0x300 + i);
    }
    CHECK_EQ(t.w.resets_full, 0);
    for (i = 0; i < PROCS; i++)
        CHECK_EQ(csf_wddm_gen(&t.w, &p[i].dev), 0);     /* a lane keeps nothing between jobs */

    puts("== process_as: nor terminate: the MCU is rebooted, and every process goes on");
    t.h.sim.cfg.csg_no_terminate_ack = 1;
    for (i = 0; i < PROCS && !t.w.resets_full; i++) {
        CHECK_EQ(proc_store(&t, &p[i], ++fence, 0, p[i].data.va, 0x400 + i), 0);
        (void)work_for(&t, 4);
    }
    CHECK_EQ(t.w.resets_full, 1);
    t.h.sim.cfg.csg_no_terminate_ack = t.h.sim.cfg.csg_no_suspend_ack = 0;
    (void)work_for(&t, 8);
    for (i = 0; i < PROCS; i++) {
        CHECK_EQ(proc_store(&t, &p[i], ++fence, 0, p[i].data.va, 0x600 + i), 0);
        CHECK_EQ(work_for(&t, 12), fence);
        CHECK_EQ(word(&p[i], 0), 0x600 + i);
    }
    CHECK_EQ(t.w.state, CSF_WDDM_UP);
    for (i = 0; i < PROCS; i++)
        proc_free(&t, &p[i]);
    stop(&t);
}

/* One DMA buffer of p's on a node (G610Csg 3), or its hung one. */
static int proc_node(struct wctx *t, struct proc *p, u32 fence, u32 node, const struct alloc *hang, u32 v)
{
    struct csf_wddm_cmd c = {0};

    c.stream_addr = hang ? hang->va : p->cs.va;
    c.stream_size = hang ? 8 : stream_store(&p->cs, p->data.va, v);
    c.gen = csf_wddm_gen(&t->w, &p->dev) + 1;
    return csf_wddm_submit_node(&t->w, fence, node, node, &p->dev, NULL, &c, 1);
}

/* A job of p's that never ends (cfg.stall_runs). */
static void hang_make(struct wctx *t, struct proc *p, struct alloc *hang)
{
    CHECK_EQ(csf_wddm_open(&t->w, &p->dev, VA_STREAM + 0x800000), 0);
    CHECK_EQ(alloc_map(t, hang, VA_STREAM + 0x800000, 0x1000), 0);
    ((u64 *)hang->mem.kva)[0] = op(4);
}

/* The compositor's reads, and pages that change hands: the sim says it
 * when a TLB entry outlives its mapping, a page goes back with dirty cache
 * lines, or an address space is given on without a flush. */
static void test_process_pages(void)
{
    struct wctx t;
    struct proc p[PROCS];
    struct alloc surf, blit, old;
    struct strm s;
    struct csf_wddm_cmd c;
    u32 fence = 0, i, round;
    u64 va = VA_DATA + 0x800000;

    puts("== process_as: dwm (the high lane) reads a program's surface while it has it open, not after");
    CHECK_EQ(proc_start(&t, good_cfg(), 2), 0);
    for (i = 0; i < PROCS; i++)
        proc_make(&t, &p[i], i);
    CHECK_EQ(csf_wddm_open(&t.w, &p[0].dev, va), 0);
    CHECK_EQ(alloc_map(&t, &surf, va, 0x1000), 0);
    CHECK_EQ(csf_wddm_open(&t.w, &p[1].dev, va), 0);
    CHECK_EQ(csf_wddm_open(&t.w, &p[1].dev, VA_STREAM + 0x800000), 0);
    CHECK_EQ(alloc_map(&t, &blit, VA_STREAM + 0x800000, 0x1000), 0);
    s = strm_at(&blit, 0);
    emit_copy(&s, va, p[1].data.va);
    c = strm_cmd(&s, 0, 0, 0);
    for (round = 0; round < 3; round++) {
        CHECK_EQ(proc_store(&t, &p[0], ++fence, 0, va, 0x50 + round), 0);
        CHECK_EQ(work_for(&t, 4), fence);
        CHECK_EQ(csf_wddm_submit_full(&t.w, ++fence, 1, &p[1].dev, NULL, &c, 1), 0);
        CHECK_EQ(work_for(&t, 4), fence);
        CHECK_EQ(word(&p[1], 0), 0x50 + round);
    }
    /* The program closes it (it exits): dwm still has it for a last frame. */
    csf_wddm_close(&t.w, &p[0].dev, va);
    CHECK_EQ(csf_wddm_submit_full(&t.w, ++fence, 1, &p[1].dev, NULL, &c, 1), 0);
    CHECK_EQ(work_for(&t, 4), fence);
    CHECK_EQ(csf_wddm_gen(&t.w, &p[1].dev), 0);
    CHECK_EQ(csf_wddm_open(&t.w, &p[0].dev, va), 0);

    puts("== process_as: VidMm moves a surface: both processes' next jobs reach the new pages");
    for (round = 0; round < 3; round++) {
        old = surf;
        csf_wddm_unmap(&t.w, va);
        /* The GPU may not write the old pages any more: they go at once. */
        t.h.os.mem_free(&t.h, &old.mem);
        CHECK_EQ(alloc_map(&t, &surf, va, 0x1000), 0);
        CHECK_EQ(proc_store(&t, &p[0], ++fence, 0, va, 0x60 + round), 0);
        CHECK_EQ(work_for(&t, 4), fence);
        CHECK_EQ(*(volatile u32 *)surf.mem.kva, 0x60 + round);
        CHECK_EQ(csf_wddm_submit_full(&t.w, ++fence, 1, &p[1].dev, NULL, &c, 1), 0);
        CHECK_EQ(work_for(&t, 4), fence);
        CHECK_EQ(word(&p[1], 0), 0x60 + round);
        /* The rest take the slots and address spaces: next round these two
         * come back from an eviction, with other pages at the address. */
        for (i = 2; i < PROCS; i++) {
            CHECK_EQ(proc_store(&t, &p[i], ++fence, i & 1, p[i].data.va, 0x70 + i), 0);
            CHECK_EQ(work_for(&t, 8), fence);
            CHECK_EQ(word(&p[i], 0), 0x70 + i);
        }
        CHECK(proc_vm(&t, &p[0])->as < 0);
    }
    CHECK(t.w.space_evicts > 0);
    CHECK_EQ(t.h.dev.mmu_faults, 0);

    puts("== process_as: closed there, dwm's read of it is dwm's own fault");
    csf_wddm_close(&t.w, &p[1].dev, va);
    CHECK_EQ(csf_wddm_submit_full(&t.w, ++fence, 1, &p[1].dev, NULL, &c, 1), 0);
    CHECK_EQ(work_for(&t, 6), fence);
    CHECK_EQ(csf_wddm_gen(&t.w, &p[1].dev), 1);
    CHECK_EQ(csf_wddm_gen(&t.w, &p[0].dev), 0);
    CHECK_EQ(t.h.dev.last_mmu_tag, (u64)(uintptr_t)&p[1]);
    CHECK_EQ(t.h.dev.last_mmu_addr, va);
    CHECK_EQ(t.w.resets_full, 0);
    CHECK_EQ(t.w.state, CSF_WDDM_UP);
    alloc_free(&t, &blit);
    alloc_free(&t, &surf);
    for (i = 0; i < PROCS; i++)
        proc_free(&t, &p[i]);
    stop(&t);
}

/* Two processes fault before anybody looks: each is told of its own. */
static void test_process_fault_names(void)
{
    struct wctx t;
    struct proc a, b, d;
    u32 round;
    u64 v = 0;

    puts("== process_as: two faults at once: each process's address and id, a third goes on");
    CHECK_EQ(proc_start(&t, good_cfg(), 2), 0);
    proc_make(&t, &a, 0);
    proc_make(&t, &b, 1);
    proc_make(&t, &d, 2);
    for (round = 1; round < 4; round++) {
        struct proc *n = round & 1 ? &a : &b, *h = round & 1 ? &b : &a;
        struct csf_vm *vn, *vh;

        CHECK_EQ(proc_store(&t, n, round * 10, 0, 0x7000000000ull + round * 0x1000, 1), 0);
        CHECK_EQ(proc_store(&t, h, round * 10 + 1, 1, 0x6000000000ull + round * 0x1000, 1), 0);
        CHECK_EQ(proc_store(&t, &d, round * 10 + 2, 0, d.data.va, 0xd0 + round), 0);
        vn = proc_vm(&t, n);
        vh = proc_vm(&t, h);
        CHECK(vn->as > 0 && vh->as > 0 && vn->as != vh->as);
        if (vn->as > 0 && vh->as > 0) {
            /* csf_service goes through them from the lowest. */
            struct proc *last = vh->as > vn->as ? h : n;
            u64 at = last == h ? 0x6000000000ull : 0x7000000000ull;

            CHECK_EQ(work_for(&t, 8), round * 10 + 2);
            CHECK_EQ(t.h.dev.last_mmu_tag, (u64)(uintptr_t)last);
            CHECK_EQ(t.h.dev.last_mmu_addr, at + round * 0x1000);
            CHECK(log_get("CsfMmuFaultPid", &v) && v == (u64)(uintptr_t)last);
            CHECK(log_get("CsfMmuFaultAddressHi", &v) && v == at >> 32);
        }
        CHECK_EQ(t.h.dev.mmu_faults, 2 * round);
        CHECK_EQ(csf_wddm_gen(&t.w, &a.dev), round);
        CHECK_EQ(csf_wddm_gen(&t.w, &b.dev), round);
        CHECK_EQ(csf_wddm_gen(&t.w, &d.dev), 0);
        CHECK_EQ(word(&d, 0), 0xd0 + round);
    }
    CHECK_EQ(t.w.resets_full, 0);
    CHECK_EQ(t.w.state, CSF_WDDM_UP);
    proc_free(&t, &a);
    proc_free(&t, &b);
    proc_free(&t, &d);
    stop(&t);
}

/* An address space (what 0), or a cache flush (1), that does not finish
 * while a page is taken out: the MCU is rebooted before another process
 * can have the address space, and everybody goes on. */
static void test_process_mmu_stuck(int what)
{
    struct wctx t;
    struct proc a, b;
    u32 fence = 0;

    puts(what ? "== process_as: a cache flush that never ends" : "== process_as: an address space that never answers");
    CHECK_EQ(proc_start(&t, good_cfg(), 2), 0);
    proc_make(&t, &a, 0);
    proc_make(&t, &b, 1);
    CHECK_EQ(proc_store(&t, &a, ++fence, 0, a.data.va, 1), 0);
    CHECK_EQ(proc_store(&t, &b, ++fence, 1, b.data.va, 2), 0);
    CHECK_EQ(work_for(&t, 6), fence);
    if (what)
        t.h.sim.cfg.gpu_flush_never = 1;
    else
        t.h.sim.cfg.as_stuck = 1u << proc_vm(&t, &a)->as;
    csf_wddm_unmap(&t.w, a.data.va);
    CHECK_EQ(t.h.dev.mmu_failed, 1);
    CHECK_EQ(proc_store(&t, &b, ++fence, 0, b.data.va, 3), 0);
    (void)work_for(&t, 6);
    CHECK_EQ(t.w.space_reboots, 1);
    CHECK_EQ(t.w.resets_full, 1);
    CHECK_EQ(t.h.dev.mmu_failed, 0);
    CHECK_EQ(csf_wddm_busy(&t.w), 0);
    CHECK_EQ(t.w.last_completed, fence);
    CHECK_EQ(t.w.state, CSF_WDDM_UP);
    CHECK_EQ(csf_wddm_map(&t.w, a.data.va, a.data.mem.pa, 1, 0), 0);
    CHECK_EQ(proc_store(&t, &a, ++fence, 0, a.data.va, 4), 0);
    CHECK_EQ(proc_store(&t, &b, ++fence, 1, b.data.va, 5), 0);
    CHECK_EQ(work_for(&t, 6), fence);
    CHECK_EQ(word(&a, 0), 4);
    CHECK_EQ(word(&b, 0), 5);
    CHECK_EQ(t.w.resets_full, 1);
    proc_free(&t, &a);
    proc_free(&t, &b);
    stop(&t);
}

/* Isolation with two lanes (G610Csg 1) and with two nodes (3): what a
 * reset of one engine, one node and the adapter leaves the others. */
static void test_process_resets(u32 nodes)
{
    struct wctx t;
    struct proc p[PROCS];
    struct alloc hang;
    struct sim_cfg cfg = good_cfg();
    u32 fence = 0, desk = 100, aborted = 0, i, vk = 0;

    printf("== process_as: engine and adapter resets with two lanes, %u node%s, %u processes\n", nodes,
           nodes > 1 ? "s" : "", PROCS);
    cfg.stall_runs = 1;
    CHECK_EQ(proc_start(&t, cfg, 2), 0);
    if (nodes > 1)
        CHECK_EQ(csf_wddm_set_nodes(&t.w, 2), 0);
    for (i = 0; i < PROCS; i++)
        proc_make(&t, &p[i], i);
    hang_make(&t, &p[0], &hang);
    CHECK_EQ(client_make(&t, &p[3].dev, 3, &vk), 0);    /* idle all along */
    for (i = 0; i < PROCS; i++) {
        CHECK_EQ(proc_node(&t, &p[i], ++fence, 0, NULL, 0x10 + i), 0);
        CHECK_EQ(work_for(&t, 8), fence);
        CHECK_EQ(word(&p[i], 0), 0x10 + i);
    }
    /* 0 hangs on the normal lane, 2 waits behind it, 1 (dwm) goes on. */
    CHECK_EQ(proc_node(&t, &p[0], ++fence, 0, &hang, 0), 0);
    CHECK_EQ(proc_node(&t, &p[2], ++fence, 0, NULL, 0x22), 0);
    if (nodes > 1)
        CHECK_EQ(proc_node(&t, &p[1], ++desk, 1, NULL, 0x21), 0);
    else
        CHECK_EQ(proc_store(&t, &p[1], ++fence, 1, p[1].data.va, 0x21), 0);
    (void)work_for(&t, 6);
    CHECK_EQ(word(&p[1], 0), 0x21);
    CHECK_EQ(word(&p[2], 0), 0x12);
    if (nodes > 1) {
        CHECK_EQ(t.w.node_completed[1], desk);
        CHECK_EQ(csf_wddm_reset_engine_node(&t.w, 0, &aborted), 0);
        CHECK_EQ(aborted, fence - 1);
    } else {
        CHECK_EQ(csf_wddm_reset_engine(&t.w, &aborted), 0);
        CHECK_EQ(aborted, fence - 2);
    }
    CHECK_EQ(csf_wddm_busy(&t.w), 0);
    CHECK_EQ(csf_wddm_gen(&t.w, &p[0].dev), 1);
    for (i = 1; i < PROCS; i++)
        CHECK_EQ(csf_wddm_gen(&t.w, &p[i].dev), 0);
    CHECK_EQ(t.w.resets_full, 0);
    /* dxgkrnl submits the others again; the one that hung starts again. */
    for (i = 0; i < PROCS; i++) {
        CHECK_EQ(proc_node(&t, &p[i], ++fence, 0, NULL, 0x30 + i), 0);
        CHECK_EQ(work_for(&t, 8), fence);
        CHECK_EQ(word(&p[i], 0), 0x30 + i);
    }
    if (nodes > 1) {
        CHECK_EQ(proc_node(&t, &p[1], ++desk, 1, NULL, 0x31), 0);
        (void)work_for(&t, 8);
        CHECK_EQ(t.w.node_completed[1], desk);
    }
    CHECK_EQ(client_state(&t, &p[3].dev, vk), 0);

    /* The adapter: every group of every process, the firmware kept. */
    CHECK_EQ(proc_node(&t, &p[0], ++fence, 0, &hang, 0), 0);
    CHECK_EQ(proc_node(&t, &p[4], ++fence, 0, NULL, 0x44), 0);
    CHECK_EQ(work_for(&t, 4), 0);
    CHECK_EQ(csf_wddm_reset(&t.w), 0);
    CHECK_EQ(t.w.resets_full, 0);
    CHECK_EQ(csf_wddm_busy(&t.w), 0);
    CHECK_EQ(csf_wddm_client_queues(&t.w, &p[3].dev, vk), 0);
    for (i = 0; i < PROCS; i++) {
        CHECK(csf_wddm_gen(&t.w, &p[i].dev) != 0);
        CHECK_EQ(proc_node(&t, &p[i], ++fence, 0, NULL, 0x50 + i), 0);
        CHECK_EQ(work_for(&t, 8), fence);
        CHECK_EQ(word(&p[i], 0), 0x50 + i);
    }
    CHECK_EQ(t.w.nspaces, PROCS);
    CHECK_EQ(t.w.state, CSF_WDDM_UP);
    alloc_free(&t, &hang);
    for (i = 0; i < PROCS; i++)
        proc_free(&t, &p[i]);
    stop(&t);
}

/* As much as can be busy at once: four programs with Vulkan work that waits
 * on the GPU, and two lanes going through the rest. Then a program that
 * goes in the middle of all it has. */
static void test_process_busy(void)
{
    struct wctx t;
    struct proc p[PROCS];
    struct alloc vkcs[CSF_WDDM_CLIENTS], hang;
    struct sim_cfg cfg = good_cfg();
    u32 vk[CSF_WDDM_CLIENTS], i, round, fence = 0, last;
    struct strm s;
    struct csf_wddm_cmd c;

    puts("== process_as: four Vulkan programs busy: the lanes still go round all the others");
    cfg.stall_runs = 1;
    CHECK_EQ(proc_start(&t, cfg, 2), 0);
    for (i = 0; i < PROCS; i++)
        proc_make(&t, &p[i], i);
    for (i = 0; i < CSF_WDDM_CLIENTS; i++) {
        u64 va = VA_STREAM + 0x900000 + i * 0x10000;

        CHECK_EQ(client_make(&t, &p[i].dev, 3, &vk[i]), 0);
        CHECK_EQ(csf_wddm_open(&t.w, &p[i].dev, va), 0);
        CHECK_EQ(alloc_map(&t, &vkcs[i], va, 0x1000), 0);
        s = strm_at(&vkcs[i], 0);
        emit_wait(&s, p[i].data.va + 0x80, 0);
        emit_store(&s, p[i].data.va + 0x84, 0x90 + i);
        c = strm_cmd(&s, vk[i], 0, 0);
        CHECK_EQ(csf_wddm_submit_full(&t.w, ++fence, 0, &p[i].dev, NULL, &c, 1), 0);
    }
    for (round = 0; round < 4; round++) {
        for (i = 4; i < PROCS; i++)
            CHECK_EQ(proc_store(&t, &p[i], ++fence, i == 4, p[i].data.va, 0x100 * round + i), 0);
        (void)work_for(&t, 40);
        for (i = 4; i < PROCS; i++)
            CHECK_EQ(word(&p[i], 0), 0x100 * round + i);
    }
    CHECK(t.w.space_evicts > 0);
    for (i = 0; i < CSF_WDDM_CLIENTS; i++) {
        CHECK_EQ(client_state(&t, &p[i].dev, vk[i]), 0);
        CHECK_EQ(word(&p[i], 0x21), 0);
    }

    puts("== process_as: one of them is killed with Vulkan work running, a job hung and one waiting");
    hang_make(&t, &p[1], &hang);
    CHECK_EQ(proc_node(&t, &p[1], ++fence, 0, &hang, 0), 0);
    CHECK_EQ(proc_store(&t, &p[4], ++fence, 0, p[4].data.va, 0x444), 0);
    CHECK_EQ(proc_store(&t, &p[1], ++fence, 0, p[1].data.va, 0x111), 0);
    last = ++fence;
    CHECK_EQ(proc_store(&t, &p[5], last, 1, p[5].data.va, 0x555), 0);
    (void)work_for(&t, 6);
    CHECK_EQ(word(&p[4], 0), 0x304);
    csf_wddm_owner_gone(&t.w, &p[1].dev);
    alloc_free(&t, &hang);
    alloc_free(&t, &vkcs[1]);
    proc_free(&t, &p[1]);
    (void)work_for(&t, 10);
    CHECK_EQ(word(&p[4], 0), 0x444);
    CHECK_EQ(word(&p[5], 0), 0x555);
    CHECK_EQ(t.w.nspaces, PROCS - 1);
    for (i = 0; i < CSF_WDDM_CLIENTS; i++) {
        if (i == 1)
            continue;
        CHECK_EQ(client_state(&t, &p[i].dev, vk[i]), 0);
        ((volatile u32 *)p[i].data.mem.kva)[0x20] = 1;
    }
    CHECK_EQ(work_for(&t, 10), last);
    for (i = 0; i < PROCS; i++)
        if (i != 1) {
            CHECK_EQ(csf_wddm_gen(&t.w, &p[i].dev), 0);
            if (i < CSF_WDDM_CLIENTS)
                CHECK_EQ(word(&p[i], 0x21), 0x90 + i);
        }
    CHECK_EQ(csf_wddm_busy(&t.w), 0);
    CHECK_EQ(t.w.resets_group + t.w.resets_full, 0);
    CHECK_EQ(t.w.state, CSF_WDDM_UP);

    puts("== process_as: a device of a new process at the address of one that went");
    proc_make(&t, &p[1], 1);
    CHECK_EQ(csf_wddm_gen(&t.w, &p[1].dev), 0);
    CHECK_EQ(proc_store(&t, &p[1], ++fence, 0, p[1].data.va, 0x1b), 0);
    CHECK_EQ(work_for(&t, 10), fence);
    CHECK_EQ(word(&p[1], 0), 0x1b);
    for (i = 0; i < CSF_WDDM_CLIENTS; i++)
        if (i != 1)
            alloc_free(&t, &vkcs[i]);
    for (i = 0; i < PROCS; i++)
        proc_free(&t, &p[i]);
    stop(&t);
}

/* ---------------------------------------------------------------- */
/* CsfSkipState: a render's state stream left out when the queue has it */
/* ---------------------------------------------------------------- */

#define VA_STATE        0x2200000ull        /* an allocation of state streams only */

/* The shim's prologue (malikm_panthor.c ptw_prologue): MOVE48 r72, HEAP_SET. */
static struct csf_wddm_cmd state_stream(struct alloc *a, u32 off, u64 heap)
{
    u64 *s = (u64 *)((u8 *)a->mem.kva + off);
    struct csf_wddm_cmd c = {0};

    s[0] = g610_cs_move48(72, heap);
    s[1] = op(48) | 72ull << 40;
    c.stream_addr = a->va + off;
    c.stream_size = 16;
    c.state = 1;
    return c;
}

/* A render: one HEAP_OPERATION (vt_start) on the heap the queue has, WAIT.
 * With heap, as a context's first stream: HEAP_SET of its own before it. */
static struct csf_wddm_cmd render_stream(struct alloc *a, u32 off, u64 heap)
{
    u64 *s = (u64 *)((u8 *)a->mem.kva + off);
    struct csf_wddm_cmd c = {0};
    u32 n = 0;

    if (heap) {
        s[n++] = g610_cs_move48(72, heap);
        s[n++] = op(48) | 72ull << 40;
    }
    s[n++] = op(49);
    s[n++] = g610_cs_wait(1);
    c.stream_addr = a->va + off;
    c.stream_size = n * 8;
    return c;
}

static u32 heap_ops_on(struct wctx *t, u64 heap)
{
    for (u32 i = 0; i < t->h.sim.nheaps; i++)
        if (t->h.sim.heaps[i].ctx == heap)
            return t->h.sim.heaps[i].vt_start;
    return 0;
}

static struct sim_cs *lane_cs(struct wctx *t, u32 handle)
{
    return &t->h.sim.csg[t->w.f.groups[handle - 1]->slot].cs[0];
}

/* One DMA buffer of dev: its state stream, then its render. Polled. */
static u32 render(struct wctx *t, u32 fence, const void *dev, u32 prio, struct csf_wddm_cmd st,
                  struct csf_wddm_cmd r)
{
    struct csf_wddm_cmd two[2] = {st, r};

    CHECK_EQ(csf_wddm_submit_full(&t->w, fence, prio, dev, dev, two, 2), 0);
    return poll_for(t, 4, 100);
}

static void test_skip_state(void)
{
    const u64 HA = 0x7000000100ull, HB = 0x7000000200ull, HC = 0x7000000300ull, HD = 0x7000000400ull;
    struct wctx t;
    struct alloc cs, st;
    struct csf_wddm_cmd sa, sb, sd, r, first;
    int dev_a, dev_b, dev_d;
    u32 f = 0, flushes;

    puts("== CsfSkipState 0, the default: every state stream runs, marked or not");
    CHECK_EQ(start(&t, good_cfg()), 0);
    CHECK_EQ(t.w.skip_state, 0);
    CHECK_EQ(alloc_map(&t, &cs, VA_STREAM, 0x10000), 0);
    CHECK_EQ(alloc_map(&t, &st, VA_STATE, 0x1000), 0);
    sa = state_stream(&st, 0x000, HA);
    sb = state_stream(&st, 0x100, HB);
    sd = state_stream(&st, 0x200, HD);
    r = render_stream(&cs, 0x000, 0);
    first = render_stream(&cs, 0x100, HC);
    CHECK_EQ(render(&t, ++f, &dev_a, 0, sa, r), f);
    CHECK_EQ(render(&t, ++f, &dev_a, 0, sa, r), f);
    CHECK_EQ(t.w.jobs, 4);
    CHECK_EQ(t.w.state_skipped, 0);
    CHECK_EQ(t.w.state_run, 0);
    CHECK_EQ(heap_ops_on(&t, HA), 2);
    CHECK_EQ(lane_cs(&t, t.w.group)->flushes, 4);       /* a start flush for each job */
    /* What a queue last ran is kept whatever the setting says; another
     * context's render here, so that the first one below finds another's. */
    CHECK_EQ(render(&t, ++f, &dev_b, 0, sb, r), f);
    CHECK_EQ(heap_ops_on(&t, HB), 1);
    flushes = lane_cs(&t, t.w.group)->flushes;
    CHECK_EQ(flushes, 6);

    puts("== CsfSkipState 1: the same context twice in a row: the second state stream is left out");
    t.w.skip_state = 1;
    CHECK_EQ(render(&t, ++f, &dev_a, 0, sa, r), f);     /* the queue knew of none: run, and remembered */
    CHECK_EQ(t.w.jobs, 8);
    CHECK_EQ(t.w.state_run, 1);
    CHECK_EQ(render(&t, ++f, &dev_a, 0, sa, r), f);
    CHECK_EQ(render(&t, ++f, &dev_a, 0, sa, r), f);
    CHECK_EQ(t.w.jobs, 10);                              /* one job a render */
    CHECK_EQ(t.w.state_skipped, 2);
    CHECK_EQ(lane_cs(&t, t.w.group)->flushes, flushes + 4);
    CHECK_EQ(lane_cs(&t, t.w.group)->heap_ctx, HA);
    CHECK_EQ(heap_ops_on(&t, HA), 5);                   /* every render on its own heap */

    puts("== CsfSkipState 1: another context's render between: both state streams run");
    CHECK_EQ(render(&t, ++f, &dev_b, 0, sb, r), f);
    CHECK_EQ(lane_cs(&t, t.w.group)->heap_ctx, HB);
    CHECK_EQ(heap_ops_on(&t, HB), 2);
    CHECK_EQ(render(&t, ++f, &dev_a, 0, sa, r), f);
    CHECK_EQ(t.w.jobs, 14);
    CHECK_EQ(t.w.state_skipped, 2);
    CHECK_EQ(heap_ops_on(&t, HA), 6);
    CHECK_EQ(heap_ops_on(&t, HB), 2);
    /* The same stream from another device is another's (an address space
     * per process could have another stream there). */
    CHECK_EQ(render(&t, ++f, &dev_b, 0, sa, r), f);
    CHECK_EQ(t.w.jobs, 16);
    CHECK_EQ(render(&t, ++f, &dev_a, 0, sa, r), f);
    CHECK_EQ(t.w.jobs, 18);
    CHECK_EQ(t.w.state_skipped, 2);

    puts("== CsfSkipState 1: a render with no state stream first (a context's first) forgets the queue's");
    CHECK_EQ(csf_wddm_submit_owned(&t.w, ++f, &dev_a, &first, 1), 0);  /* sets HC itself */
    CHECK_EQ(poll_for(&t, 4, 100), f);
    CHECK_EQ(lane_cs(&t, t.w.group)->heap_ctx, HC);
    CHECK_EQ(heap_ops_on(&t, HC), 1);
    CHECK_EQ(render(&t, ++f, &dev_a, 0, sa, r), f);     /* not left out: HA again */
    CHECK_EQ(t.w.jobs, 21);
    CHECK_EQ(heap_ops_on(&t, HA), 9);
    CHECK_EQ(heap_ops_on(&t, HC), 1);
    /* A mark on a stream that is not the first is not a state stream's. */
    {
        struct csf_wddm_cmd two[2] = {r, sb};

        CHECK_EQ(csf_wddm_submit_owned(&t.w, ++f, &dev_a, two, 2), 0);
        CHECK_EQ(poll_for(&t, 4, 100), f);
        CHECK_EQ(t.w.jobs, 23);
        CHECK_EQ(lane_cs(&t, t.w.group)->heap_ctx, HB);
        CHECK_EQ(render(&t, ++f, &dev_a, 0, sa, r), f);
        CHECK_EQ(t.w.jobs, 25);
        CHECK_EQ(lane_cs(&t, t.w.group)->heap_ctx, HA);
    }
    CHECK_EQ(t.w.state_skipped, 2);

    puts("== CsfSkipState 1: a state stream alone, when the queue has it: no job, its fence with the one before");
    CHECK_EQ(csf_wddm_submit_owned(&t.w, ++f, &dev_a, &sa, 1), 0);
    CHECK_EQ(poll_for(&t, 4, 100), f);
    CHECK_EQ(t.w.jobs, 25);
    CHECK_EQ(t.w.state_skipped, 3);
    CHECK_EQ(render(&t, ++f, &dev_a, 0, sa, r), f);
    CHECK_EQ(t.w.jobs, 26);
    CHECK_EQ(t.w.state_skipped, 4);

    puts("== CsfSkipState 1: the stream's allocation unmapped and mapped again, or its device gone: run again");
    alloc_free(&t, &st);
    CHECK_EQ(alloc_map(&t, &st, VA_STATE, 0x1000), 0);
    sa = state_stream(&st, 0x000, HB);                  /* same address, another heap in it now */
    CHECK_EQ(render(&t, ++f, &dev_a, 0, sa, r), f);
    CHECK_EQ(t.w.jobs, 28);
    CHECK_EQ(lane_cs(&t, t.w.group)->heap_ctx, HB);
    sa = state_stream(&st, 0x000, HA);
    sb = state_stream(&st, 0x100, HB);
    sd = state_stream(&st, 0x200, HD);
    CHECK_EQ(csf_wddm_map(&t.w, VA_STATE, st.mem.pa, 1, 0), 0);    /* VidMm moved it: forgotten too */
    CHECK_EQ(render(&t, ++f, &dev_a, 0, sa, r), f);
    CHECK_EQ(t.w.jobs, 30);
    CHECK_EQ(lane_cs(&t, t.w.group)->heap_ctx, HA);
    CHECK_EQ(render(&t, ++f, &dev_a, 0, sa, r), f);
    CHECK_EQ(t.w.jobs, 31);
    csf_wddm_owner_gone(&t.w, &dev_a);
    CHECK_EQ(render(&t, ++f, &dev_a, 0, sa, r), f);     /* a new device at the old one's address */
    CHECK_EQ(t.w.jobs, 33);
    CHECK_EQ(t.w.state_skipped, 5);

    puts("== CsfSkipState 1: a reset makes a new group: its queue has no heap, and the state stream runs");
    CHECK_EQ(render(&t, ++f, &dev_a, 0, sa, r), f);
    CHECK_EQ(t.w.state_skipped, 6);
    CHECK_EQ(csf_wddm_reset(&t.w), 0);
    CHECK_EQ(lane_cs(&t, t.w.group)->heap_ctx, 0);
    CHECK_EQ(render(&t, ++f, &dev_a, 0, sa, r), f);     /* left out, the sim would say "no HEAP_SET" */
    CHECK_EQ(lane_cs(&t, t.w.group)->heap_ctx, HA);
    CHECK_EQ(t.w.state_skipped, 6);
    CHECK_EQ(render(&t, ++f, &dev_a, 0, sa, r), f);
    CHECK_EQ(t.w.state_skipped, 7);

    puts("== CsfSkipState 1: two lanes (G610Csg 1): each queue remembers its own");
    CHECK_EQ(csf_wddm_set_lanes(&t.w, 2), 0);
    CHECK(t.w.high_group != 0);
    CHECK_EQ(render(&t, ++f, &dev_a, 0, sa, r), f);     /* set_lanes made the groups again or not: either way */
    CHECK_EQ(render(&t, ++f, &dev_d, 1, sd, r), f);     /* dwm's, on the high lane */
    CHECK_EQ(lane_cs(&t, t.w.high_group)->heap_ctx, HD);
    {
        u32 skipped = t.w.state_skipped, jobs = t.w.jobs;

        CHECK_EQ(render(&t, ++f, &dev_a, 0, sa, r), f); /* dwm's render was not on this queue */
        CHECK_EQ(render(&t, ++f, &dev_d, 1, sd, r), f);
        CHECK_EQ(t.w.state_skipped, skipped + 2);
        CHECK_EQ(t.w.jobs, jobs + 2);
        CHECK_EQ(lane_cs(&t, t.w.group)->heap_ctx, HA);
        CHECK_EQ(lane_cs(&t, t.w.high_group)->heap_ctx, HD);
        /* A device of dwm's on the normal lane's queue is another queue's. */
        CHECK_EQ(render(&t, ++f, &dev_d, 0, sd, r), f);
        CHECK_EQ(t.w.state_skipped, skipped + 2);
        CHECK_EQ(lane_cs(&t, t.w.group)->heap_ctx, HD);
        CHECK_EQ(render(&t, ++f, &dev_a, 0, sa, r), f);
        CHECK_EQ(t.w.state_skipped, skipped + 2);
        CHECK_EQ(lane_cs(&t, t.w.group)->heap_ctx, HA);
    }

    puts("== CsfSkipState 1: not with preemption by suspend (G610Csg 2)");
    {
        u32 skipped = t.w.state_skipped, jobs = t.w.jobs;

        t.w.preempt = 1;
        CHECK_EQ(render(&t, ++f, &dev_a, 0, sa, r), f);
        CHECK_EQ(render(&t, ++f, &dev_a, 0, sa, r), f);
        CHECK_EQ(t.w.state_skipped, skipped);
        CHECK_EQ(t.w.jobs, jobs + 4);
        t.w.preempt = 0;
    }
    CHECK_EQ(t.w.refused, 0);
    CHECK_EQ(t.h.dev.jobs_failed, 0);
    CHECK_EQ(t.h.dev.cs_fatals, 0);
    alloc_free(&t, &cs);
    alloc_free(&t, &st);
    stop(&t);
}

/* With an address space per process each process has its own queue for the
 * lane: what it remembers must hold while other processes have the lane,
 * through a suspend and a resume, and go with a group that is ended. */
#define SKIP_PROCS 12
#define SKIP_HEAP(i) (0x7000000000ull + ((u64)(i) + 1) * 0x100)

static void test_skip_state_processes(void)
{
    static struct wctx t;
    static struct proc p[SKIP_PROCS];
    struct csf_wddm_cmd st[SKIP_PROCS], r[SKIP_PROCS];
    const u64 HX = 0x7100000000ull;
    u32 f = 0, i, round, k;

    puts("== CsfSkipState 1 with G610ProcessAs: 12 processes take turns; every render lands on its own heap");
    CHECK_EQ(proc_start(&t, good_cfg(), 2), 0);
    t.w.skip_state = 1;
    for (i = 0; i < SKIP_PROCS; i++) {
        proc_make(&t, &p[i], i);
        st[i] = state_stream(&p[i].cs, 0x000, SKIP_HEAP(i));
        r[i] = render_stream(&p[i].cs, 0x100, 0);
    }
    for (round = 0; round < 4; round++)
        for (i = 0; i < SKIP_PROCS; i++)
            for (k = 0; k < 3; k++) {
                struct csf_wddm_cmd two[2] = {st[i], r[i]};

                CHECK_EQ(csf_wddm_submit_full(&t.w, ++f, 0, &p[i].dev, &p[i].dev, two, 2), 0);
                CHECK_EQ(work_for(&t, 8), f);
            }
    for (i = 0; i < SKIP_PROCS; i++)
        CHECK_EQ(heap_ops_on(&t, SKIP_HEAP(i)), 12);
    /* At least the second and third of every visit; the first too where the
     * process's group came back by a resume. */
    CHECK(t.w.state_skipped >= SKIP_PROCS * 4 * 2);
    CHECK_EQ(t.w.state_skipped + t.w.state_run, SKIP_PROCS * 12);
    CHECK_EQ(t.w.jobs, SKIP_PROCS * 12 + t.w.state_run);
    CHECK(t.w.space_switches >= SKIP_PROCS * 4 - 1);
    printf("   %u left out, %u run, %u groups suspended for another process\n", t.w.state_skipped, t.w.state_run,
           t.w.space_evicts);

    puts("== CsfSkipState 1 with G610ProcessAs: a state stream's pages change while another process has the lane");
    {
        struct csf_wddm_cmd a[2] = {st[0], r[0]}, b[2] = {st[1], r[1]};
        u32 run = t.w.state_run;

        CHECK_EQ(csf_wddm_submit_full(&t.w, ++f, 0, &p[0].dev, &p[0].dev, a, 2), 0);
        CHECK_EQ(work_for(&t, 8), f);
        CHECK_EQ(csf_wddm_submit_full(&t.w, ++f, 0, &p[1].dev, &p[1].dev, b, 2), 0);
        CHECK_EQ(work_for(&t, 8), f);
        /* VidMm gives process 0's stream page other pages; another heap in it now. */
        CHECK_EQ(csf_wddm_map(&t.w, p[0].cs.va, p[0].cs.mem.pa, 1, 0), 0);
        a[0] = state_stream(&p[0].cs, 0x000, HX);
        run = t.w.state_run;
        CHECK_EQ(csf_wddm_submit_full(&t.w, ++f, 0, &p[0].dev, &p[0].dev, a, 2), 0);
        CHECK_EQ(work_for(&t, 8), f);
        CHECK_EQ(t.w.state_run, run + 1);
        CHECK_EQ(heap_ops_on(&t, HX), 1);
        CHECK_EQ(heap_ops_on(&t, SKIP_HEAP(0)), 13);
        /* Its device goes and one comes at the same address: run again. */
        csf_wddm_owner_gone(&t.w, &p[1].dev);
        CHECK_EQ(csf_wddm_join(&t.w, &p[1].dev, &p[1]), 0);
        CHECK_EQ(csf_wddm_open(&t.w, &p[1].dev, p[1].cs.va), 0);
        CHECK_EQ(csf_wddm_open(&t.w, &p[1].dev, p[1].data.va), 0);
        run = t.w.state_run;
        CHECK_EQ(csf_wddm_submit_full(&t.w, ++f, 0, &p[1].dev, &p[1].dev, b, 2), 0);
        CHECK_EQ(work_for(&t, 8), f);
        CHECK_EQ(t.w.state_run, run + 1);
        CHECK_EQ(heap_ops_on(&t, SKIP_HEAP(1)), 14);
    }
    CHECK_EQ(t.w.refused, 0);
    CHECK_EQ(t.h.dev.jobs_failed, 0);
    CHECK_EQ(t.h.dev.cs_fatals, 0);
    for (i = 0; i < SKIP_PROCS; i++)
        proc_free(&t, &p[i]);
    stop(&t);
}

int main(int argc, char **argv)
{
    const char *path = argc > 1 ? argv[1] : getenv("G610_FW");

    if (!path || !(fw = slurp(path, &fw_size))) {
        fprintf(stderr, "usage: %s path/to/arch10.8/mali_csffw.bin\n", argv[0]);
        return 2;
    }
    if (argc > 2 && !strcmp(argv[2], "shared")) {
        void (*const t[])(void) = {test_process_isolation, test_process_slots, test_process_fault,
                                   test_process_exit};
        u32 i = (u32)atoi(argc > 3 ? argv[3] : "0");

        shared_layout = 1;
        t[i & 3]();
        printf("%d checks, %d failures\n", checks, failures);
        return failures ? 1 : 0;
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
    test_priorities();
    test_client_isolate();
    test_after_fini();
    test_skip_state();
    test_process_isolation();
    test_process_slots();
    test_process_fault();
    test_process_exit();
    test_process_many();
    test_process_evict_fails();
    test_process_pages();
    test_process_fault_names();
    test_process_mmu_stuck(0);
    test_process_mmu_stuck(1);
    test_process_resets(1);
    test_process_resets(2);
    test_process_busy();
    test_skip_state_processes();
    free(fw);
    printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
