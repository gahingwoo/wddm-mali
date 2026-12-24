/* SPDX-License-Identifier: GPL-2.0 */
/*
 * maliwddm's CSF backend, the part without the WDK (milestone M4,
 * docs/G610-M4.md). The WDDM driver for the Mali-G610 drives the malicsf
 * core (csf_*.c) as a client of its own: one kernel file, one VM for every
 * process (WDDM 2.0 physical mode, as on the G52), one group with one queue
 * in one CSG slot (or two, one per lane: csf_wddm_set_lanes). dxgkrnl
 * orders the submissions; this keeps them in that order and says which
 * fence is done.
 *
 *  - Allocations: maliwddm reserves each allocation's VA when it is created
 *    and maps its pages there when VidMm makes it resident
 *    (csf_wddm_map/unmap). Every mapping is remembered here, pages and all,
 *    so that a full reset can put them back.
 *  - Submissions: each DMA buffer becomes zero or more jobs on the group's
 *    queue (csf_group_submit, the panthor ring sequence) and is done when
 *    the queue's seqno passes its last job. One without jobs (a present, a
 *    paging buffer) is done when the one before it is.
 *  - Client groups (Vulkan, docs/VULKAN.md): a driver that needs several
 *    queues that run beside each other (Mesa's panvk: vertex/tiler,
 *    fragment, compute, which wait for each other on the GPU) asks for a
 *    group of its own through the escape. It sits beside the lanes' groups,
 *    in the same VM. Its DMA buffers take their place in the same fence
 *    order.
 *  - An address space per process (csf_wddm_set_process_as, G610ProcessAs,
 *    docs/GPU-PROCESS-AS.md): instead of the one VM and the lanes' groups,
 *    each process has a VM with the allocations it opened and a group per
 *    lane of its own.
 *  - TDR: csf_wddm_reset ends the group and makes a new one in the same VM;
 *    if the firmware does not acknowledge the TERMINATE, or the new group
 *    does not start, the MCU is rebooted (csf_fini, csf_init) and the VM
 *    rebuilt from the list of mappings. Heaps do not survive that.
 *
 * Every entry point but csf_wddm_init runs under the os lock, as the core's.
 * Tested by tests/g610-host (wddm_test.c) against the simulated G610.
 */
#ifndef MALICSF_CSF_WDDM_H
#define MALICSF_CSF_WDDM_H

#include "csf.h"

#define CSF_WDDM_DEPTH          64      /* submissions in flight */
#define CSF_WDDM_RING           65536   /* the queue's ring: 512 jobs */
#define CSF_WDDM_MAX_CMDS       16      /* MW_MAX_CSF_COMMANDS */
#define CSF_WDDM_OWNER_HEAPS    32u     /* tiler heaps of one WDDM device, of CSF_HEAP_MAX */
#define CSF_WDDM_CLIENTS        4u      /* client groups at once, of the 8 CSG slots */
#define CSF_WDDM_CLIENT_QUEUES  4u      /* queues in one */

/* csf_wddm.state */
#define CSF_WDDM_UP             0x1u
#define CSF_WDDM_HUNG           0x2u    /* the group was ended; jobs stay unfinished until a reset */
#define CSF_WDDM_DEAD           0x4u    /* a full reset failed: nothing runs */

struct csf_wddm_cmd {
    u64 stream_addr;
    u32 stream_size;
    u32 queue;
    u32 gen;                    /* reset_gen + 1 when the UMD context was made; 0: any */
    u32 client;                 /* 0: the lane's group (queue 0 only), else a client group's handle */
    u32 after_all;              /* client groups: not before every job this WDDM device's client
                                 * groups had when the DMA buffer came is done */
};

/* Lanes (the setting G610Csg, docs/G610-M4.md): with one, every context
 * shares one group, as in M4. With two, the high-priority contexts (dwm)
 * have a group of their own, at a higher CSG priority, beside everyone
 * else's; the firmware gives the higher one the cores first. dxgkrnl's
 * fences stay in order across both. */
#define CSF_WDDM_LANES          2
#define CSF_WDDM_LANE_NORMAL    0
#define CSF_WDDM_LANE_HIGH      1
/* Not a lane: a client group's submission (csf_wddm_sub.client). */
#define CSF_WDDM_LANE_CLIENT    2

