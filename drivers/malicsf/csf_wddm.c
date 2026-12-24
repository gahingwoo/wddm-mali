// SPDX-License-Identifier: GPL-2.0
/*
 * maliwddm's CSF backend without the WDK: see csf_wddm.h and
 * docs/G610-M4.md. The core's own entry points do the work; this file only
 * decides what the WDDM driver's one VM, its groups (one, or one per lane
 * with G610Csg) and their queues are, and keeps dxgkrnl's fences in order
 * against the queues' seqnos.
 */
#include "csf_wddm.h"

#define CTX(d)          ((d)->os->p.ctx)

static void hang_free(struct csf_wddm *w, struct csf_vm *vm);
static void spaces_free(struct csf_wddm *w);
static void probe_free(struct csf_wddm *w, struct csf_vm *vm);
static int client_run(struct csf_wddm *w, struct csf_wddm_sub *e, u32 n);
static struct csf_wddm_client *client_get(struct csf_wddm *w, u32 handle);
static int client_done(struct csf_wddm *w, const struct csf_wddm_sub *e);
static int client_end(struct csf_wddm *w, struct csf_wddm_client *cl);
static void clients_check(struct csf_wddm *w);
static int clients_end(struct csf_wddm *w);
static int make_room(struct csf_wddm *w, int handle);
static struct csf_wddm_space *owner_space(const struct csf_wddm *w, const void *owner);
static int lane_bind(struct csf_wddm *w, u32 lane, struct csf_wddm_space *sp);
static int space_start(struct csf_wddm *w, struct csf_wddm_space *sp);
static int spaces_end(struct csf_wddm *w);
static void spaces_reset(struct csf_wddm *w);
static void pump(struct csf_wddm *w);
static void mmu_check(struct csf_wddm *w);

static u32 popcount64(u64 x)
{
    u32 n = 0;

    for (; x; x &= x - 1)
        n++;
    return n;
}

struct csf_vm *csf_wddm_vm(struct csf_wddm *w)
{
    return w->file_open && w->vm_id ? csf_vm_get(&w->f, w->vm_id) : NULL;
}

static u32 *lane_handle(struct csf_wddm *w, u32 lane)
{
    if (w->lane_space[lane])
        return &w->lane_space[lane]->group[lane];
    return lane == CSF_WDDM_LANE_HIGH ? &w->high_group : &w->group;
}

/* The VM of a process, or of the backend itself (NULL). */
static u32 space_vm_id(const struct csf_wddm *w, const struct csf_wddm_space *sp)
{
    return sp ? sp->vm_id : w->vm_id;
}

static struct csf_vm *space_vm(struct csf_wddm *w, const struct csf_wddm_space *sp)
{
    u32 id = space_vm_id(w, sp);

    return w->file_open && id ? csf_vm_get(&w->f, id) : NULL;
}

/* The VM the lane's group is in. */
static struct csf_vm *lane_vm(struct csf_wddm *w, u32 lane)
{
    return space_vm(w, w->lane_space[lane]);
}

static struct csf_group *lgroup(struct csf_wddm *w, u32 lane)
{
    u32 h = *lane_handle(w, lane);

    return w->file_open && h ? w->f.groups[h - 1] : NULL;
}

static struct csf_queue *lqueue(struct csf_wddm *w, u32 lane)
{
    struct csf_group *g = lgroup(w, lane);

    return g ? g->queues[0] : NULL;
}

/* The normal lane's queue: the only one with G610Csg 0, and where the hang
 * test and the probe run. */
static struct csf_queue *wqueue(struct csf_wddm *w)
{
    return lqueue(w, CSF_WDDM_LANE_NORMAL);
}

/* One group, one queue with the largest ring, every core, MEDIUM priority:
 * what Mesa's gallium driver asks for itself (pan_csf.c), made once. The
 * high lane's is the same at HIGH: panthor gives CSG slots their
 * CSG_EP_REQ priority from the group's (tick_ctx_apply()), and the
 * firmware hands the cores to the higher one first. */
static int group_make(struct csf_wddm *w, u32 lane)
{
    struct csf_dev *d = w->d;
    struct {
        struct csf_group_create_args a;
        struct csf_queue_create q;
    } m;
    u32 shaders = popcount64(d->info.shader_present), tilers = popcount64(d->info.tiler_present);
    s32 r;

    memset(&m, 0, sizeof(m));
    m.q.priority = 1;
    m.q.ringbuf_size = CSF_WDDM_RING;
    m.a.queues.stride = sizeof(m.q);
    m.a.queues.count = 1;
    m.a.queues.array = (u64)((u8 *)&m.q - (u8 *)&m);
    m.a.max_compute_cores = (u8)CSF_MIN(shaders, 64u);
    m.a.max_fragment_cores = (u8)CSF_MIN(shaders, 64u);
    m.a.max_tiler_cores = (u8)CSF_MAX(CSF_MIN(tilers, 64u), 1u);
    m.a.priority = (u8)(lane == CSF_WDDM_LANE_HIGH ? CSF_GROUP_PRIORITY_HIGH : 1u);
    m.a.compute_core_mask = d->info.shader_present;
    m.a.fragment_core_mask = d->info.shader_present;
    m.a.tiler_core_mask = d->info.tiler_present;
    m.a.vm_id = space_vm_id(w, w->lane_space[lane]);
    do
        r = csf_group_create(d, &w->f, (u8 *)&m, sizeof(m));
    while ((r == -MK_EBUSY || r == -MK_ENOSPC) && make_room(w, r == -MK_ENOSPC));
    if (r == -MK_EBUSY && w->process_as)
        return r;               /* every slot has work: again later */
    if (r) {
        csf_log(d, lane == CSF_WDDM_LANE_HIGH ? "CsfWddmHighGroupCreate" : "CsfWddmGroupCreate", (u32)r);
        return r;
    }
    *lane_handle(w, lane) = m.a.group_handle;
    return 0;
}

/* Every lane's group. Without the high lane's, everything goes on the
 * normal lane, as with G610Csg 0. */
static int groups_make(struct csf_wddm *w)
{
    int r = group_make(w, CSF_WDDM_LANE_NORMAL);

    if (!r && w->lanes > 1 && group_make(w, CSF_WDDM_LANE_HIGH)) {
        w->lanes = 1;
        csf_log(w->d, "CsfWddmLanes", 1);
    }
    return r;
}

/* The kernel file, the VM (the default split: the user range is the lower
 * half, so [32 MB, 4 GB) of the allocations is in it) and the group. */
static int start(struct csf_wddm *w)
{
    struct csf_vm_create_args a;
    s32 r;

    csf_file_open(w->d, &w->f);
    w->f.kernel = 1;
    w->file_open = 1;
    memset(&a, 0, sizeof(a));
    r = csf_vm_create(w->d, &w->f, (u8 *)&a, sizeof(a));
    if (r)
        return r;
    w->vm_id = a.id;
    return groups_make(w);
}

int csf_wddm_init(struct csf_wddm *w, struct csf_dev *d, const struct csf_os *os, const u8 *fw,
                  usize fw_size)
{
    int r;

    memset(w, 0, sizeof(*w));
    w->d = d;
    w->os = os;
    w->lanes = 1;
    w->nodes = 1;
    w->fw = fw;
    w->fw_size = fw_size;
    r = csf_init(d, os, fw, fw_size);
    if (r)
        return r;
    r = start(w);
    if (r)
        return r;
    w->state = CSF_WDDM_UP;
    csf_log(d, "CsfWddmUp", 1);
    return 0;
}

void csf_wddm_fini(struct csf_wddm *w)
{
    u32 i;

    if (!w->d)
        return;
    if (w->file_open) {
        csf_file_close(w->d, &w->f);
        w->file_open = 0;
    }
    hang_free(w, NULL);
    probe_free(w, NULL);
    csf_fini(w->d);
    memset(w->clients, 0, sizeof(w->clients));  /* they went with the kernel file */
    spaces_free(w);
    w->full_next = 0;
    for (i = 0; i < w->nmaps; i++)
        csf_free(w->d, w->maps[i].pa);
    csf_free(w->d, w->maps);
    w->maps = NULL;
    w->nmaps = w->cap = 0;
    w->group = w->high_group = w->vm_id = 0;
    w->count = w->head = w->nreported = 0;
    w->npre = 0;
    w->state = 0;
    w->ended = 1;
}

int csf_wddm_set_lanes(struct csf_wddm *w, u32 n)
{
    int r;

    if (n < 1 || n > CSF_WDDM_LANES)
        return -MK_EINVAL;
    if (n == w->lanes)
        return 0;
    if (n == 1) {
        if (w->count)
            return -MK_EBUSY;
        struct csf_group *g = lgroup(w, CSF_WDDM_LANE_HIGH);

        if (g) {
            csf_group_kill(w->d, g, 0, -MK_ECANCELED);
            if (g->slot >= 0)
                return -MK_EIO;
            (void)csf_group_destroy(w->d, &w->f, w->high_group);
        }
        w->high_group = 0;
        w->lanes = 1;
        return 0;
    }
    if (!(w->state & CSF_WDDM_UP))
        return -MK_ENODEV;
    r = group_make(w, CSF_WDDM_LANE_HIGH);
    if (r)
        return r;
    w->lanes = n;
    csf_log(w->d, "CsfWddmLanes", n);
    return 0;
}

/* ---------------------------------------------------------------- */
/* Allocations                                                       */
/* ---------------------------------------------------------------- */