/* Nodes (G610Csg 3): with two, dxgkrnl sees a second 3D node, the high
 * lane's, and each node's fences complete in order on their own: dwm's
 * fence no longer waits for an earlier one of another program. Node 1
 * here is the KMD's NodeOrdinal 2 (1 is the copy node). */
#define CSF_WDDM_NODES          2

struct csf_wddm_sub {
    u32 fence;
    u8 lane;
    u8 node;                    /* 0, or 1 with two nodes (csf_wddm_set_nodes) */
    u8 reported;                /* done and reported, waiting for the ones before it to go */
    u8 finished;                /* w->finished was told */
    u64 seqno;                  /* the lane queue's seqno of its last job; 0: needs nothing */
    u64 first;                  /* the seqno of its first job; 0: it has none */
    u64 pin;                    /* the normal lane's seqno it also waits for (hang test, probe); 0: none */
    u32 client;                 /* lane CLIENT: the group's handle, done by cseq instead of seqno */
    u64 cseq[CSF_WDDM_CLIENT_QUEUES];   /* each queue's seqno of its last job; 0: none */
    const void *owner;          /* the WDDM device it came from; NULL: none (paging) */
    const void *ctx;            /* the WDDM context (NULL: paging), for a resubmission */
    struct csf_wddm_space *space;   /* process_as: its owner's; NULL: none */
    u8 waiting;                 /* process_as: its jobs are not on a queue yet (pump) */
    u32 sig;                    /* its commands, hashed */
    u32 ncmds;                  /* its commands, kept for csf_wddm_recover's isolation */
    struct csf_wddm_cmd cmds[CSF_WDDM_MAX_CMDS];
};

/* A client group. handle is never used twice, so a DMA buffer that comes
 * after the group has gone finds nothing. */
struct csf_wddm_client {
    u32 handle;                 /* 0: the entry is free, or (group not 0) waits for a full reset */
    u32 group;                  /* the core's handle, 0 none */
    u32 nqueues;
    u32 ended;                  /* it ended by itself: nobody else's reset is to blame */
    const void *owner;          /* the WDDM device */
    struct csf_wddm_space *space;   /* process_as: its owner's */
    u64 used;                   /* use_clock when it last got work */
    u32 sync[CSF_WDDM_CLIENT_QUEUES];   /* a timeline syncobj per queue: its jobs' seqnos */
    u32 ran, dropped;           /* streams put on its queues, and not (MW_CSF_OP_GROUP) */
    u32 rendered;               /* what the caller counted (csf_wddm_client_rendered) */
};

/* A DMA buffer handed back by a preemption (csf_wddm_preempt) whose jobs
 * stay in its lane's suspended ring: dxgkrnl submits it again with a new
 * fence, and that submission takes these seqnos instead of running it
 * again. */
struct csf_wddm_pre {
    const void *ctx;
    u32 sig;
    u8 lane;
    u64 seqno, first, pin;
    u64 at_us;                  /* when it was handed back */
};

/* A handed-back buffer with jobs still in the ring not submitted again by
 * then is given up: its lane's group is ended, never run on (csf_wddm.c,
 * pre_give_up). One whose jobs had finished is forgotten after the second
 * bound. */
#define CSF_WDDM_PRE_MAX_US     1000000ull
#define CSF_WDDM_PRE_DONE_MAX_US 2000000ull

/* Why a handed-back buffer was given up (csf_wddm.preempt_giveup). */
#define CSF_WDDM_GIVEUP_TIMEOUT  0  /* not submitted again in CSF_WDDM_PRE_MAX_US */
#define CSF_WDDM_GIVEUP_MISMATCH 1  /* its context submitted something else first */
#define CSF_WDDM_GIVEUP_GONE     2  /* its context was destroyed */
#define CSF_WDDM_GIVEUP_OVERFLOW 3  /* no room for a newer preemption's */
#define CSF_WDDM_GIVEUPS         4

/* A device that had work running when the group ended (isolation): its
 * reset generation is reset_gen + lost. */
#define CSF_WDDM_OWNERS         64
struct csf_wddm_lost {
    const void *owner;
    u32 lost;
};

struct csf_wddm_map {
    u64 va, pages;
    u32 flags;
    u64 *pa;
    u64 at_us;                  /* fault_log: when it was mapped */
};

/* The fault log (the setting CsfFaultLog, docs/dev/G610-FAULTS.md): what
 * each MMU fault's address is to the allocations mapped here. Nothing is
 * kept and nothing is looked up without it. */
#define CSF_WDDM_FAULT_RECS     16      /* the first ones, each in full */
#define CSF_WDDM_FAULT_GONE     256     /* the last unmaps remembered */
#define CSF_WDDM_FAULT_NEAR     16      /* pages past an allocation's end that count as "past the end" */
#define CSF_FAULT_RESIDENT      0       /* inside an allocation that is mapped now */
#define CSF_FAULT_GONE          1       /* inside one that was unmapped (evicted or destroyed) */
#define CSF_FAULT_UNKNOWN       2       /* in the allocations' range, in nothing mapped or remembered */
#define CSF_FAULT_OUTSIDE       3       /* not an allocation's address: a heap, the kernel range, wild */
#define CSF_FAULT_WHERES        4
struct csf_wddm_fault {
    u64 addr, at_us;
    u32 status;                 /* AS_FAULTSTATUS */
    u32 where;                  /* CSF_FAULT_* */
    u64 va, pages;              /* the allocation (RESIDENT, GONE); 0 none */
    u64 age_us;                 /* since it was mapped (RESIDENT) or unmapped (GONE) */
    u64 pte;                    /* what the page tables hold for addr now (0: nothing; shared VM only) */
    u64 past;                   /* bytes past the end of the mapped allocation below, if within
                                 * CSF_WDDM_FAULT_NEAR pages and in none itself; else 0 */
    u32 lanes;                  /* bit l: lane l's group had ended when it was noted */
    u32 lane;                   /* the lane owner and stream are of */
    const void *owner;          /* the WDDM device of the job that was running; NULL: not known */
    u64 stream;                 /* that DMA buffer's first stream, 0 none */
    u32 in_stream;              /* addr is inside one of that buffer's streams */
};
struct csf_wddm_gone {
    u64 va, pages, at_us;
};

/* One process's view of the GPU (process_as, docs/GPU-PROCESS-AS.md): page
 * tables that hold the allocations its devices opened, each at the address
 * it has for everyone, and a group per lane, made when first needed. */
struct csf_wddm_view {
    u64 va;                     /* csf_wddm_map's */
    u32 refs;                   /* devices of the process that opened it */
};
struct csf_wddm_space {
    struct csf_wddm_space *next;
    const void *key;            /* the process (its id: the fault log says it) */
    u32 users;                  /* its devices; 0: only waits for a full reset */
    u32 vm_id;                  /* 0: nothing of it has needed the GPU yet */
    u32 group[CSF_WDDM_LANES];
    u64 used[CSF_WDDM_LANES];   /* use_clock when it last got work */
    struct csf_wddm_view *views;    /* sorted by va */
    u32 nviews, cap;
};
struct csf_wddm_owner {
    struct csf_wddm_owner *next;
    const void *owner;          /* the WDDM device */
    struct csf_wddm_space *space;
};

struct csf_wddm_heap {
    u32 handle;
    const void *owner;
};

struct csf_wddm {
    struct csf_dev *d;
    const struct csf_os *os;
    const u8 *fw;               /* kept by the caller for the life of this */
    usize fw_size;
    struct csf_file f;
    int file_open;
    int ended;                  /* csf_wddm_fini ran: nothing starts again until csf_wddm_init */
    u32 vm_id, group;           /* group: the normal lane's */
    u32 high_group;             /* the high lane's, 0 with one lane */
    u32 lanes;                  /* 1 or 2: csf_wddm_set_lanes */
    u32 nodes;                  /* 1 or 2: csf_wddm_set_nodes */
    u32 state;
    /* Set by the caller after csf_wddm_init, or NULL: a DMA buffer's work
     * is done; its fence waits for the ones before it. From csf_wddm_poll. */
    void (*finished)(u32 fence, u32 lane, u32 node);

    struct csf_wddm_sub q[CSF_WDDM_DEPTH];
    u32 head, count;
    u64 pin;                    /* the normal lane's seqno every later fence waits for, 0 since the last reset */
    u32 last_submitted, last_completed;     /* node 0's */
    int any_completed;
    /* Per node: the newest fence submitted and reported done, and which
     * nodes reported since the last csf_wddm_poll or csf_wddm_recover
     * (bit n: node n). nreported: entries reported, not yet off the ring. */
    u32 node_submitted[CSF_WDDM_NODES], node_completed[CSF_WDDM_NODES];
    u32 done_mask, nreported;