static u32 map_find(const struct csf_wddm *w, u64 va)
{
    u32 lo = 0, hi = w->nmaps;

    while (lo < hi) {
        u32 mid = (lo + hi) / 2;

        if (w->maps[mid].va < va)
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo;
}

static u32 view_find(const struct csf_wddm_space *sp, u64 va)
{
    u32 lo = 0, hi = sp->nviews;

    while (lo < hi) {
        u32 mid = (lo + hi) / 2;

        if (sp->views[mid].va < va)
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo;
}

static int view_has(const struct csf_wddm_space *sp, u64 va)
{
    u32 i = view_find(sp, va);

    return i < sp->nviews && sp->views[i].va == va;
}

/* An allocation's pages out of every page table they are in. */
static void pages_out(struct csf_wddm *w, u64 va, u64 pages)
{
    struct csf_wddm_space *sp;
    struct csf_vm *vm;

    if (!w->process_as) {
        vm = csf_wddm_vm(w);
        if (vm)
            csf_vm_unmap_pages(w->d, vm, va, pages);
        return;
    }
    for (sp = w->spaces; sp; sp = sp->next)
        if ((vm = space_vm(w, sp)) != NULL && view_has(sp, va))
            csf_vm_unmap_pages(w->d, vm, va, pages);
}

/* Into the VM, or that of every process that has it open: all or none. */
static int pages_in(struct csf_wddm *w, const struct csf_wddm_map *m)
{
    struct csf_wddm_space *sp;
    struct csf_vm *vm;
    int r;

    if (!w->process_as) {
        vm = csf_wddm_vm(w);
        return vm ? csf_vm_map_pages(w->d, vm, m->va, m->pa, m->pages, m->flags) : 0;
    }
    for (sp = w->spaces; sp; sp = sp->next) {
        if ((vm = space_vm(w, sp)) == NULL || !view_has(sp, m->va))
            continue;
        r = csf_vm_map_pages(w->d, vm, m->va, m->pa, m->pages, m->flags);
        if (r) {
            pages_out(w, m->va, m->pages);
            return r;
        }
    }
    return 0;
}

/* CsfSkipState: the queue of the group with this handle forgets its state
 * stream if it is one of these pages, or of this device. */
static void state_forget_one(struct csf_wddm *w, u32 handle, const void *owner, u64 va, u64 pages)
{
    struct csf_group *g = w->file_open && handle ? w->f.groups[handle - 1] : NULL;
    struct csf_queue *q = g ? g->queues[0] : NULL;

    if (!q || !q->state_owner)
        return;
    if (owner ? q->state_owner == owner : (q->state_addr >= va && (q->state_addr - va) / 4096 < pages)) {
        q->state_owner = NULL;
        q->state_addr = 0;
    }
}

/* CsfSkipState: no queue's state is a stream of these pages any more (the
 * allocation goes, or VidMm gives it other pages), or of this device. Every
 * lane's queue: the shared VM's, and with an address space per process each
 * process's own, on a slot or suspended. */
static void state_forget(struct csf_wddm *w, const void *owner, u64 va, u64 pages)
{
    struct csf_wddm_space *sp;
    u32 l;

    state_forget_one(w, w->group, owner, va, pages);
    state_forget_one(w, w->high_group, owner, va, pages);
    for (sp = w->spaces; sp; sp = sp->next)
        for (l = 0; l < CSF_WDDM_LANES; l++)
            state_forget_one(w, sp->group[l], owner, va, pages);
}

static void map_drop(struct csf_wddm *w, u32 i)
{
    state_forget(w, NULL, w->maps[i].va, w->maps[i].pages);
    pages_out(w, w->maps[i].va, w->maps[i].pages);
    csf_free(w->d, w->maps[i].pa);
    memmove(&w->maps[i], &w->maps[i + 1], (usize)(w->nmaps - i - 1) * sizeof(w->maps[0]));
    w->nmaps--;
}

int csf_wddm_map(struct csf_wddm *w, u64 va, const u64 *pa, u64 pages, u32 flags)
{
    struct csf_vm *vm = csf_wddm_vm(w);
    struct csf_wddm_map e;
    u64 end;
    u32 i;
    int r;

    if (w->ended)
        return -MK_ENODEV;
    if (!pages || (va & 4095) || pages > (1ull << 36) / 4096 || va + pages * 4096 < va)
        return -MK_EINVAL;
    end = va + pages * 4096;
    if (vm && (va < vm->user_start || end > vm->user_end))
        return -MK_EINVAL;
    i = map_find(w, va);
    if (i < w->nmaps && w->maps[i].va == va)
        map_drop(w, i);         /* mapped again: the new pages win */
    i = map_find(w, va);
    if ((i < w->nmaps && w->maps[i].va < end) ||
        (i > 0 && w->maps[i - 1].va + w->maps[i - 1].pages * 4096 > va))
        return -MK_EINVAL;      /* overlaps another allocation */
    if (w->nmaps == w->cap) {
        u32 cap = w->cap ? w->cap * 2 : 256;
        struct csf_wddm_map *n = csf_zalloc(w->d, (usize)cap * sizeof(*n));

        if (!n)
            return -MK_ENOMEM;
        if (w->nmaps)
            memcpy(n, w->maps, (usize)w->nmaps * sizeof(*n));
        csf_free(w->d, w->maps);
        w->maps = n;
        w->cap = cap;
    }
    e.va = va;
    e.pages = pages;
    e.flags = flags;
    e.pa = csf_zalloc(w->d, (usize)pages * sizeof(u64));
    if (!e.pa)
        return -MK_ENOMEM;
    memcpy(e.pa, pa, (usize)pages * sizeof(u64));
    /* With the GPU dead (a failed reset) the mapping is only remembered,
     * for the next reset to put in. */
    r = pages_in(w, &e);
    if (r) {
        csf_free(w->d, e.pa);
        return r;
    }
    memmove(&w->maps[i + 1], &w->maps[i], (usize)(w->nmaps - i) * sizeof(w->maps[0]));
    w->maps[i] = e;
    w->nmaps++;
    return 0;
}

void csf_wddm_unmap(struct csf_wddm *w, u64 va)
{
    u32 i = map_find(w, va);

    if (i < w->nmaps && w->maps[i].va == va)
        map_drop(w, i);
}

static int remap_all(struct csf_wddm *w)
{
    struct csf_vm *vm = csf_wddm_vm(w);
    u32 i;
    int r;

    if (!vm)
        return -MK_ENODEV;
    if (w->process_as)
        return 0;               /* each process's when it is made again (space_start) */
    for (i = 0; i < w->nmaps; i++) {
        r = csf_vm_map_pages(w->d, vm, w->maps[i].va, w->maps[i].pa, w->maps[i].pages, w->maps[i].flags);
        if (r)
            return r;
    }
    return 0;
}

/* ---------------------------------------------------------------- */
/* Submissions                                                       */
/* ---------------------------------------------------------------- */

/* The register now, after every CPU write the jobs may read: a flush the
 * GPU starts after this point is one the jobs may skip. Values the core
 * refuses (bits 24 to 30) become 0, which always flushes. */
static u32 flush_id(struct csf_wddm *w)
{
    u32 v;

    if (w->flush_mode & CSF_WDDM_FLUSH_NO_SKIP)
        return 0;
    v = csf_rd(w->d, CSF_GPU_LATEST_FLUSH_ID);
    return (v & 0x7f000000u) ? 0 : v;
}

int csf_wddm_submit(struct csf_wddm *w, u32 fence, const struct csf_wddm_cmd *cmds, u32 n)
{
    return csf_wddm_submit_full(w, fence, 0, NULL, NULL, cmds, n);
}

int csf_wddm_submit_owned(struct csf_wddm *w, u32 fence, const void *owner, const struct csf_wddm_cmd *cmds,
                          u32 n)
{
    return csf_wddm_submit_full(w, fence, 0, owner, NULL, cmds, n);
}

int csf_wddm_submit_prio(struct csf_wddm *w, u32 fence, u32 prio, const struct csf_wddm_cmd *cmds, u32 n)
{
    return csf_wddm_submit_full(w, fence, prio, NULL, NULL, cmds, n);
}

int csf_wddm_submit_ctx(struct csf_wddm *w, u32 fence, u32 prio, const void *ctx,
                        const struct csf_wddm_cmd *cmds, u32 n)
{
    return csf_wddm_submit_full(w, fence, prio, NULL, ctx, cmds, n);
}

/* ---------------------------------------------------------------- */
/* Reset generations, per device with isolate                        */
/* ---------------------------------------------------------------- */

static struct csf_wddm_lost *lost_entry(struct csf_wddm *w, const void *owner, int make)
{
    u32 i, free = CSF_WDDM_OWNERS;

    if (!owner)
        return NULL;
    for (i = 0; i < CSF_WDDM_OWNERS; i++) {
        if (w->lost[i].owner == owner)
            return &w->lost[i];
        if (!w->lost[i].owner && free == CSF_WDDM_OWNERS)
            free = i;
    }
    if (!make || free == CSF_WDDM_OWNERS)
        return NULL;
    w->lost[free].owner = owner;
    w->lost[free].lost = 0;
    return &w->lost[free];
}

u32 csf_wddm_gen(const struct csf_wddm *w, const void *owner)
{
    u32 i;

    if (owner)
        for (i = 0; i < CSF_WDDM_OWNERS; i++)
            if (w->lost[i].owner == owner)
                return w->reset_gen + w->lost[i].lost;
    return w->reset_gen;
}

/* The device whose job was running when the group ended: its contexts
 * start again, nobody else's. No room to say so, or the TDR test's job
 * asked for from no device (m5test escapes on the adapter): everyone's
 * (reset_gen), as without isolate. */
static void blame(struct csf_wddm *w, const void *owner, int hang)
{
    struct csf_wddm_lost *l;

    if (!owner) {
        if (hang) {
            w->reset_gen++;
            csf_log(w->d, "CsfWddmIsolateFull", w->reset_gen);
        }
        return;
    }
    l = lost_entry(w, owner, 1);
    if (l) {
        l->lost++;
        w->isolated++;
        if (csf_log_nth(w->isolated))
            csf_log(w->d, "CsfWddmIsolated", w->isolated);
    } else {
        w->reset_gen++;
        csf_log(w->d, "CsfWddmIsolateFull", w->reset_gen);
    }
}

/*
 * Where a lane's stream stood when its group ended, from the queue's sync
 * object (the seqno its jobs add, panthor's syncobj_64b: what completed,
 * also when the core ended the group before it looked). A lane's jobs run
 * one after the other (each waits for every scoreboard before its
 * SYNC_ADD64), so the job after the last one done is the one that was
 * running. *done: that seqno. *first: the oldest submission of the lane
 * not done (in the whole queue's order), *running: the one holding the
 * running job, -1 none (nothing was running, or the job was csf_wddm_hang's
 * or the probe's). *owner: the device of the running job. 1 if that job is
 * csf_wddm_hang's (the normal lane only).
 */
static int find_running(struct csf_wddm *w, u32 lane, u64 *done, int *first, int *running,
                        const void **owner)
{
    struct csf_group *g = lgroup(w, lane);
    struct csf_queue *q = lqueue(w, lane);
    u64 cur;
    u32 i;

    *first = *running = -1;
    *owner = NULL;
    *done = 0;
    if (!g || !q) {
        /* process_as: no group yet, what is queued waits for one. */
        for (i = 0; i < w->count && *first < 0; i++) {
            const struct csf_wddm_sub *e = &w->q[(w->head + i) % CSF_WDDM_DEPTH];

            if (e->lane == lane && e->waiting)
                *first = (int)i;
        }
        return 0;
    }
    *done = ((volatile const u64 *)g->syncobjs.kva)[(usize)q->index * 2];
    if (*done < q->completed)
        *done = q->completed;
    cur = *done + 1;
    if (lane == CSF_WDDM_LANE_NORMAL && w->hang.size && w->hang_seqno == cur) {
        *owner = w->hang_owner;
        for (i = 0; i < w->count; i++) {
            const struct csf_wddm_sub *e = &w->q[(w->head + i) % CSF_WDDM_DEPTH];

            if ((e->lane == lane && (e->waiting || e->seqno > *done)) || e->pin > *done) {
                *first = (int)i;
                break;
            }
        }
        return 1;
    }
    for (i = 0; i < w->count; i++) {
        const struct csf_wddm_sub *e = &w->q[(w->head + i) % CSF_WDDM_DEPTH];

        if (*first < 0 && ((e->lane == lane && (e->waiting || e->seqno > *done)) ||
                           (lane == CSF_WDDM_LANE_NORMAL && e->pin > *done)))
            *first = (int)i;
        if (e->lane != lane || e->waiting)
            continue;
        if (e->first && e->first <= cur && cur <= e->seqno && e->seqno != ~0ull) {
            *running = (int)i;
            *owner = e->owner;
            break;
        }
    }
    return 0;
}

/*
 * CsfSkipState. Every context of every process shares a lane's one queue,
 * and a queue has one tiler heap and one tiler OOM handler: so the shim
 * begins each render with a short stream that sets its context's again
 * (malikm_panthor.c's ptw_prologue; docs/G610-M4.md, Submissions). That
 * stream is a job like any other: a ring entry, a clean and invalidate of
 * every GPU cache before it (CsfFlushMode bit 0 never lets the GPU skip it),
 * a SYNC_ADD and its interrupt. When the same context renders twice in a
 * row, which is what a program does that has the queue to itself, the
 * second stream sets what the queue already has.
 *
 * The queue remembers the state stream of the last DMA buffer put on it,
 * by device and address, and only if that buffer began with one and all of
 * it went on the ring. The next buffer's state stream is left out when it is
 * that one. Anything else forgets it: a buffer that begins with another
 * stream (a context's first render sets its heap itself, and nothing marks
 * it), a refused job, the stream's allocation unmapped or mapped again, its
 * device gone. A new group has a new queue, which remembers nothing, so
 * every reset, recovery and change of address space starts with the state
 * stream run. With preemption (G610Csg 2) a handed-back buffer is matched
 * to the jobs it left in the ring: nothing is left out there.
 *
 * With an address space per process (G610ProcessAs) each process has a
 * group, and so a queue, of its own for the lane. A group that gives its
 * slot to another process's is suspended, and the firmware keeps a
 * suspended stream's state with the rest of it (as panthor relies on: Mesa
 * sets a queue's heap once); one that is ended is made again, with a new
 * queue. So what a queue remembers stays true while other processes run.
 */
static u32 state_skip(struct csf_wddm *w, const struct csf_wddm_sub *e, u32 n)
{
    const struct csf_queue *q = lqueue(w, e->lane);

    if (!w->skip_state || w->preempt || !n || !e->cmds[0].state)
        return 0;
    if (!q || !q->state_owner || q->state_owner != e->owner || q->state_addr != e->cmds[0].stream_addr) {
        w->state_run++;
        return 0;
    }
    w->state_skipped++;
    return 1;
}

/* What the lane's queue has after e: put says every job of it went on. */
static void state_ran(struct csf_wddm *w, const struct csf_wddm_sub *e, u32 n, int put)
{
    struct csf_queue *q = lqueue(w, e->lane);

    if (!q || !n)
        return;
    if (put && e->cmds[0].state && e->owner) {
        q->state_owner = e->owner;
        q->state_addr = e->cmds[0].stream_addr;
    } else {
        q->state_owner = NULL;
        q->state_addr = 0;
    }
}

/* The jobs of e go on its lane's queue: its seqno (last job), first, and
 * the pin (the hang test's or the probe's job) it waits for too. With no
 * jobs it is done when the one before it is (fences complete in order). */
static void sub_run(struct csf_wddm *w, struct csf_wddm_sub *e)
{
    struct csf_wddm_client *cl;
    u32 i, h, n = e->ncmds, gen = csf_wddm_gen(w, e->owner), lane = e->lane, skip;
    u64 seq = 0;

    e->first = 0;
    /* Built before the last reset: dxgkrnl held it, or the worker had not
     * taken it yet. Its context's group was refused since (the shim), and
     * the context starts again with a new tiler heap; its streams name the
     * old one, and on a fresh group they would run with no HEAP_SET at all
     * (CS_INSTR_INVALID on the first HEAP_OPERATION, the board's 0x3149).
     * Nothing of it runs; the fence completes with the one before it. */
    for (i = 0; i < n; i++)
        if (e->cmds[i].gen && e->cmds[i].gen - 1 != gen) {
            if (w->stale++ == 0)
                csf_log(w->d, "CsfWddmFirstStaleGen", e->cmds[i].gen - 1);
            if (w->stale <= 16 || !(w->stale & (w->stale - 1)))
                csf_log(w->d, "CsfWddmStale", w->stale);
            n = 0;
            break;
        }
    if (lane == CSF_WDDM_LANE_CLIENT) {
        e->seqno = 0;
        e->pin = e->node == 0 ? w->pin : 0;
        cl = client_get(w, e->client);
        if (client_run(w, e, n) == 0 && n == e->ncmds) {
            if (cl)
                cl->ran += n;
            return;
        }
        /* The fence of these completes all the same: the device finds out
         * by the count (MW_CSF_OP_GROUP). */
        w->client_dropped++;
        if (cl)
            cl->dropped += e->ncmds;
        return;
    }
    h = *lane_handle(w, lane);
    skip = state_skip(w, e, n);
    for (i = skip; i < n; i++) {
        struct {
            struct csf_group_submit_args a;
            struct csf_queue_submit qs;
        } m;
        struct csf_queue *q = lqueue(w, lane);
        s32 r = -MK_ENODEV;

        memset(&m, 0, sizeof(m));
        m.a.group_handle = h;
        m.a.queue_submits.stride = sizeof(m.qs);
        m.a.queue_submits.count = 1;
        m.a.queue_submits.array = (u64)((u8 *)&m.qs - (u8 *)&m);
        m.qs.queue_index = 0;
        m.qs.stream_addr = e->cmds[i].stream_addr;
        m.qs.stream_size = e->cmds[i].stream_size;
        if (q && (w->state & CSF_WDDM_UP)) {
            m.qs.latest_flush = flush_id(w);
            r = csf_group_submit(w->d, &w->f, (u8 *)&m, sizeof(m));
        }
        if (r == 0) {
            if (seq != ~0ull)
                seq = q->submitted;
            if (!e->first)
                e->first = q->submitted;
            w->jobs++;
            w->lane_jobs[lane]++;
        } else {
            /* The group has ended (or there is none): this never completes,
             * and neither does anything after it until the reset. */
            if (w->refused++ == 0)
                csf_log(w->d, "CsfWddmFirstRefusal", (u32)r);
            seq = ~0ull;
        }
    }
    e->seqno = seq;
    state_ran(w, e, n, seq != ~0ull);
    /* The pin (the TDR test's or the probe's job, on the normal lane) holds
     * node 0's later buffers only: with G610Csg 3 dwm's node has an order
     * of its own, and pinned to a job that never ends its presents waited
     * until dxgkrnl reset that node too (the board, 2026-12-22: two engine
     * resets for every hang on node 0). */
    e->pin = e->node == 0 ? w->pin : 0;
}

/* ---------------------------------------------------------------- */
/* Preemption (G610Csg 2)                                            */
/* ---------------------------------------------------------------- */

/* What a DMA buffer runs: FNV-1a over its streams. */
static u32 cmds_sig(const struct csf_wddm_cmd *cmds, u32 n)
{
    u32 h = 2166136261u ^ n, i, k;

    for (i = 0; i < n; i++) {
        u64 v[2];

        v[0] = cmds[i].stream_addr;
        v[1] = cmds[i].stream_size;
        for (k = 0; k < 16; k++)
            h = (h ^ (u8)(v[k / 8] >> ((k % 8) * 8))) * 16777619u;
    }
    return h;
}

static void pre_drop(struct csf_wddm *w, u32 k)
{
    memmove(&w->pre[k], &w->pre[k + 1], (usize)(w->npre - k - 1) * sizeof(w->pre[0]));
    w->npre--;
}

/* Its jobs have all completed (or it has none): nothing of it is left in
 * a ring, and parking it holds nothing up. */
static int pre_done(struct csf_wddm *w, const struct csf_wddm_pre *p)
{
    struct csf_queue *q = lqueue(w, p->lane);

    return p->seqno == 0 || (p->seqno != ~0ull && q && p->seqno <= q->completed);
}

/*
 * A handed-back buffer that will not come again as it was (CSF_WDDM_GIVEUP_*).
 * Done: forgotten. Not done: its jobs are still in the suspended ring, and
 * dxgkrnl counts it off the GPU. Letting the lane run them was the board's
 * failure with G610Csg 2 (2026-12-22, 444 given up): a buffer run outside
 * dxgkrnl's control runs on memory VidMm may have paged out (an MMU
 * translation fault on a write into the allocation range) and, once
 * dxgkrnl does submit it again, runs a second time (a tiler pass again on
 * its context's heap: OOM growth, then a CS fatal). So the lane's group is
 * ended instead (lanes_end): its jobs never run, the recovery makes the
 * group again, and every buffer of it comes again and runs from the start.
 */
static void pre_give_up(struct csf_wddm *w, u32 k, u32 why)
{
    if (pre_done(w, &w->pre[k])) {
        w->preempt_expired_done++;
    } else {
        w->lane_end |= 1u << w->pre[k].lane;
        w->preempt_giveup[why]++;
        if (w->preempt_orphans++ < 16 || !(w->preempt_orphans & (w->preempt_orphans - 1)))
            csf_log(w->d, "CsfPreemptOrphans", w->preempt_orphans);
    }
    pre_drop(w, k);
}

/* The lanes a give-up marked: their groups end (the worker's recovery or
 * the TDR take it from there). What they still park: done ones stay to be
 * matched (with nothing to wait for), the others go and run from the
 * start when they come again. */
static void lanes_end(struct csf_wddm *w)
{
    u32 l, k;

    for (l = 0; l < w->lanes; l++) {
        struct csf_group *g;

        if (!(w->lane_end & (1u << l)))
            continue;
        g = lgroup(w, l);
        for (k = 0; k < w->npre;) {
            struct csf_wddm_pre *p = &w->pre[k];

            if (p->lane != l) {
                k++;
            } else if (pre_done(w, p)) {
                p->seqno = p->first = p->pin = 0;
                k++;
            } else {
                pre_drop(w, k);
                w->preempt_dropped++;
            }
        }
        if (g && !g->state) {
            csf_group_kill(w->d, g, CSF_GROUP_STATE_TIMEDOUT, -MK_ECANCELED);
            w->preempt_lane_ends++;
            csf_log(w->d, "CsfPreemptLaneEnds", w->preempt_lane_ends);
        }
    }
    w->lane_end = 0;
}

static u32 pre_find(const struct csf_wddm *w, const void *ctx)
{
    u32 k;

    for (k = 0; k < w->npre && w->pre[k].ctx != ctx; k++)
        ;
    return k;
}

/* A suspended lane goes back on a slot once nothing it holds waits to be
 * submitted again: until then dxgkrnl counts those buffers as off the GPU
 * and may page their allocations out. */
static void lanes_resume(struct csf_wddm *w)
{
    u64 now;
    u32 k, l;
    int r;

    if (!w->preempt || !(w->state & CSF_WDDM_UP))
        return;
    now = csf_now_us(w->d);
    for (k = 0; k < w->npre;) {
        u64 age = now - w->pre[k].at_us;

        if (pre_done(w, &w->pre[k]) ? age > CSF_WDDM_PRE_DONE_MAX_US : age > CSF_WDDM_PRE_MAX_US)
            pre_give_up(w, k, CSF_WDDM_GIVEUP_TIMEOUT);
        else
            k++;
    }
    lanes_end(w);
    for (l = 0; l < w->lanes; l++) {
        struct csf_group *g = lgroup(w, l);

        if (!g || !g->suspended)
            continue;
        for (k = 0; k < w->npre && (w->pre[k].lane != l || pre_done(w, &w->pre[k])); k++)
            ;
        if (k < w->npre)
            continue;
        r = csf_group_resume(w->d, g);
        if (r == 0) {
            w->preempt_resumes++;
            w->resume_busy_since[l] = 0;
        } else if (r == -MK_EBUSY) {
            /* No free slot: not for ever. Its queued work must finish or
             * be recovered, or nothing after it completes. */
            if (!w->resume_busy_since[l])
                w->resume_busy_since[l] = now;
            else if (now - w->resume_busy_since[l] > CSF_WDDM_PRE_MAX_US) {
                w->resume_busy_since[l] = 0;
                w->lane_end |= 1u << l;
                lanes_end(w);
            }
        } else {
            /* Ended (CsgResumeFailed): the next poll finds it HUNG. */
            w->preempt_resume_fails++;
            csf_log(w->d, "CsfPreemptResumeFails", w->preempt_resume_fails);
        }
    }
}

int csf_wddm_preempt(struct csf_wddm *w)
{
    struct csf_dev *d = w->d;
    u64 t0;
    u32 l, i, n;

    if (!d || !(w->state & CSF_WDDM_UP) || w->nodes > 1 || w->process_as)
        return 0;               /* not with G610Csg 3's nodes, nor process_as */
    w->preempts++;
    if (!w->count)
        return 0;
    t0 = csf_now_us(d);
    for (l = 0; l < w->lanes; l++) {
        struct csf_group *g = lgroup(w, l);
        int r;

        if (!g || g->suspended || !csf_group_busy(g))
            continue;
        r = csf_group_suspend(d, g);
        if (r == 0) {
            w->preempt_suspends++;
            continue;
        }
        if (r == -MK_EBUSY) {
            /* Not now (the core's rule): nothing is handed back; the
             * caller asks again after the next csf_service. */
            w->preempt_not_now++;
            lanes_resume(w);
            return -MK_EBUSY;
        }
        /* Not acknowledged in time: the group is ended, and the fences
         * stay queued for the recovery (CsfRecover) or the TDR. */
        w->preempt_suspend_fails++;
        csf_log(d, "CsfPreemptSuspendFails", w->preempt_suspend_fails);
        csf_group_kill(d, g, CSF_GROUP_STATE_TIMEDOUT, -MK_ETIMEDOUT);
        lanes_resume(w);
        return -MK_ETIMEDOUT;
    }
    /* Room for what is handed back now: the oldest of an earlier
     * preemption still not submitted again go first. */
    while (w->npre && w->npre + w->count > CSF_WDDM_DEPTH)
        pre_give_up(w, 0, CSF_WDDM_GIVEUP_OVERFLOW);
    n = w->count;
    for (i = 0; i < n; i++) {
        const struct csf_wddm_sub *e = &w->q[(w->head + i) % CSF_WDDM_DEPTH];
        struct csf_wddm_pre *p;

        /* No jobs (a present, a paging buffer): nothing to keep. When it
         * comes again it is a new one with no jobs, which is the same. */
        if (e->seqno == 0) {
            w->preempt_jobless++;
            continue;
        }
        p = &w->pre[w->npre++];

        p->ctx = e->ctx;
        p->sig = e->sig;
        p->lane = e->lane;
        p->seqno = e->seqno;
        p->first = e->first;
        p->pin = e->pin;
        p->at_us = t0;
    }
    w->count = 0;
    w->head = 0;
    w->nreported = 0;
    w->preempt_handed_back += n;
    t0 = csf_now_us(d) - t0;
    if (t0 > w->preempt_max_us) {
        w->preempt_max_us = (u32)CSF_MIN(t0, 0xffffffffull);
        csf_log(d, "CsfPreemptMaxUs", w->preempt_max_us);
    }
    /* A lane with nothing handed back (it had finished) never stopped. */
    lanes_resume(w);
    return (int)n;
}

void csf_wddm_context_gone(struct csf_wddm *w, const void *ctx)
{
    u32 k;

    if (!ctx)
        return;
    while ((k = pre_find(w, ctx)) < w->npre)
        pre_give_up(w, k, CSF_WDDM_GIVEUP_GONE);
    lanes_resume(w);
}

int csf_wddm_submit_full(struct csf_wddm *w, u32 fence, u32 prio, const void *owner, const void *ctx,
                         const struct csf_wddm_cmd *cmds, u32 n)
{
    return csf_wddm_submit_node(w, fence, 0, prio, owner, ctx, cmds, n);
}

int csf_wddm_submit_node(struct csf_wddm *w, u32 fence, u32 node, u32 prio, const void *owner,
                         const void *ctx, const struct csf_wddm_cmd *cmds, u32 n)
{
    struct csf_wddm_sub *e;
    u32 i, sig;

    if (w->ended)
        return -MK_ENODEV;
    if (node >= w->nodes)
        return -MK_EINVAL;
    if (w->count == CSF_WDDM_DEPTH)
        return -MK_EBUSY;
    if (n > CSF_WDDM_MAX_CMDS)
        return -MK_EINVAL;
    for (i = 0; i < n; i++)
        if (cmds[i].client != cmds[0].client ||
            cmds[i].queue >= (cmds[i].client ? CSF_WDDM_CLIENT_QUEUES : 1u) || !cmds[i].stream_addr ||
            (cmds[i].stream_addr & 63) || !cmds[i].stream_size || (cmds[i].stream_size & 7))
            return -MK_EINVAL;
    sig = cmds_sig(cmds, n);
    e = &w->q[(w->head + w->count) % CSF_WDDM_DEPTH];
    e->space = NULL;
    e->waiting = 0;
    if (w->process_as && n) {
        /* Not in the shared VM, whoever it is from. */
        e->space = owner_space(w, owner);
        if (!e->space) {
            w->space_no_owner++;
            n = 0;
        }
    }
    e->fence = fence;
    e->node = (u8)node;
    e->reported = 0;
    e->owner = owner;
    e->ctx = ctx;
    e->sig = sig;
    e->ncmds = n;
    w->node_submitted[node] = fence;
    e->finished = 0;
    if (n)
        memcpy(e->cmds, cmds, (usize)n * sizeof(*cmds));
    /* Submitted again after a preemption: its jobs are in the lane's ring
     * already (dxgkrnl resubmits a context's preempted buffers first, in
     * their order). Anything else of the context first: the buffers it had
     * handed back will not come again as they were. */
    if (w->npre && (i = pre_find(w, ctx)) < w->npre) {
        if (w->pre[i].sig == sig) {
            u64 us = csf_now_us(w->d) - w->pre[i].at_us;

            if (us > w->preempt_resubmit_max_us) {
                w->preempt_resubmit_max_us = (u32)CSF_MIN(us, 0xffffffffull);
                csf_log(w->d, "CsfPreemptResubmitMaxUs", w->preempt_resubmit_max_us);
            }
            e->lane = w->pre[i].lane;
            e->seqno = w->pre[i].seqno;
            e->first = w->pre[i].first;
            e->pin = w->pre[i].pin;
            pre_drop(w, i);
            w->count++;
            w->last_submitted = fence;
            w->submits++;
            w->preempt_resubmits++;
            lanes_resume(w);
            return 0;
        }
        while ((i = pre_find(w, ctx)) < w->npre)
            pre_give_up(w, i, CSF_WDDM_GIVEUP_MISMATCH);
        lanes_end(w);
    }
    if (w->nodes > 1)            /* node 1 is the high lane, while it has a group */
        e->lane = (u8)(node && w->lanes > 1 ? CSF_WDDM_LANE_HIGH : CSF_WDDM_LANE_NORMAL);
    else
        e->lane = (u8)(prio && w->lanes > 1 ? CSF_WDDM_LANE_HIGH : CSF_WDDM_LANE_NORMAL);
    e->client = n ? cmds[0].client : 0;
    memset(e->cseq, 0, sizeof(e->cseq));
    if (e->client)
        e->lane = CSF_WDDM_LANE_CLIENT;
    if (e->space) {
        e->seqno = e->first = 0;
        e->pin = e->node == 0 ? w->pin : 0;
        e->waiting = 1;
    } else {
        sub_run(w, e);
    }
    w->count++;
    w->last_submitted = fence;
    w->submits++;
    if (e->space)
        pump(w);
    lanes_resume(w);
    return 0;
}

/* Every job of e has completed. */
static int sub_done(struct csf_wddm *w, const struct csf_wddm_sub *e)
{
    struct csf_queue *q0 = wqueue(w);

    if (e->waiting)
        return 0;
    if (e->lane == CSF_WDDM_LANE_CLIENT) {
        if (!client_done(w, e))
            return 0;
    } else {
        struct csf_queue *q = lqueue(w, e->lane);

        if (e->seqno && (!q || e->seqno > q->completed))
            return 0;
    }
    if (e->pin && (!q0 || e->pin > q0->completed))
        return 0;
    return 1;
}

/* The submissions that are done, each node's in order of its own: one
 * waits only for the earlier ones of its node. A done one behind an
 * unfinished one of the other node is reported now and leaves the ring
 * when everything before it has. 1 if node 0 reported (last_completed);
 * done_mask and node_completed say it per node. */
static int pop_done(struct csf_wddm *w)
{
    u32 i, blocked = 0;
    int any = 0;

    for (i = 0; i < w->count && blocked != (1u << w->nodes) - 1; i++) {
        struct csf_wddm_sub *e = &w->q[(w->head + i) % CSF_WDDM_DEPTH];

        if (e->reported || (blocked & (1u << e->node)))
            continue;
        if (!sub_done(w, e)) {
            blocked |= 1u << e->node;
            continue;
        }
        e->reported = 1;
        w->nreported++;
        w->node_completed[e->node] = e->fence;
        w->done_mask |= 1u << e->node;
        w->completions++;
        if (e->node == 0) {
            w->last_completed = e->fence;
            w->any_completed = 1;
            any = 1;
        }
    }
    while (w->count && w->q[w->head].reported) {
        w->q[w->head].reported = 0;
        w->nreported--;
        w->head = (w->head + 1) % CSF_WDDM_DEPTH;
        w->count--;
    }
    /* A reported one behind another node's unfinished one leaves the ring
     * too, the rest keeping their order: left there, the desktop node's
     * filled the ring behind a hung job of node 0 (the board, 2026-12-22:
     * CsfInRefused 3, and the refused fences timed node 2 out). */
    if (w->nreported) {
        u32 n = 0, count = w->count;

        for (i = 0; i < count; i++) {
            struct csf_wddm_sub *e = &w->q[(w->head + i) % CSF_WDDM_DEPTH];

            if (e->reported) {
                e->reported = 0;
                continue;
            }
            if (n != i)
                w->q[(w->head + n) % CSF_WDDM_DEPTH] = *e;
            n++;
        }
        w->count = n;
        w->nreported = 0;
    }
    return any;
}

/* An address space did not answer, or a flush under it did not finish. With
 * a process's pages taken out of one and the AS perhaps another's next,
 * the GPU starts over, as panthor's does. */
static void space_reboot(struct csf_wddm *w)
{
    if (w->full_next)
        return;
    w->full_next = 1;
    w->state |= CSF_WDDM_HUNG;
    w->space_reboots++;
    csf_log(w->d, "CsfSpaceReboots", w->space_reboots);
}

static void mmu_check(struct csf_wddm *w)
{
    if (w->process_as && w->d->mmu_failed)
        space_reboot(w);
}

int csf_wddm_poll(struct csf_wddm *w, u32 *fence)
{
    struct csf_group *g;
    int any = 0;
    u32 l;

    if (!(w->state & CSF_WDDM_UP))
        return 0;
    csf_service(w->d);
    mmu_check(w);
    /* First: a give-up may end a lane, and this round should see it. */
    lanes_resume(w);
    for (l = 0; l < w->lanes; l++) {
        g = lgroup(w, l);
        if (g && g->state && !(w->state & CSF_WDDM_HUNG)) {
            w->state |= CSF_WDDM_HUNG;
            w->hung_seen++;
            if (csf_log_nth(w->hung_seen))
                csf_log(w->d, l ? "CsfWddmHighHung" : "CsfWddmHung", g->state);
        }
    }
    if (w->process_as)
        pump(w);
    clients_check(w);
    w->cs_faults_seen = w->d->cs_faults;
    w->mmu_faults_seen = w->d->mmu_faults;
    /* The hitch recorder: a buffer's work done on the GPU, whether or not
     * it may be reported yet. */
    for (l = 0; w->finished && l < w->count; l++) {
        struct csf_wddm_sub *e = &w->q[(w->head + l) % CSF_WDDM_DEPTH];

        if (!e->finished && !e->reported && sub_done(w, e)) {
            e->finished = 1;
            w->finished(e->fence, e->lane, e->node);
        }
    }
    w->done_mask = 0;
    any = pop_done(w);
    if (any)
        *fence = w->last_completed;
    return any;
}

u32 csf_wddm_busy(const struct csf_wddm *w)
{
    return w->count - w->nreported;
}

u32 csf_wddm_busy_node(const struct csf_wddm *w, u32 node)
{
    u32 i, n = 0;

    for (i = 0; i < w->count; i++) {
        const struct csf_wddm_sub *e = &w->q[(w->head + i) % CSF_WDDM_DEPTH];

        n += e->node == node && !e->reported;
    }
    return n;
}

int csf_wddm_set_nodes(struct csf_wddm *w, u32 n)
{
    if (n < 1 || n > CSF_WDDM_NODES)
        return -MK_EINVAL;
    if (w->count)
        return -MK_EBUSY;
    w->nodes = n;
    csf_log(w->d, "CsfWddmNodes", n);
    return 0;
}

/* ---------------------------------------------------------------- */
/* TDR                                                               */
/* ---------------------------------------------------------------- */

/* csf_wddm_hang's buffer, once its job is gone (the group ended). With
 * vm NULL the VM went with the kernel file. */
static void hang_free(struct csf_wddm *w, struct csf_vm *vm)
{
    if (!w->hang.size)
        return;
    if (vm && w->hang_va)
        csf_vm_kunmap(w->d, vm, w->hang_va, w->hang.size);
    w->os->mem_free(CTX(w->d), &w->hang);
    memset(&w->hang, 0, sizeof(w->hang));
    w->hang_va = 0;
    w->hang_seqno = 0;
    w->hang_owner = NULL;
}

int csf_wddm_hang(struct csf_wddm *w)
{
    struct csf_vm *vm;
    struct {
        struct csf_group_submit_args a;
        struct csf_queue_submit qs;
    } m;
    u64 *s;
    s32 r;

    /* On the lane's group as it is, whoever's: only this driver's stream. */
    if (w->process_as && (w->state & CSF_WDDM_UP) &&
        (r = lane_bind(w, CSF_WDDM_LANE_NORMAL, w->lane_space[CSF_WDDM_LANE_NORMAL])) != 0)
        return r;
    vm = lane_vm(w, CSF_WDDM_LANE_NORMAL);
    if (!vm || !*lane_handle(w, CSF_WDDM_LANE_NORMAL) || !(w->state & CSF_WDDM_UP))
        return -MK_ENODEV;
    if (w->hang.size)
        return -MK_EBUSY;
    if (w->os->mem_alloc(CTX(w->d), 4096, 0, &w->hang))
        return -MK_ENOMEM;
    r = csf_vm_kmap(w->d, vm, &w->hang, CSF_BIND_MAP_NOEXEC | CSF_BIND_MAP_UNCACHED, &w->hang_va);
    if (r) {
        w->os->mem_free(CTX(w->d), &w->hang);
        memset(&w->hang, 0, sizeof(w->hang));
        w->hang_va = 0;
        return r;
    }
    /* Until [va + 0x800] > 1: that word stays 0. */
    s = w->hang.kva;
    s[0] = g610_cs_move48(80, w->hang_va + 0x800);
    s[1] = g610_cs_move48(82, 1);
    s[2] = ((u64)53 << 56) | ((u64)80 << 40) | ((u64)82 << 32) | ((u64)1 << 28);    /* SYNC_WAIT64, greater */
    w->os->p.barrier(CTX(w->d));
    memset(&m, 0, sizeof(m));
    m.a.group_handle = *lane_handle(w, CSF_WDDM_LANE_NORMAL);
    m.a.queue_submits.stride = sizeof(m.qs);
    m.a.queue_submits.count = 1;
    m.a.queue_submits.array = (u64)((u8 *)&m.qs - (u8 *)&m);
    m.qs.stream_addr = w->hang_va;
    m.qs.stream_size = 3 * 8;
    m.qs.latest_flush = flush_id(w);
    r = csf_group_submit(w->d, &w->f, (u8 *)&m, sizeof(m));
    if (r) {
        hang_free(w, vm);
        return r;
    }
    /* Every submission from now on comes after it. */
    w->pin = wqueue(w)->submitted;
    w->hang_seqno = w->pin;
    w->hangs++;
    csf_log(w->d, "CsfWddmHangTest", w->hangs);
    return 0;
}

/* ---------------------------------------------------------------- */
/* The write probe                                                   */
/* ---------------------------------------------------------------- */

static void probe_free(struct csf_wddm *w, struct csf_vm *vm)
{
    if (!w->probe.size)
        return;
    if (vm)
        vm = space_vm(w, w->probe_space);
    w->probe_space = NULL;
    if (vm && w->probe_va)
        csf_vm_kunmap(w->d, vm, w->probe_va, w->probe.size);
    w->os->mem_free(CTX(w->d), &w->probe);
    memset(&w->probe, 0, sizeof(w->probe));
    w->probe_va = 0;
    w->probe_seqno = 0;
}

int csf_wddm_probe(struct csf_wddm *w, u64 va, u32 value, struct csf_wddm_probe *out)
{
    struct csf_vm *vm;
    struct {
        struct csf_group_submit_args a;
        struct csf_queue_submit qs;
    } m;
    u64 *s;
    u32 i, n = 0;
    s32 r;

    memset(out, 0, sizeof(*out));
    i = map_find(w, va + 1);
    if (w->process_as && (w->state & CSF_WDDM_UP)) {
        /* As a process that has it open. */
        struct csf_wddm_space *sp = w->spaces;

        while (sp && (!i || !view_has(sp, w->maps[i - 1].va)))
            sp = sp->next;
        if (!sp)
            return -MK_EFAULT;
        r = lane_bind(w, CSF_WDDM_LANE_NORMAL, sp);
        if (r)
            return r;
    }
    vm = lane_vm(w, CSF_WDDM_LANE_NORMAL);
    if (!vm || !*lane_handle(w, CSF_WDDM_LANE_NORMAL) || !(w->state & CSF_WDDM_UP) || (va & 3))
        return -MK_ENODEV;
    out->pte = csf_vm_lookup(w->d, vm, va);
    if (i > 0 && va < w->maps[i - 1].va + w->maps[i - 1].pages * 4096)
        out->rec_pa = w->maps[i - 1].pa[(va - w->maps[i - 1].va) >> 12] + (va & 4095);
    /* Not mapped: the job would fault and end the group. */
    if (!out->pte)
        return -MK_EFAULT;
    /* The previous probe's buffer, if its job ran. */
    if (w->probe.size) {
        struct csf_queue *q = wqueue(w);

        if (!q || q->completed < w->probe_seqno)
            return -MK_EBUSY;
        probe_free(w, vm);
    }
    if (w->os->mem_alloc(CTX(w->d), 4096, 0, &w->probe))
        return -MK_ENOMEM;
    r = csf_vm_kmap(w->d, vm, &w->probe, CSF_BIND_MAP_NOEXEC | CSF_BIND_MAP_UNCACHED, &w->probe_va);
    if (r) {
        w->os->mem_free(CTX(w->d), &w->probe);
        memset(&w->probe, 0, sizeof(w->probe));
        w->probe_va = 0;
        return r;
    }
    w->probe_space = w->lane_space[CSF_WDDM_LANE_NORMAL];
    s = w->probe.kva;
    s[n++] = g610_cs_move48(80, va);
    s[n++] = g610_cs_move32(10, value);
    s[n++] = g610_cs_store_multiple(10, 80, 1, 0);
    s[n++] = g610_cs_wait(1);   /* before r10 and r80 change */
    s[n++] = g610_cs_move48(80, w->probe_va + 0x800);
    s[n++] = g610_cs_move32(10, ~value);
    s[n++] = g610_cs_store_multiple(10, 80, 1, 0);
    s[n++] = g610_cs_wait(1);
    w->os->p.barrier(CTX(w->d));
    memset(&m, 0, sizeof(m));
    m.a.group_handle = *lane_handle(w, CSF_WDDM_LANE_NORMAL);
    m.a.queue_submits.stride = sizeof(m.qs);
    m.a.queue_submits.count = 1;
    m.a.queue_submits.array = (u64)((u8 *)&m.qs - (u8 *)&m);
    m.qs.stream_addr = w->probe_va;
    m.qs.stream_size = n * 8;
    m.qs.latest_flush = flush_id(w);
    r = csf_group_submit(w->d, &w->f, (u8 *)&m, sizeof(m));
    if (r) {
        probe_free(w, vm);
        return r;
    }
    w->probe_seqno = wqueue(w)->submitted;
    w->probe_value = value;
    /* A DMA buffer after this completes after it. */
    w->pin = w->probe_seqno;
    w->probes++;
    return 0;
}

int csf_wddm_probe_done(struct csf_wddm *w, struct csf_wddm_probe *out)
{
    struct csf_queue *q = wqueue(w);

    out->done = w->probe.size && q && q->completed >= w->probe_seqno;
    out->control = w->probe.size ? ((volatile u32 *)w->probe.kva)[0x800 / 4] : 0;
    return out->done;
}

/* The MCU again: it is stopped first, so that the kernel file's objects
 * (a group whose TERMINATE was never acknowledged among them) can go with
 * nothing running; then the firmware is booted from scratch and the VM
 * rebuilt from the mappings. The UMDs' heaps were in the old VM. */
static int full_reset(struct csf_wddm *w)
{
    struct csf_dev *d = w->d;
    int r;

    w->resets_full++;
    memset(w->heaps, 0, sizeof(w->heaps));
    memset(w->clients, 0, sizeof(w->clients));  /* with the kernel file, below */
    w->full_next = 0;
    csf_fini(d);
    d->mmu_failed = 0;
    if (w->file_open) {
        csf_file_close(d, &w->f);
        w->file_open = 0;
    }
    hang_free(w, NULL);
    probe_free(w, NULL);
    spaces_reset(w);
    w->group = w->high_group = w->vm_id = 0;
    r = csf_init(d, w->os, w->fw, w->fw_size);
    if (!r)
        r = start(w);
    if (!r)
        r = remap_all(w);
    if (r) {
        w->state = CSF_WDDM_DEAD;
        w->reset_failures++;
        csf_log(d, "CsfWddmResetFailed", (u32)r);
        return r;
    }
    w->state = CSF_WDDM_UP;
    csf_log(d, "CsfWddmResetsFull", w->resets_full);
    return 0;
}

int csf_wddm_reset(struct csf_wddm *w)
{
    struct csf_dev *d = w->d;
    struct csf_vm *vm;
    int full;
    u32 l;

    /* A TDR that waited for the lock while StopDevice ended the core: no
     * full reset, which would boot the MCU with nobody left to stop it. */
    if (w->ended)
        return -MK_ENODEV;
    w->count = 0;
    w->head = 0;
    w->nreported = 0;
    w->pin = 0;
    w->npre = 0;                /* their jobs go with the groups */
    w->reset_gen++;
    if (!d || (w->state & CSF_WDDM_DEAD) || !(w->state & CSF_WDDM_UP))
        return d ? full_reset(w) : -MK_ENODEV;
    full = clients_end(w) || w->full_next;
    if (spaces_end(w) || (w->process_as && d->mmu_failed))
        full = 1;
    /* Every lane's jobs fail and its CSG is terminated (if the core has not
     * done that already, at its own timeout or a fatal error). */
    for (l = 0; l < w->lanes; l++) {
        struct csf_group *g = lgroup(w, l);

        if (!g)
            continue;
        csf_group_kill(d, g, 0, -MK_ECANCELED);
        /* TERMINATE not acknowledged: the firmware may still be running
         * the group, and the slot stays out of use. */
        if (g->slot >= 0)
            full = 1;
    }
    if (!full) {
        for (l = 0; l < w->lanes; l++)
            if (*lane_handle(w, l)) {
                (void)csf_group_destroy(d, &w->f, *lane_handle(w, l));
                *lane_handle(w, l) = 0;
            }
        hang_free(w, csf_wddm_vm(w));
        probe_free(w, csf_wddm_vm(w));
        /* An MMU fault made the VM unusable for its groups (malicsf's rule
         * for a process's VM); here it is everyone's, and the group that
         * faulted is gone. */
        vm = csf_wddm_vm(w);
        if (vm)
            vm->unusable = 0;
        full = !vm || groups_make(w) != 0;
    }
    if (full)
        return full_reset(w);
    w->resets_group++;
    w->state = CSF_WDDM_UP;
    csf_log(d, "CsfWddmResetsGroup", w->resets_group);
    return 0;
}

/* A lane's group ended and made again in the same VM, the firmware kept:
 * 0, or -1 when the TERMINATE was not acknowledged (the group stays, its
 * slot out of use) or the new group did not start. Either way
 * csf_wddm_reset then reboots the MCU. What a preemption handed back on it
 * went with it: those buffers run anew when they come again. */
static int group_renew(struct csf_wddm *w, u32 lane)
{
    struct csf_dev *d = w->d;
    struct csf_group *g = lgroup(w, lane);
    struct csf_vm *vm;
    u32 k;

    /* Before the group goes: which of its parked buffers had finished. */
    for (k = 0; k < w->npre;)
        if (w->pre[k].lane != lane) {
            k++;
        } else if (g && w->pre[k].seqno != ~0ull && w->pre[k].seqno <= g->queues[0]->completed) {
            /* Done before the group ended: still to be matched, nothing to wait for. */
            w->pre[k].seqno = w->pre[k].first = w->pre[k].pin = 0;
            k++;
        } else {
            pre_drop(w, k);
        }
    if (g) {
        csf_group_kill(d, g, 0, -MK_ECANCELED);
        if (g->slot >= 0)
            return -1;
        (void)csf_group_destroy(d, &w->f, *lane_handle(w, lane));
        *lane_handle(w, lane) = 0;
        if (lane == CSF_WDDM_LANE_NORMAL) {
            hang_free(w, lane_vm(w, lane));
            probe_free(w, lane_vm(w, lane));
        }
    }
    if (lane == CSF_WDDM_LANE_NORMAL) {
        /* The pins name the old queue's seqnos. */
        w->pin = 0;
        for (k = 0; k < w->count; k++)
            w->q[(w->head + k) % CSF_WDDM_DEPTH].pin = 0;
        for (k = 0; k < w->npre; k++)
            w->pre[k].pin = 0;
    }
    vm = lane_vm(w, lane);
    if (!vm)
        return -1;
    vm->unusable = 0;
    if (w->process_as)
        return 0;               /* at its next use (lane_bind), for whoever that is */
    return group_make(w, lane) ? -1 : 0;
}

/* Has the client group jobs that are not done? */
static int client_busy(struct csf_wddm *w, const struct csf_wddm_client *cl)
{
    const struct csf_group *g = w->file_open && cl->group ? w->f.groups[cl->group - 1] : NULL;

    return g && !g->state && csf_group_busy(g);
}

/* An MMU fault ended every group of the VM (csf_vm_fault), client groups
 * among them: they go, and their devices start again. One that had ended by
 * itself before is left for its device to find (GROUP_GET_STATE). 0, or -1
 * when the firmware has to go. */
static int clients_after_fault(struct csf_wddm *w)
{
    struct csf_vm *vm = csf_wddm_vm(w);
    u32 k;

    if (w->full_next)
        return -1;
    for (k = 0; vm && vm->unusable && k < CSF_WDDM_CLIENTS; k++) {
        struct csf_wddm_client *cl = &w->clients[k];
        const void *owner = cl->owner;

        if (!cl->handle || cl->ended)
            continue;
        if (client_end(w, cl))
            return -1;
        w->clients_lost++;
        blame(w, owner, 0);
    }
    return 0;
}

/* Where each lane stood (find_running) and whose job to blame. */
struct lane_pos {
    u64 done;
    int first, running, hang;
    const void *owner;
};

/* Which lanes a node mask covers: with two nodes, the node's own lane;
 * with one, or without the high lane's group, every lane. */
static u32 lanes_of(const struct csf_wddm *w, u32 nodes)
{
    if (w->nodes < 2 || w->lanes < 2)
        return (1u << w->lanes) - 1;
    return ((nodes & 1u) ? 1u << CSF_WDDM_LANE_NORMAL : 0) | ((nodes & 2u) ? 1u << CSF_WDDM_LANE_HIGH : 0);
}

/* Everything of the nodes in the mask leaves the ring; the rest stays, in
 * its order. */
static void drop_nodes(struct csf_wddm *w, u32 nodes)
{
    u32 i, n = 0, count = w->count;

    for (i = 0; i < count; i++) {
        struct csf_wddm_sub *e = &w->q[(w->head + i) % CSF_WDDM_DEPTH];

        if (nodes & (1u << e->node)) {
            if (e->reported)
                w->nreported--;
            continue;
        }
        if (n != i)
            w->q[(w->head + n) % CSF_WDDM_DEPTH] = *e;
        n++;
    }
    w->count = n;
    if (!n) {
        w->head = 0;
        w->nreported = 0;
    }
}

static int reset_engine_nodes(struct csf_wddm *w, u32 nodes, u32 *aborted);

int csf_wddm_reset_engine(struct csf_wddm *w, u32 *aborted)
{
    return reset_engine_nodes(w, (1u << w->nodes) - 1, aborted);
}

int csf_wddm_reset_engine_node(struct csf_wddm *w, u32 node, u32 *aborted)
{
    if (node >= w->nodes) {
        *aborted = 0;
        return -MK_EINVAL;
    }
    return reset_engine_nodes(w, 1u << node, aborted);
}

static int reset_engine_nodes(struct csf_wddm *w, u32 nodes, u32 *aborted)
{
    struct lane_pos p[CSF_WDDM_LANES];
    const void *cowner = NULL;
    int first = -1, client = 0;
    u32 l, i, k, guilty = 0, lanes = lanes_of(w, nodes);

    memset(p, 0, sizeof(p));
    *aborted = 0;
    if (!w->d || (w->state & CSF_WDDM_DEAD) || !(w->state & CSF_WDDM_UP))
        return -MK_EIO;
    mmu_check(w);
    if (w->full_next)
        return -MK_EIO;         /* a client group the firmware did not let go */
    /* Both nodes on the one group (the high lane's could not be made): it
     * cannot end for one node only, so dxgkrnl resets the adapter. */
    if (w->lanes < 2 && nodes != (1u << w->nodes) - 1)
        return -MK_EIO;
    /* The packet in execution is the oldest not done, on whichever lane:
     * its lane's running job is the one to blame. */
    for (l = 0; l < w->lanes; l++) {
        if (!(lanes & (1u << l)))
            continue;
        p[l].hang = find_running(w, l, &p[l].done, &p[l].first, &p[l].running, &p[l].owner);
        if (p[l].first >= 0 && (first < 0 || p[l].first < first)) {
            first = p[l].first;
            guilty = l;
        }
    }
    if (!(lanes & 1u))
        guilty = CSF_WDDM_LANE_HIGH;
    /* Or on a client group. (One that waits for the TDR test's job was
     * found with it above.) */
    for (i = 0; (nodes & 1u) && i < w->count && (first < 0 || (int)i < first); i++) {
        const struct csf_wddm_sub *e = &w->q[(w->head + i) % CSF_WDDM_DEPTH];

        if (e->lane == CSF_WDDM_LANE_CLIENT && !e->reported && (e->waiting || !client_done(w, e))) {
            first = (int)i;
            client = 1;
            cowner = e->owner;
        }
    }
    /* The TDR test's job is no packet of dxgkrnl's: none named (the one
     * behind it is not to blame). */
    if (first >= 0 && (client || !p[guilty].hang))
        *aborted = w->q[(w->head + (u32)first) % CSF_WDDM_DEPTH].fence;
    /* Every submission is dropped and comes again. A lane's runs from the
     * start on the new group; a client group's cannot (its streams go on
     * from what is in the queues' registers and in memory), so one with
     * work not done ends, and its device starts again. Before the lanes:
     * they are only touched once these have let go. */
    for (k = 0; (nodes & 1u) && k < CSF_WDDM_CLIENTS; k++) {
        struct csf_wddm_client *cl = &w->clients[k];
        const void *owner = cl->owner;

        if (!cl->handle || !client_busy(w, cl))
            continue;
        if (client_end(w, cl)) {
            csf_log(w->d, "CsfWddmEngineResetFailed", w->resets_engine);
            return -MK_EIO;
        }
        if (!client || owner != cowner) {
            w->clients_lost++;
            blame(w, owner, 0);
        }
    }
    for (l = 0; l < w->lanes; l++)
        if ((lanes & (1u << l)) && group_renew(w, l)) {
            csf_log(w->d, "CsfWddmEngineResetFailed", w->resets_engine);
            return -MK_EIO;
        }
    drop_nodes(w, nodes);
    if (lanes & 1u)
        w->pin = 0;
    if (lanes == (1u << w->lanes) - 1)
        w->npre = 0;
    /* Nothing queued: the normal lane's (the TDR test's job, or nobody). */
    if (client)
        blame(w, cowner, 0);
    else
        blame(w, p[guilty].owner, p[guilty].hang);
    /* The other running jobs of the lanes were cut short too. dxgkrnl
     * submits them again, and on the same tiler heap a second pass finds the
     * chunks of the first still taken (G610Csg 2 on the board: heap growth,
     * then a CS fatal). Their devices start again as well, as in
     * recover_isolated. */
    for (l = 0; l < w->lanes; l++)
        if ((lanes & (1u << l)) && (client || l != guilty) && p[l].owner &&
            p[l].owner != (client ? cowner : p[guilty].owner) &&
            (l == 0 || p[l].owner != p[0].owner))
            blame(w, p[l].owner, p[l].hang);
    w->state = CSF_WDDM_UP;
    w->resets_group++;
    w->resets_engine++;
    csf_log(w->d, "CsfWddmResetsEngine", w->resets_engine);
    return 0;
}

/* csf_wddm_recover with isolate: 1 and *fence if any completed, 0 if not,
 * -1 if the firmware has to go (nothing done yet). Only the lanes whose
 * group ended are made again; the other one goes on as it was. */
static int recover_isolated(struct csf_wddm *w, u32 *fence)
{
    struct lane_pos p[CSF_WDDM_LANES];
    u32 l, i, cut[CSF_WDDM_LANES], keep = 0;
    int ended[CSF_WDDM_LANES] = {0}, any = 0;

    memset(p, 0, sizeof(p));
    memset(cut, 0, sizeof(cut));

    for (l = 0; l < w->lanes; l++) {
        struct csf_group *g = lgroup(w, l);

        ended[l] = g ? g->state != 0 : !w->process_as;
        if (!ended[l])
            continue;
        p[l].hang = find_running(w, l, &p[l].done, &p[l].first, &p[l].running, &p[l].owner);
        /* Done: everything of the lane before its running one, and the
         * running one (the GPU ran part of it and will not run the rest).
         * With no running one known, the ones before the oldest not done. */
        cut[l] = p[l].running >= 0 ? (u32)p[l].running + 1 : p[l].first >= 0 ? (u32)p[l].first : w->count;
    }
    if (clients_after_fault(w))
        return -1;
    for (l = 0; l < w->lanes; l++)
        if (ended[l] && group_renew(w, l))
            return -1;
    for (l = 0; l < w->lanes; l++)
        if (ended[l])
            blame(w, p[l].owner, p[l].hang);
    /* The rest never started (each job of a lane waits for the one before):
     * on the new group, in order, the guilty device's as stale. */
    for (i = 0; i < w->count; i++) {
        struct csf_wddm_sub *e = &w->q[(w->head + i) % CSF_WDDM_DEPTH];

        if (e->lane == CSF_WDDM_LANE_CLIENT || !ended[e->lane] || e->reported || e->waiting)
            continue;
        if (i < cut[e->lane]) {
            e->seqno = 0;
            e->pin = 0;
        } else {
            if (w->process_as) {
                e->seqno = e->first = 0;
                e->waiting = 1;         /* pump: its group may need a slot again */
            } else {
                sub_run(w, e);
            }
            keep++;
        }
    }
    w->state = CSF_WDDM_UP;
    w->resets_group++;
    if (csf_log_nth(w->resets_group))
        csf_log(w->d, "CsfWddmResetsGroup", w->resets_group);
    w->replayed += keep;
    if (keep && csf_log_nth(w->resets_group))
        csf_log(w->d, "CsfWddmReplayed", w->replayed);
    if (w->process_as)
        pump(w);
    w->done_mask = 0;
    any = pop_done(w);
    if (any)
        *fence = w->last_completed;
    return any || w->done_mask;
}

int csf_wddm_recover(struct csf_wddm *w, u32 *fence)
{
    u32 last = w->last_submitted, queued = w->count - w->nreported, i, mask = 0;

    for (i = 0; i < w->count; i++) {
        const struct csf_wddm_sub *e = &w->q[(w->head + i) % CSF_WDDM_DEPTH];

        if (!e->reported)
            mask |= 1u << e->node;
    }

    if (!(w->state & CSF_WDDM_HUNG) || !w->d)
        return 0;
    w->recoveries++;
    if (w->recoveries <= 16 || !(w->recoveries & (w->recoveries - 1)))
        csf_log(w->d, "CsfWddmRecoveries", w->recoveries);
    if (w->isolate && (w->state & CSF_WDDM_UP) && !(w->state & CSF_WDDM_DEAD)) {
        int r = recover_isolated(w, fence);

        if (r >= 0)
            return r;
        /* The firmware has to go: everyone's contexts start again. */
    }
    /* The group is terminated (or the MCU stopped) before anything is
     * called done: the memory those fences cover is no longer in use. */
    (void)csf_wddm_reset(w);
    w->done_mask = 0;
    if (!queued)
        return 0;
    /* Each node's newest is done: everything of it was queued here. */
    for (i = 0; i < w->nodes; i++)
        if (mask & (1u << i))
            w->node_completed[i] = w->node_submitted[i];
    w->done_mask = mask;
    w->completions += queued;
    if (!(mask & 1u))
        return 1;
    w->last_completed = w->nodes > 1 ? w->node_submitted[0] : last;
    w->any_completed = 1;
    *fence = w->last_completed;
    return 1;
}

/* ---------------------------------------------------------------- */
/* Client groups                                                     */
/* ---------------------------------------------------------------- */

/*
 * Linux panthor gives every GROUP_CREATE a group; the lanes' groups exist
 * because gallium's one queue can be shared (the shim puts each context's
 * queue state back before its streams). panvk's three cannot: a stream on
 * one waits (SYNC_WAIT64) for a count another stream of the same submission
 * adds to, both ways, so in one queue it would wait for itself; and each
 * queue keeps registers from one stream to the next.
 */

static struct csf_wddm_client *client_get(struct csf_wddm *w, u32 handle)
{
    u32 k;

    for (k = 0; handle && k < CSF_WDDM_CLIENTS; k++)
        if (w->clients[k].handle == handle)
            return &w->clients[k];
    return NULL;
}

static struct csf_group *client_group(struct csf_wddm *w, const struct csf_wddm_client *cl)
{
    return w->file_open && cl->group ? w->f.groups[cl->group - 1] : NULL;
}

u32 csf_wddm_client_queues(const struct csf_wddm *w, const void *owner, u32 handle)
{
    u32 k;

    for (k = 0; handle && owner && k < CSF_WDDM_CLIENTS; k++)
        if (w->clients[k].handle == handle && w->clients[k].owner == owner)
            return w->clients[k].nqueues;
    return 0;
}

int csf_wddm_client_lost(const struct csf_wddm *w, const void *owner)
{
    u32 k;

    for (k = 0; owner && k < CSF_WDDM_CLIENTS; k++)
        if (w->clients[k].owner == owner && (w->clients[k].ended || w->clients[k].dropped))
            return 1;
    return 0;
}

s32 csf_wddm_client_count(const struct csf_wddm *w, const void *owner, u32 handle,
                          struct csf_wddm_client *out)
{
    u32 k;

    for (k = 0; handle && owner && k < CSF_WDDM_CLIENTS; k++)
        if (w->clients[k].handle == handle && w->clients[k].owner == owner) {
            *out = w->clients[k];
            return 0;
        }
    return -MK_EINVAL;
}

void csf_wddm_client_rendered(struct csf_wddm *w, const void *owner, u32 handle, u32 n)
{
    u32 k;

    for (k = 0; handle && owner && k < CSF_WDDM_CLIENTS; k++)
        if (w->clients[k].handle == handle && w->clients[k].owner == owner)
            w->clients[k].rendered += n;
}

/* End a client group: its jobs fail, its slot and memory go back. -1 when
 * the firmware did not acknowledge the TERMINATE: the group stays in the
 * kernel file, which the full reset now due closes with the MCU stopped. */
static int client_end(struct csf_wddm *w, struct csf_wddm_client *cl)
{
    struct csf_group *g = client_group(w, cl);
    u32 q;

    cl->handle = 0;
    cl->owner = NULL;
    if (g) {
        csf_group_kill(w->d, g, 0, -MK_ECANCELED);
        if (g->slot >= 0) {
            w->full_next = 1;
            w->state |= CSF_WDDM_HUNG;
            return -1;
        }
        (void)csf_group_destroy(w->d, &w->f, cl->group);
    }
    for (q = 0; q < cl->nqueues; q++)
        if (cl->sync[q]) {
            struct csf_syncobj_destroy a = {cl->sync[q], 0};

            (void)csf_ioctl(w->d, &w->f, MALIKM_NR_SYNCOBJ_DESTROY, (u8 *)&a, sizeof(a));
        }
    memset(cl, 0, sizeof(*cl));
    return 0;
}

static int clients_end(struct csf_wddm *w)
{
    int stuck = 0;
    u32 k;

    for (k = 0; k < CSF_WDDM_CLIENTS; k++)
        if (w->clients[k].group && client_end(w, &w->clients[k]))
            stuck = 1;
    return stuck;
}

/* A client group that ended by itself (a fatal error, the core's job
 * timeout) takes nothing else with it, unless its TERMINATE was not
 * acknowledged: the GPU may then still be in its memory. */
static void clients_check(struct csf_wddm *w)
{
    u32 k;

    for (k = 0; k < CSF_WDDM_CLIENTS; k++) {
        struct csf_group *g = client_group(w, &w->clients[k]);

        const struct csf_vm *vm = csf_wddm_vm(w);

        if (!g || !g->state)
            continue;
        if (g->slot >= 0) {
            w->full_next = 1;
            w->state |= CSF_WDDM_HUNG;
        } else if (vm && !vm->unusable) {
            w->clients[k].ended = 1;
        }
    }
}

static s32 client_create(struct csf_wddm *w, const void *owner, u8 *b, usize len)
{
    struct csf_group_create_args *a = (struct csf_group_create_args *)b;
    struct csf_wddm_space *sp = NULL;
    struct csf_wddm_client *cl;
    u32 k, q;
    s32 r;

    if (len < sizeof(*a) || !owner)
        return -MK_EINVAL;
    if (!w->client_max || w->preempt)
        return -MK_EPERM;
    if (a->priority > 1)        /* HIGH is dwm's (G610Csg), not a UMD's to ask for */
        return -MK_EINVAL;
    if (w->state & CSF_WDDM_HUNG)
        return -MK_EBUSY;
    if (a->queues.count < 2 || a->queues.count > CSF_WDDM_CLIENT_QUEUES)
        return -MK_EINVAL;
    for (k = 0; k < CSF_WDDM_CLIENTS && k < w->client_max && w->clients[k].group; k++)
        ;
    if (k == CSF_WDDM_CLIENTS || k == w->client_max) {
        w->clients_refused++;
        return -MK_ENOSPC;
    }
    cl = &w->clients[k];
    if (w->process_as) {
        sp = owner_space(w, owner);
        if (!sp)
            return -MK_EINVAL;
        r = space_start(w, sp);
        if (r)
            return r;
    }
    a->vm_id = space_vm_id(w, sp);
    do
        r = csf_group_create(w->d, &w->f, b, len);
    while ((r == -MK_EBUSY || r == -MK_ENOSPC) && make_room(w, r == -MK_ENOSPC));
    if (r) {
        w->clients_refused++;
        return r;
    }
    memset(cl, 0, sizeof(*cl));
    cl->group = a->group_handle;
    cl->space = sp;
    cl->used = ++w->use_clock;
    cl->nqueues = a->queues.count;
    for (q = 0; q < cl->nqueues; q++) {
        struct csf_syncobj_create so = {0, 0};

        r = csf_ioctl(w->d, &w->f, MALIKM_NR_SYNCOBJ_CREATE, (u8 *)&so, sizeof(so));
        if (r) {
            (void)client_end(w, cl);
            return r;
        }
        cl->sync[q] = so.handle;
    }
    cl->owner = owner;
    if (++w->client_serial >= 1u << 29)
        w->client_serial = 1;
    cl->handle = w->client_serial << 2 | k;
    a->group_handle = cl->handle;
    w->clients_made++;
    csf_log(w->d, "CsfWddmClientGroups", w->clients_made);
    return 0;
}

/* The jobs of one DMA buffer. A command marked after_all depends on every
 * job this owner's client groups had before the buffer, not on the buffer's
 * own: the streams of one submission may wait for each other on the GPU, so
 * none of them may be held back for another. -1: the group has gone or
 * ended, nothing (more) of the buffer runs. */
static int client_run(struct csf_wddm *w, struct csf_wddm_sub *e, u32 n)
{
    const struct csf_wddm_cmd *cmds = e->cmds;
    u64 before[CSF_WDDM_CLIENTS][CSF_WDDM_CLIENT_QUEUES];
    struct csf_wddm_client *cl = client_get(w, e->client);
    struct csf_group *g = cl ? client_group(w, cl) : NULL;
    u32 i, k, q;

    memset(e->cseq, 0, sizeof(e->cseq));
    if (!n)
        return 0;               /* stale: counted */
    if (!g || cl->owner != e->owner || g->state || !(w->state & CSF_WDDM_UP))
        return -1;
    for (i = 0; i < n; i++)
        if (cmds[i].queue >= cl->nqueues)
            return -1;
    memset(before, 0, sizeof(before));
    for (k = 0; k < CSF_WDDM_CLIENTS; k++) {
        const struct csf_group *o = w->clients[k].owner == cl->owner ? client_group(w, &w->clients[k]) : NULL;

        for (q = 0; o && q < w->clients[k].nqueues; q++)
            before[k][q] = o->queues[q]->submitted;
    }
    for (i = 0; i < n; i++) {
        struct {
            struct csf_group_submit_args a;
            struct csf_queue_submit qs;
            struct csf_sync_op s[CSF_WDDM_CLIENTS * CSF_WDDM_CLIENT_QUEUES + 1];
        } m;
        u32 ns = 0;
        s32 r;

        memset(&m, 0, sizeof(m));
        for (k = 0; cmds[i].after_all && k < CSF_WDDM_CLIENTS; k++)
            for (q = 0; q < CSF_WDDM_CLIENT_QUEUES; q++)
                if (before[k][q]) {
                    m.s[ns].flags = CSF_SYNC_OP_TIMELINE;
                    m.s[ns].handle = w->clients[k].sync[q];
                    m.s[ns++].timeline_value = before[k][q];
                }
        m.s[ns].flags = CSF_SYNC_OP_TIMELINE | CSF_SYNC_OP_SIGNAL;
        m.s[ns].handle = cl->sync[cmds[i].queue];
        m.s[ns++].timeline_value = g->queues[cmds[i].queue]->submitted + 1;
        m.a.group_handle = cl->group;
        m.a.queue_submits.stride = sizeof(m.qs);
        m.a.queue_submits.count = 1;
        m.a.queue_submits.array = (u64)((u8 *)&m.qs - (u8 *)&m);
        m.qs.queue_index = cmds[i].queue;
        m.qs.stream_addr = cmds[i].stream_addr;
        m.qs.stream_size = cmds[i].stream_size;
        m.qs.latest_flush = flush_id(w);
        m.qs.syncs.stride = sizeof(m.s[0]);
        m.qs.syncs.count = ns;
        m.qs.syncs.array = (u64)((u8 *)m.s - (u8 *)&m);
        r = csf_group_submit(w->d, &w->f, (u8 *)&m, sizeof(m));
        if (r) {
            /* Half a submission must not run on: what is there may wait
             * for what is not. */
            if (!g->state)
                csf_group_kill(w->d, g, CSF_GROUP_STATE_TIMEDOUT, r);
            return -1;
        }
        e->cseq[cmds[i].queue] = g->queues[cmds[i].queue]->submitted;
        w->jobs++;
        w->client_jobs++;
    }
    return 0;
}

static int client_done(struct csf_wddm *w, const struct csf_wddm_sub *e)
{
    const struct csf_wddm_client *cl = client_get(w, e->client);
    const struct csf_group *g = cl ? client_group(w, cl) : NULL;
    u32 q;

    if (!g)
        return !w->full_next;   /* gone; not acknowledged: at the full reset */
    if (g->state)
        return g->slot < 0;
    for (q = 0; q < cl->nqueues; q++)
        if (e->cseq[q] > g->queues[q]->completed)
            return 0;
    return 1;
}

/* ---------------------------------------------------------------- */
/* An address space per process (docs/GPU-PROCESS-AS.md)             */
/* ---------------------------------------------------------------- */

static struct csf_wddm_space *owner_space(const struct csf_wddm *w, const void *owner)
{
    const struct csf_wddm_owner *o;

    for (o = w->owners; owner && o; o = o->next)
        if (o->owner == owner)
            return o->space;
    return NULL;
}

/* Has the group nothing to do, and does it hold a slot? */
static int evictable(struct csf_wddm *w, u32 handle)
{
    const struct csf_group *g = w->file_open && handle ? w->f.groups[handle - 1] : NULL;

    return g && g->slot >= 0 && !g->state && !csf_group_busy(g);
}

/* A slot (and maybe an AS), or with handle set a group handle, from the
 * group that has been idle longest. 0: none to be had. A lane's group keeps
 * nothing between jobs and may go; a client group's queues do. */
static int make_room(struct csf_wddm *w, int handle)
{
    u32 best = 0, *best_lane = NULL, l, k;
    struct csf_wddm_space *sp;
    struct csf_group *g;
    u64 used = ~0ull;
    int r;

    if (!w->process_as)
        return 0;
    if (!handle)
        for (l = 0; l < CSF_WDDM_LANES; l++) {
            u32 h = l ? w->high_group : w->group;

            if (evictable(w, h)) {      /* the shared VM's: for the hang test only */
                best = h;
                used = 0;
            }
        }
    for (sp = w->spaces; sp; sp = sp->next)
        for (l = 0; l < CSF_WDDM_LANES; l++) {
            u32 h = sp->group[l];

            if (!h || sp->used[l] >= used)
                continue;
            if (handle ? w->lane_space[l] != sp && !csf_group_busy(w->f.groups[h - 1]) : evictable(w, h)) {
                best = h;
                best_lane = &sp->group[l];
                used = sp->used[l];
            }
        }
    for (k = 0; !handle && k < CSF_WDDM_CLIENTS; k++)
        if (w->clients[k].handle && w->clients[k].used < used && evictable(w, w->clients[k].group)) {
            best = w->clients[k].group;
            used = w->clients[k].used;
        }
    if (!best)
        return 0;
    g = w->f.groups[best - 1];
    if (handle) {
        csf_group_kill(w->d, g, 0, -MK_ECANCELED);
        if (g->slot < 0) {
            (void)csf_group_destroy(w->d, &w->f, best);
            *best_lane = 0;
            return 1;
        }
    } else {
        r = csf_group_evict(w->d, g);
        if (r == 0) {
            w->space_evicts++;
            return 1;
        }
        if (r == -MK_EBUSY)
            return 0;
        csf_group_kill(w->d, g, CSF_GROUP_STATE_TIMEDOUT, -MK_ETIMEDOUT);
        if (g->slot < 0)
            return 1;
    }
    /* The firmware does not let it go. */
    w->full_next = 1;
    w->state |= CSF_WDDM_HUNG;
    return 0;
}

/* The process's page tables, with what it has open and VidMm has mapped. */
static int space_start(struct csf_wddm *w, struct csf_wddm_space *sp)
{
    struct csf_vm_create_args a;
    struct csf_vm *vm;
    u32 i, k;
    s32 r;

    if (sp->vm_id)
        return 0;
    memset(&a, 0, sizeof(a));
    r = csf_vm_create(w->d, &w->f, (u8 *)&a, sizeof(a));
    if (r)
        return r;
    vm = csf_vm_get(&w->f, a.id);
    if (!vm)
        return -MK_ENOMEM;
    for (i = 0; i < sp->nviews; i++) {
        k = map_find(w, sp->views[i].va);
        if (k == w->nmaps || w->maps[k].va != sp->views[i].va)
            continue;
        r = csf_vm_map_pages(w->d, vm, w->maps[k].va, w->maps[k].pa, w->maps[k].pages, w->maps[k].flags);
        if (r) {
            (void)csf_vm_destroy(w->d, &w->f, a.id);
            return r;
        }
    }
    vm->tag = (u64)(usize)sp->key;
    sp->vm_id = a.id;
    return 0;
}

/* An MMU fault ended every group of a process's VM. Its client groups go and
 * their devices start again (clients_after_fault); its lanes' are found
 * ended (poll) or made again (lane_bind). Nobody else's is touched. */
static void spaces_after_fault(struct csf_wddm *w)
{
    struct csf_wddm_space *sp;
    u32 k;

    for (sp = w->spaces; sp; sp = sp->next) {
        struct csf_vm *vm = space_vm(w, sp);

        if (!vm || !vm->unusable)
            continue;
        for (k = 0; k < CSF_WDDM_CLIENTS; k++) {
            struct csf_wddm_client *cl = &w->clients[k];
            const void *owner = cl->owner;

            if (!cl->handle || cl->ended || cl->space != sp)
                continue;
            (void)client_end(w, cl);
            w->clients_lost++;
            blame(w, owner, 0);
        }
        vm->unusable = 0;
    }
}

/* Jobs of the lane on its group and not done: the group must stay. */
static int lane_started(struct csf_wddm *w, u32 lane)
{
    struct csf_group *g = lgroup(w, lane);
    u32 i;

    if (g && !g->state && csf_group_busy(g))
        return 1;
    for (i = 0; i < w->count; i++) {
        const struct csf_wddm_sub *e = &w->q[(w->head + i) % CSF_WDDM_DEPTH];

        if (e->lane == lane && !e->waiting && !e->reported && !sub_done(w, e))
            return 1;
    }
    return 0;
}

/* Everything started on the lane is done, whatever its next group counts. */
static void lane_retire(struct csf_wddm *w, u32 lane)
{
    u32 i;

    for (i = 0; i < w->count; i++) {
        struct csf_wddm_sub *e = &w->q[(w->head + i) % CSF_WDDM_DEPTH];

        if (e->lane == lane && !e->waiting)
            e->seqno = e->first = 0;
        if (lane == CSF_WDDM_LANE_NORMAL)
            e->pin = 0;
    }
    if (lane == CSF_WDDM_LANE_NORMAL) {
        w->pin = 0;
        w->probe_seqno = 0;     /* its job is done as well */
    }
}

/* The lane's group ends: 0, or -1 if the firmware does not let it go. */
static int lane_group_end(struct csf_wddm *w, u32 lane)
{
    struct csf_group *g = lgroup(w, lane);

    if (g) {
        csf_group_kill(w->d, g, 0, -MK_ECANCELED);
        if (g->slot >= 0) {
            w->full_next = 1;
            w->state |= CSF_WDDM_HUNG;
            return -1;
        }
        (void)csf_group_destroy(w->d, &w->f, *lane_handle(w, lane));
        *lane_handle(w, lane) = 0;
    }
    if (lane == CSF_WDDM_LANE_NORMAL) {
        hang_free(w, lane_vm(w, lane));
        probe_free(w, lane_vm(w, lane));
    }
    return 0;
}

/* The lane runs sp's (NULL: the shared VM's) from now on, its group made and
 * on a slot. -MK_EBUSY: not now (work of another's is still running, or
 * every slot is taken); ask again after the next csf_service. */
static int lane_bind(struct csf_wddm *w, u32 lane, struct csf_wddm_space *sp)
{
    struct csf_group *g;
    int r;

    if (w->full_next)
        return -MK_EBUSY;
    g = lgroup(w, lane);
    if ((w->lane_space[lane] != sp || (g && g->state)) && lane_started(w, lane))
        return -MK_EBUSY;
    if (sp) {
        r = space_start(w, sp);
        if (r)
            return r;
    }
    if (w->lane_space[lane] != sp) {
        lane_retire(w, lane);
        w->lane_space[lane] = sp;
        w->space_switches++;
        g = lgroup(w, lane);
    }
    if (g && g->state) {
        lane_retire(w, lane);
        if (lane_group_end(w, lane))
            return -MK_EBUSY;
        g = NULL;
    }
    if (!g) {
        r = group_make(w, lane);
        if (r)
            return r;
        g = lgroup(w, lane);
    }
    if (g->suspended) {
        do
            r = csf_group_resume(w->d, g);
        while (r == -MK_EBUSY && make_room(w, 0));
        if (r)
            return -MK_EBUSY;   /* ended (-MK_EIO): made again next time */
    }
    if (sp)
        sp->used[lane] = ++w->use_clock;
    return 0;
}

/* The client group of e can take its jobs: it is on a slot, or it is gone
 * and the jobs with it. */
static int client_ready(struct csf_wddm *w, u32 at)
{
    const struct csf_wddm_sub *e = &w->q[(w->head + at) % CSF_WDDM_DEPTH];
    struct csf_wddm_client *cl = client_get(w, e->client);
    struct csf_group *g = cl ? client_group(w, cl) : NULL;
    u32 i;
    int r;

    /* One device's buffers in their order (after_all counts on it). */
    for (i = 0; i < at; i++) {
        const struct csf_wddm_sub *o = &w->q[(w->head + i) % CSF_WDDM_DEPTH];

        if (o->waiting && o->lane == CSF_WDDM_LANE_CLIENT && o->owner == e->owner)
            return 0;
    }
    if (!g || g->state)
        return 1;
    if (g->suspended) {
        do
            r = csf_group_resume(w->d, g);
        while (r == -MK_EBUSY && make_room(w, 0));
        if (r == -MK_EBUSY)
            return 0;
    }
    cl->used = ++w->use_clock;
    return 1;
}

/* What waits goes on the GPU: a lane's in order, for as long as they are of
 * the process that has the lane, or the lane has nothing left to do. */
static void pump(struct csf_wddm *w)
{
    u32 i, l, stop = 0;
    int r;

    if (!(w->state & CSF_WDDM_UP) || (w->state & CSF_WDDM_DEAD))
        return;
    spaces_after_fault(w);
    for (i = 0; i < w->count; i++) {
        struct csf_wddm_sub *e = &w->q[(w->head + i) % CSF_WDDM_DEPTH];

        if (!e->waiting || (stop & (1u << e->lane)))
            continue;
        if (e->lane == CSF_WDDM_LANE_CLIENT) {
            if (!client_ready(w, i))
                continue;
        } else if ((r = lane_bind(w, e->lane, e->space)) == -MK_ENOSPC || r == -MK_ENOMEM) {
            /* No memory, or CSF_FILE_VMS processes already: not run, and its
             * device starts again; the lane is not held up for it. */
            e->waiting = 0;
            e->seqno = e->first = 0;
            w->space_refused++;
            blame(w, e->owner, 0);
            continue;
        } else if (r) {
            /* Not now; or its group does not start on a GPU that is up,
             * which only the MCU's reboot can mend: dxgkrnl's TDR would
             * find nothing to end, again and again. */
            if (r != -MK_EBUSY)
                space_reboot(w);
            stop |= 1u << e->lane;
            continue;
        }
        e->waiting = 0;
        sub_run(w, e);
    }
    /* A lane whose ended group had nothing left was made again above. */
    if ((w->state & CSF_WDDM_HUNG) && !w->full_next) {
        for (l = 0; l < w->lanes; l++) {
            const struct csf_group *g = lgroup(w, l);

            if (g && g->state)
                return;
        }
        w->state &= ~CSF_WDDM_HUNG;
    }
}

/* Every process's groups end (a TDR): 1 if the firmware keeps one. */
static int spaces_end(struct csf_wddm *w)
{
    struct csf_wddm_space *sp;
    int stuck = 0;
    u32 l;

    for (l = 0; l < CSF_WDDM_LANES; l++) {
        if (w->lane_space[l] && lane_group_end(w, l))
            stuck = 1;
        w->lane_space[l] = NULL;
    }
    for (sp = w->spaces; sp; sp = sp->next) {
        struct csf_vm *vm = space_vm(w, sp);

        for (l = 0; l < CSF_WDDM_LANES; l++) {
            struct csf_group *g = sp->group[l] ? w->f.groups[sp->group[l] - 1] : NULL;

            if (!g)
                continue;
            csf_group_kill(w->d, g, 0, -MK_ECANCELED);
            if (g->slot >= 0) {
                stuck = 1;
                continue;
            }
            (void)csf_group_destroy(w->d, &w->f, sp->group[l]);
            sp->group[l] = 0;
        }
        if (vm)
            vm->unusable = 0;
    }
    return stuck;
}

static void space_free(struct csf_wddm *w, struct csf_wddm_space *sp)
{
    struct csf_wddm_space **p;
    u32 i;

    for (p = &w->spaces; *p && *p != sp; p = &(*p)->next)
        ;
    if (!*p)
        return;
    *p = sp->next;
    for (i = 0; i < w->count; i++) {
        struct csf_wddm_sub *e = &w->q[(w->head + i) % CSF_WDDM_DEPTH];

        if (e->space == sp)
            e->space = NULL;
    }
    csf_free(w->d, sp->views);
    csf_free(w->d, sp);
    w->nspaces--;
}

/* The kernel file is closed: every VM and group went with it. The processes
 * stay (their devices do), but for those that were only waiting for this. */
static void spaces_reset(struct csf_wddm *w)
{
    struct csf_wddm_space *sp, *next;

    memset(w->lane_space, 0, sizeof(w->lane_space));
    for (sp = w->spaces; sp; sp = next) {
        next = sp->next;
        sp->vm_id = 0;
        memset(sp->group, 0, sizeof(sp->group));
        if (!sp->users)
            space_free(w, sp);
    }
}

static void spaces_free(struct csf_wddm *w)
{
    memset(w->lane_space, 0, sizeof(w->lane_space));
    while (w->spaces)
        space_free(w, w->spaces);
    while (w->owners) {
        struct csf_wddm_owner *o = w->owners;

        w->owners = o->next;
        csf_free(w->d, o);
    }
}

/* The process has no device left. Its groups end, then its page tables go;
 * if the firmware keeps a group they stay until the full reset now due. */
static void space_end(struct csf_wddm *w, struct csf_wddm_space *sp)
{
    int stuck = 0;
    u32 l, k;

    for (k = 0; k < CSF_WDDM_CLIENTS; k++)
        if (w->clients[k].space == sp && w->clients[k].group)
            stuck = 1;          /* client_end could not */
    for (l = 0; l < CSF_WDDM_LANES; l++) {
        if (w->lane_space[l] == sp) {
            if (lane_group_end(w, l)) {
                stuck = 1;
                continue;
            }
            lane_retire(w, l);
            w->lane_space[l] = NULL;
        } else if (sp->group[l]) {
            struct csf_group *g = w->f.groups[sp->group[l] - 1];

            csf_group_kill(w->d, g, 0, -MK_ECANCELED);
            if (g->slot >= 0) {
                w->full_next = 1;
                w->state |= CSF_WDDM_HUNG;
                stuck = 1;
                continue;
            }
            (void)csf_group_destroy(w->d, &w->f, sp->group[l]);
            sp->group[l] = 0;
        }
    }
    if (stuck)
        return;
    if (w->probe_space == sp)
        probe_free(w, space_vm(w, sp));
    if (sp->vm_id)
        (void)csf_vm_destroy(w->d, &w->f, sp->vm_id);
    space_free(w, sp);
}

/* The device goes with work queued or running (dxgkrnl waits for it first;
 * a process that is killed may not): what waits is dropped, and a lane that
 * has its jobs is stopped before their memory goes. Other devices' buffers
 * on that lane run again; the one that was cut short starts again. */
static void owner_stop(struct csf_wddm *w, const void *owner)
{
    u32 i, l;

    for (i = 0; i < w->count; i++) {
        struct csf_wddm_sub *e = &w->q[(w->head + i) % CSF_WDDM_DEPTH];

        if (e->owner == owner && e->waiting) {
            e->waiting = 0;
            e->seqno = e->first = e->pin = 0;
            e->client = 0;
        }
    }
    for (l = 0; l < w->lanes; l++) {
        int mine = 0, running = 1;

        for (i = 0; i < w->count; i++) {
            const struct csf_wddm_sub *e = &w->q[(w->head + i) % CSF_WDDM_DEPTH];

            if (e->lane == l && e->owner == owner && !e->reported && !sub_done(w, e))
                mine = 1;
        }
        if (!mine || !w->lane_space[l])
            continue;
        for (i = 0; i < w->count; i++) {
            struct csf_wddm_sub *e = &w->q[(w->head + i) % CSF_WDDM_DEPTH];

            if (e->lane != l || e->waiting || e->reported || sub_done(w, e) || !e->seqno)
                continue;
            if (e->owner != owner && !running)
                e->waiting = 1;
            else if (e->owner != owner)
                blame(w, e->owner, 0);
            running = 0;
        }
        if (lane_group_end(w, l))
            continue;           /* the full reset, everyone's */
        lane_retire(w, l);
    }
}

static void owner_leave(struct csf_wddm *w, const void *owner)
{
    struct csf_wddm_owner **p, *o;

    for (p = &w->owners; (o = *p) != NULL && o->owner != owner; p = &o->next)
        ;
    if (!o)
        return;
    *p = o->next;
    if (--o->space->users == 0)
        space_end(w, o->space);
    csf_free(w->d, o);
}

int csf_wddm_set_process_as(struct csf_wddm *w)
{
    if (!(w->state & CSF_WDDM_UP))
        return -MK_ENODEV;
    if (w->preempt || w->count || w->nmaps)
        return -MK_EBUSY;
    w->process_as = 1;
    w->isolate = 1;
    csf_log(w->d, "CsfProcessAs", 1);
    return 0;
}

int csf_wddm_join(struct csf_wddm *w, const void *owner, const void *key)
{
    struct csf_wddm_space *sp;
    struct csf_wddm_owner *o;

    if (!w->process_as || w->ended)
        return 0;
    if (!owner || owner_space(w, owner))
        return -MK_EINVAL;
    o = csf_zalloc(w->d, sizeof(*o));
    if (!o)
        return -MK_ENOMEM;
    for (sp = w->spaces; sp && (sp->key != key || !sp->users); sp = sp->next)
        ;
    if (!sp) {
        sp = csf_zalloc(w->d, sizeof(*sp));
        if (!sp) {
            csf_free(w->d, o);
            return -MK_ENOMEM;
        }
        sp->key = key;
        sp->next = w->spaces;
        w->spaces = sp;
        w->nspaces++;
    }
    sp->users++;
    o->owner = owner;
    o->space = sp;
    o->next = w->owners;
    w->owners = o;
    return 0;
}

int csf_wddm_open(struct csf_wddm *w, const void *owner, u64 va)
{
    struct csf_wddm_space *sp;
    struct csf_vm *vm;
    u32 i, k;
    int r;

    if (!w->process_as || w->ended)
        return 0;
    sp = owner_space(w, owner);
    if (!sp)
        return -MK_EINVAL;
    i = view_find(sp, va);
    if (i < sp->nviews && sp->views[i].va == va) {
        sp->views[i].refs++;
        return 0;
    }
    if (sp->nviews == sp->cap) {
        u32 cap = sp->cap ? sp->cap * 2 : 64;
        struct csf_wddm_view *n = csf_zalloc(w->d, (usize)cap * sizeof(*n));

        if (!n)
            return -MK_ENOMEM;
        if (sp->nviews)
            memcpy(n, sp->views, (usize)sp->nviews * sizeof(*n));
        csf_free(w->d, sp->views);
        sp->views = n;
        sp->cap = cap;
    }
    k = map_find(w, va);
    vm = space_vm(w, sp);
    if (vm && k < w->nmaps && w->maps[k].va == va) {
        r = csf_vm_map_pages(w->d, vm, va, w->maps[k].pa, w->maps[k].pages, w->maps[k].flags);
        if (r)
            return r;
    }
    memmove(&sp->views[i + 1], &sp->views[i], (usize)(sp->nviews - i) * sizeof(sp->views[0]));
    sp->views[i].va = va;
    sp->views[i].refs = 1;
    sp->nviews++;
    return 0;
}

static void view_drop(struct csf_wddm *w, struct csf_wddm_space *sp, u32 i)
{
    struct csf_vm *vm = space_vm(w, sp);
    u64 va = sp->views[i].va;
    u32 k = map_find(w, va);

    if (vm && k < w->nmaps && w->maps[k].va == va)
        csf_vm_unmap_pages(w->d, vm, va, w->maps[k].pages);
    state_forget(w, NULL, va, k < w->nmaps && w->maps[k].va == va ? w->maps[k].pages : 1);
    memmove(&sp->views[i], &sp->views[i + 1], (usize)(sp->nviews - i - 1) * sizeof(sp->views[0]));
    sp->nviews--;
}

void csf_wddm_close(struct csf_wddm *w, const void *owner, u64 va)
{
    struct csf_wddm_space *sp = w->process_as && !w->ended ? owner_space(w, owner) : NULL;
    u32 i;

    if (!sp)
        return;
    i = view_find(sp, va);
    if (i < sp->nviews && sp->views[i].va == va && --sp->views[i].refs == 0)
        view_drop(w, sp, i);
}

void csf_wddm_forget(struct csf_wddm *w, u64 va)
{
    struct csf_wddm_space *sp;
    u32 i;

    if (!w->process_as || w->ended)
        return;
    for (sp = w->spaces; sp; sp = sp->next) {
        i = view_find(sp, va);
        if (i < sp->nviews && sp->views[i].va == va)
            view_drop(w, sp, i);
    }
}

/* ---------------------------------------------------------------- */
/* MW_CSF_OP_DRM                                                     */
/* ---------------------------------------------------------------- */

s32 csf_wddm_drm(struct csf_wddm *w, const void *owner, u32 nr, u8 *b, usize len)
{
    struct csf_dev *d = w->d;
    u32 k;
    s32 r;

    if (!d || !(w->state & CSF_WDDM_UP) || !d->up)
        return -MK_ENODEV;
    switch (nr) {
    case MALIKM_NR_PANTHOR_DEV_QUERY:
        return csf_dev_query(d, b, len);
    case MALIKM_NR_PANTHOR_VM_GET_STATE: {
        struct csf_vm_get_state_args *a = (struct csf_vm_get_state_args *)b;
        struct csf_wddm_space *sp = w->process_as ? owner_space(w, owner) : NULL;
        struct csf_vm *vm = space_vm(w, sp);

        if (len < sizeof(*a) || (w->process_as && !sp))
            return -MK_EINVAL;
        a->state = vm ? vm->unusable : !sp || sp->vm_id;     /* a process without one yet is fine */
        return 0;
    }
    case MALIKM_NR_PANTHOR_GROUP_CREATE:
        return client_create(w, owner, b, len);
    case MALIKM_NR_PANTHOR_GROUP_DESTROY: {
        struct csf_group_destroy_args *a = (struct csf_group_destroy_args *)b;

        if (len < sizeof(*a) || !csf_wddm_client_queues(w, owner, a->group_handle))
            return -MK_EINVAL;
        (void)client_end(w, client_get(w, a->group_handle));
        return 0;
    }
    case MALIKM_NR_PANTHOR_GROUP_GET_STATE: {
        struct csf_group_get_state_args *a = (struct csf_group_get_state_args *)b;
        u32 handle;

        if (len < sizeof(*a) || !csf_wddm_client_queues(w, owner, a->group_handle))
            return -MK_EINVAL;
        handle = a->group_handle;
        a->group_handle = client_get(w, handle)->group;
        r = csf_group_get_state(d, &w->f, b);
        a->group_handle = handle;
        return r;
    }
    case MALIKM_NR_PANTHOR_TILER_HEAP_CREATE: {
        struct csf_heap_create_args *a = (struct csf_heap_create_args *)b;
        struct csf_wddm_space *sp = NULL;
        u32 mine = 0;

        if (len < sizeof(*a) || !owner)
            return -MK_EINVAL;
        for (k = 0; k < CSF_HEAP_MAX; k++)
            if (w->heaps[k].owner == owner)
                mine++;
        /* The table is everybody's: one device does not take all of it. */
        if (mine >= CSF_WDDM_OWNER_HEAPS)
            return -MK_ENOMEM;
        for (k = 0; k < CSF_HEAP_MAX && w->heaps[k].owner; k++)
            ;
        if (k == CSF_HEAP_MAX)
            return -MK_ENOMEM;
        if (w->process_as) {
            sp = owner_space(w, owner);
            if (!sp)
                return -MK_EINVAL;
            r = space_start(w, sp);
            if (r)
                return r;
        }
        a->vm_id = space_vm_id(w, sp);
        r = csf_heap_create(d, &w->f, b);
        if (r)
            return r;
        w->heaps[k].handle = a->handle;
        w->heaps[k].owner = owner;
        return 0;
    }
    case MALIKM_NR_PANTHOR_TILER_HEAP_DESTROY: {
        struct csf_heap_destroy_args *a = (struct csf_heap_destroy_args *)b;

        if (len < sizeof(*a) || !owner)
            return -MK_EINVAL;
        for (k = 0; k < CSF_HEAP_MAX; k++)
            if (w->heaps[k].owner == owner && w->heaps[k].handle == a->handle)
                break;
        if (k == CSF_HEAP_MAX)
            return -MK_EINVAL;
        w->heaps[k].owner = NULL;
        w->heaps[k].handle = 0;
        return csf_heap_destroy(d, &w->f, a->handle);
    }
    default:
        return -MK_ENOSYS;
    }
}

void csf_wddm_owner_gone(struct csf_wddm *w, const void *owner)
{
    struct csf_wddm_lost *l = lost_entry(w, owner, 0);
    u32 k;

    if (!owner)
        return;
    if (l) {
        l->owner = NULL;
        l->lost = 0;
    }
    if (w->hang_owner == owner)
        w->hang_owner = NULL;
    state_forget(w, owner, 0, 0);
    if (w->process_as)
        owner_stop(w, owner);
    for (k = 0; k < CSF_WDDM_CLIENTS; k++)
        if (w->clients[k].owner == owner)
            (void)client_end(w, &w->clients[k]);
    if (w->process_as && w->full_next)
        owner_leave(w, owner);
    if (w->full_next)
        return;         /* the GPU may still use the heaps: they go with the VM */
    for (k = 0; k < CSF_HEAP_MAX; k++)
        if (w->heaps[k].owner == owner) {
            if (w->file_open)
                (void)csf_heap_destroy(w->d, &w->f, w->heaps[k].handle);
            w->heaps[k].owner = NULL;
            w->heaps[k].handle = 0;
        }
    if (w->process_as)
        owner_leave(w, owner);
}