    struct csf_wddm_map *maps;  /* sorted by va */
    u32 nmaps, cap;
    struct csf_wddm_heap heaps[CSF_HEAP_MAX];
    struct csf_wddm_client clients[CSF_WDDM_CLIENTS];
    u32 client_max;             /* set by the caller after csf_wddm_init; 0: no client groups */
    u32 client_serial;
    int full_next;              /* a client group's TERMINATE was not acknowledged */
    struct csf_mem hang;        /* csf_wddm_hang's stream, until the reset */
    u64 hang_va, hang_seqno;
    const void *hang_owner;     /* set by the caller after csf_wddm_hang: the device that asked */
    struct csf_mem probe;       /* csf_wddm_probe's stream and control word */
    u64 probe_va, probe_seqno;
    u32 probe_value;
    struct csf_wddm_space *probe_space;     /* whose VM probe_va is in; NULL: the shared one */

    /* csf_wddm_set_process_as: an address space per process. A lane's group
     * is then lane_space's (NULL: the shared VM's), and changes hands only
     * when everything started on the lane is done. */
    u32 process_as;
    struct csf_wddm_space *spaces;
    struct csf_wddm_owner *owners;
    struct csf_wddm_space *lane_space[CSF_WDDM_LANES];
    u64 use_clock;

    /* The fault log: set fault_log after csf_wddm_init. fault_n counts
     * every fault noted; the first CSF_WDDM_FAULT_RECS are kept, and the
     * last one. */
    u32 fault_log;
    u32 fault_n, fault_where[CSF_FAULT_WHERES], fault_access[4], fault_past;
    struct csf_wddm_fault faults[CSF_WDDM_FAULT_RECS], fault_last;
    struct csf_wddm_gone gone[CSF_WDDM_FAULT_GONE];
    u32 gone_next, gone_n;
    u32 fault_noted;            /* d->mmu_faults when the last one was noted */

    /* Counters. */
    u32 reset_gen, resets_group, resets_full, reset_failures;
    u32 submits, jobs, completions, refused, hung_seen;
    u32 cs_faults_seen, mmu_faults_seen, hangs, probes;
    u32 stale;                  /* DMA buffers not run: built before the last reset */
    u32 recoveries;             /* groups replaced by csf_wddm_recover, without a TDR */
    /* CSF_WDDM_FLUSH_*: set by the caller after csf_wddm_init. */
    u32 flush_mode;
    /* Fault isolation (the setting CsfIsolate, docs/SETTINGS.md): set by
     * the caller after csf_wddm_init. 0: a reset moves reset_gen, and every
     * device's contexts start again. 1: a group reset moves only the
     * generation of the device whose job was running (lost[]), the others'
     * contexts and queued work go on. A full reset always moves reset_gen. */
    u32 isolate;
    struct csf_wddm_lost lost[CSF_WDDM_OWNERS];
    u32 resets_engine;          /* csf_wddm_reset_engine that kept the firmware */
    u32 isolated;               /* resets that moved one device's generation only */
    u32 replayed;               /* DMA buffers csf_wddm_recover put on the new group again */
    u32 lane_jobs[CSF_WDDM_LANES];
    u32 clients_made, clients_refused;
    u32 clients_lost;           /* ended by a reset that was not for them */
    u32 client_jobs;            /* also counted in jobs */
    u32 client_dropped;         /* DMA buffers for a client group that had ended or gone */

    /* Preemption by CSG SUSPEND (G610Csg 2): set by the caller. */
    u32 preempt;
    struct csf_wddm_pre pre[CSF_WDDM_DEPTH];
    u32 npre;
    u32 preempts, preempt_handed_back, preempt_resubmits, preempt_orphans;
    u32 preempt_suspends, preempt_suspend_fails, preempt_resumes, preempt_resume_fails;
    u32 preempt_not_now;        /* csf_group_suspend said -MK_EBUSY */
    u32 preempt_max_us;         /* the longest csf_wddm_preempt */
    u32 preempt_giveup[CSF_WDDM_GIVEUPS];   /* not done when given up, by why */
    u32 preempt_expired_done;   /* done when given up: nothing lost */
    u32 preempt_dropped;        /* not done, on a lane that was ended: run anew when they come */
    u32 preempt_lane_ends;      /* groups ended by a give-up */
    u32 preempt_jobless;        /* handed back with no jobs: not parked */
    u32 preempt_resubmit_max_us;    /* the longest from hand-back to its resubmission */
    u32 lane_end;               /* lanes a give-up marked, for lanes_end */
    u32 space_switches;         /* a lane went from one process to another */
    u32 space_evicts;           /* idle groups suspended for another's slot or AS */
    u32 space_no_owner;         /* DMA buffers of a device nobody announced: not run */
    u32 space_refused;          /* DMA buffers not run: no memory or page tables for the process */
    u32 space_reboots;          /* full resets asked for by a failed AS command or group start */
    u32 nspaces;
    u64 resume_busy_since[CSF_WDDM_LANES];  /* a resume found no free slot since then */
};

/* Every job's start flush is made: LATEST_FLUSH_ID is not passed, so the
 * GPU never skips it. */
#define CSF_WDDM_FLUSH_NO_SKIP  0x1u

/* csf_wddm_probe's answer. */
struct csf_wddm_probe {
    u64 pte;                    /* the level 3 entry for va (0: not mapped) */
    u64 rec_pa;                 /* the page maliwddm gave for va, with va's offset (0: none) */
    u32 control;                /* the job's store into its own buffer: ~value once it ran */
    int done;                   /* the job has completed */
};

/* csf_init with the firmware, then the file, the VM and the group. 0 or a
 * negative errno. Not under the lock (csf_init's rule). */
int csf_wddm_init(struct csf_wddm *w, struct csf_dev *d, const struct csf_os *os, const u8 *fw,
                  usize fw_size);
void csf_wddm_fini(struct csf_wddm *w);

/* Two lanes (n 2) or one (n 1). With two, the high lane's group is made
 * now (and again at every reset). 0, or the errno of the group: the
 * backend stays at one lane. */
int csf_wddm_set_lanes(struct csf_wddm *w, u32 n);

/* An address space per process, for good: after csf_wddm_init, before any
 * device, and not with preempt. Sets isolate. 0 or a negative errno. */
int csf_wddm_set_process_as(struct csf_wddm *w);
/* With process_as (without it these do nothing and return 0): the WDDM
 * device owner is a device of the process key, until csf_wddm_owner_gone.
 * Then which allocations (by csf_wddm_map's va, mapped now or not) its
 * process may reach: opens and closes count per process. forget: the
 * allocation is gone, whatever is still open. */
int csf_wddm_join(struct csf_wddm *w, const void *owner, const void *key);
int csf_wddm_open(struct csf_wddm *w, const void *owner, u64 va);
void csf_wddm_close(struct csf_wddm *w, const void *owner, u64 va);
void csf_wddm_forget(struct csf_wddm *w, u64 va);

/* The VM the allocations go into, for its user range (with process_as the
 * shared VM, which holds none). */
struct csf_vm *csf_wddm_vm(struct csf_wddm *w);

/* An allocation's pages at va (in the user range). A mapping already at va
 * is replaced. flags are CSF_BIND_MAP_*. */
int csf_wddm_map(struct csf_wddm *w, u64 va, const u64 *pa, u64 pages, u32 flags);
void csf_wddm_unmap(struct csf_wddm *w, u64 va);

/* One DMA buffer: its jobs go on the queue now. -MK_EBUSY when
 * CSF_WDDM_DEPTH are in flight, -MK_EINVAL for a bad command. A job the
 * core refuses because the group has ended is accepted here and completes
 * at csf_wddm_recover (or the TDR's reset). A buffer with a command whose
 * gen is from before the last reset runs nothing (stale): its UMD context
 * is being made again, and its tiler heap may be gone. */
int csf_wddm_submit(struct csf_wddm *w, u32 fence, const struct csf_wddm_cmd *cmds, u32 n);
/* The same, from a WDDM device (owner): its gen is checked against that
 * device's generation (csf_wddm_gen). */
int csf_wddm_submit_owned(struct csf_wddm *w, u32 fence, const void *owner, const struct csf_wddm_cmd *cmds,
                          u32 n);
/* The one submission every other is: from the WDDM device owner and its
 * context ctx (both NULL for paging buffers), at priority prio (0 normal,
 * 1 high: the high lane when there are two). The commands are copied
 * (csf_wddm_recover replays them with isolate). With preempt set, a buffer
 * of ctx that a preemption handed back and that comes again with the same
 * commands is not run again: its jobs are still in the suspended ring, and
 * the new fence completes with them. */
int csf_wddm_submit_full(struct csf_wddm *w, u32 fence, u32 prio, const void *owner, const void *ctx,
                         const struct csf_wddm_cmd *cmds, u32 n);
/* A buffer whose commands name a client group (all the same one, and
 * owner's) runs there whatever prio says; preempt does not know these. */
/* Shorter forms of it, for the tests. */
int csf_wddm_submit_prio(struct csf_wddm *w, u32 fence, u32 prio, const struct csf_wddm_cmd *cmds, u32 n);
int csf_wddm_submit_ctx(struct csf_wddm *w, u32 fence, u32 prio, const void *ctx,
                        const struct csf_wddm_cmd *cmds, u32 n);

/* dxgkrnl's preemption request (DxgkDdiPreemptCommand), at the cut: every
 * submission not done yet is handed back. Each lane with work left is
 * suspended first (CSG SUSPEND), so nothing of what is handed back runs
 * until it is submitted again; the caller then reports DMA_PREEMPTED with
 * the last completed fence. Call csf_wddm_poll first, for the fences that
 * are done. Returns the number handed back (0 if nothing was queued).
 * Negative: nothing is handed back and the submissions stay queued, so
 * DMA_PREEMPTED must wait until they are done (the M4 answer, at idle):
 * -MK_EBUSY when a group may not be suspended now (csf_group_suspend; ask
 * again after a csf_service), -MK_ETIMEDOUT when a lane's SUSPEND was not
 * acknowledged: that group is ended, for the worker's recovery or
 * dxgkrnl's TDR. */
int csf_wddm_preempt(struct csf_wddm *w);

/* The WDDM context is gone: what a preemption handed back of it will not
 * come again. */
void csf_wddm_context_gone(struct csf_wddm *w, const void *ctx);

/* The reset generation the escape reports to owner (MW_ESCAPE_CSF_DATA
 * ResetGen): reset_gen, plus the device's own losses with isolate. */
u32 csf_wddm_gen(const struct csf_wddm *w, const void *owner);

/* Interrupts and timeouts: csf_service, then the submissions that are done.
 * 1 and *fence (the newest done) if any completed since the last call. */
int csf_wddm_poll(struct csf_wddm *w, u32 *fence);

/* Submissions not done yet: all, or one node's. */
u32 csf_wddm_busy(const struct csf_wddm *w);
u32 csf_wddm_busy_node(const struct csf_wddm *w, u32 node);

/* Two nodes (n 2: the high lane is node 1) or one. dxgkrnl was told of the
 * nodes before the groups were made: without the high lane's group both
 * run on the normal one, and one node's engine reset fails.
 * Only while nothing is queued. */
int csf_wddm_set_nodes(struct csf_wddm *w, u32 n);

/* csf_wddm_submit_full on a node: with two nodes, node 1's buffers run on
 * the high lane and node 0's on the normal one, whatever prio says. */
int csf_wddm_submit_node(struct csf_wddm *w, u32 fence, u32 node, u32 prio, const void *owner,
                         const void *ctx, const struct csf_wddm_cmd *cmds, u32 n);

/* A TDR: every submission is dropped, the group ended and made again (or
 * the MCU rebooted). 0, or a negative errno if the GPU could not be brought
 * back (CSF_WDDM_DEAD). */
int csf_wddm_reset(struct csf_wddm *w);

/* DxgkDdiResetEngine with isolate (Microsoft Learn: DxgkDdiResetEngine,
 * "TDR changes in Windows 8"): the group is ended and made again, the
 * firmware kept. Every submission is dropped (dxgkrnl resubmits what came
 * after the aborted one). *aborted is the fence of the oldest submission
 * not done (the one the stream was running: jobs run one after the other),
 * 0 if none; its device's generation moves on, nobody else's. 0, or
 * -MK_EIO when the TERMINATE was not acknowledged or the new group did not
 * start: then nothing more is done here, and the caller fails the DDI so
 * that dxgkrnl resets the adapter (csf_wddm_reset, the MCU again). */
/* With two lanes both groups are made again; *aborted is the oldest
 * submission not done on either, and the running job of its lane is the
 * one blamed. A job the other lane was running is cut short by this: its
 * device's generation moves on too. */
/* Client groups count too: the oldest not done may be one's, and then its
 * device is blamed. A client group with work queued cannot run it again
 * (its streams keep state in the queues' registers), so it ends in any
 * case and its device's generation moves on; an idle one stays. */
int csf_wddm_reset_engine(struct csf_wddm *w, u32 *aborted);
/* The same for one node of two (DxgkDdiResetEngine names one node): only
 * that node's lane (and, for node 0, the client groups) is made again and
 * only its submissions are dropped; the other node goes on. */
int csf_wddm_reset_engine_node(struct csf_wddm *w, u32 node, u32 *aborted);

/* The queues of client group handle if it is owner's, else 0. Without the
 * lock: an entry of owner's is only made and destroyed by owner's own calls
 * (or a reset, after which csf_wddm_submit_full finds nothing). */
u32 csf_wddm_client_queues(const struct csf_wddm *w, const void *owner, u32 handle);

/* A client group of owner's ended by itself or had a stream dropped. Without
 * the lock, as above. */
int csf_wddm_client_lost(const struct csf_wddm *w, const void *owner);

/* MW_CSF_OP_GROUP: 0, or -MK_EINVAL when owner has no such group (any more). */
s32 csf_wddm_client_count(const struct csf_wddm *w, const void *owner, u32 handle,
                          struct csf_wddm_client *out);

/* DxgkDdiRender took n streams for the group. Without the lock: one device's
 * renders come one at a time. */
void csf_wddm_client_rendered(struct csf_wddm *w, const void *owner, u32 handle, u32 n);

/* MW_CSF_OP_DRM: DEV_QUERY, TILER_HEAP_CREATE, TILER_HEAP_DESTROY,
 * VM_GET_STATE, and GROUP_CREATE, GROUP_DESTROY and GROUP_GET_STATE for
 * client groups (-MK_EPERM while client_max is 0 or preempt is set: a
 * preemption hands back what is not done, and only a lane's work can be
 * taken up again). owner is the WDDM device the request came from. */
s32 csf_wddm_drm(struct csf_wddm *w, const void *owner, u32 nr, u8 *b, usize len);

/* A test of the TDR path (docs/G610-M4.md): a job that never finishes, a
 * SYNC_WAIT64 on a word nothing writes, goes on the queue now, so every
 * fence after it waits until dxgkrnl's TDR resets the group. 0 or a
 * negative errno. */
int csf_wddm_hang(struct csf_wddm *w);

/* Where does the GPU write va? (docs/G610-M4.md, m5test csf probe) The
 * page table entry and maliwddm's page for va now, and a job on the queue
 * that stores value at va and ~value in a buffer of its own (the control).
 * csf_wddm_probe_done says when it has run (then flush the GPU's caches and
 * read va's page from the CPU). 0 or a negative errno; -MK_EFAULT (and no
 * job) when va has no page table entry. */
int csf_wddm_probe(struct csf_wddm *w, u64 va, u32 value, struct csf_wddm_probe *out);
int csf_wddm_probe_done(struct csf_wddm *w, struct csf_wddm_probe *out);

/* The group ended by itself (a CS fatal error, an MMU fault, the core's job
 * timeout): it is reset now (csf_wddm_reset) instead of when dxgkrnl's TDR
 * comes. Every submission still queued is done: the GPU no longer runs any
 * of it. 1 and *fence (the newest submitted) if any was queued, else 0;
 * nothing happens unless the group has ended (CSF_WDDM_HUNG). reset_gen
 * moves on, so the UMD starts its contexts again, as after a TDR.
 * With isolate, after a group reset that kept the firmware: the
 * submissions up to the one that was running are done (*fence is its
 * fence), only its device's generation moves on, and the ones after it
 * run again on the new group (the guilty device's are stale and run
 * nothing). */
/* With two lanes and isolate, only the lanes whose group ended are reset;
 * each replays its own later submissions, and the other lane goes on. A
 * client group goes on too, unless it ended with them (an MMU fault: one
 * VM): it is destroyed, and its device's generation moves on. One that ended
 * by itself alone needs no recovery: its submissions are done, and
 * GROUP_GET_STATE says it. */
int csf_wddm_recover(struct csf_wddm *w, u32 *fence);

/* The device is gone: its client groups and heaps go too. */
void csf_wddm_owner_gone(struct csf_wddm *w, const void *owner);

#endif
