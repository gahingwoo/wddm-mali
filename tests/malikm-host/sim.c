// SPDX-License-Identifier: GPL-2.0
/*
 * A Mali-G52 small enough to check malikm against: the registers the driver
 * touches, an MMU that walks the driver's Mali LPAE tables exactly as the
 * hardware would (and faults where it would), for each address space with
 * the tables it had at the last UPDATE and a TLB that only a flush empties,
 * and a job manager that
 * runs WRITE_VALUE jobs, and fragment jobs of a given number of tiles that
 * can be soft-stopped part way and resumed from JS_TAIL. Physical addresses are host addresses.
 */
#include <stdio.h>
#include <unistd.h>
#include "mock/ntddk.h"
#include "../../drivers/malikm/malikm.h"
#include "sim.h"

ULONG sim_regs[0x20000 / 4];
unsigned sim_delay_us;
ULONG64 sim_timestamp;
int sim_timestamp_on;
struct sim_stats sim;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static ULONG job_raw, mmu_raw, gpu_raw;
static int as_locked[16];
static ULONG64 as_root[16];                    /* TRANSTAB at the last UPDATE */
int sim_spaces;
unsigned sim_reset_fails;       /* 1: no reset completes */
ULONG sim_tile_budget;

/* A slot's chain while it is on the "GPU". A chain runs synchronously when
 * it is started, except a fragment job given more tiles than sim_tile_budget:
 * it stays active, part done, until sim_run() gives it more or a stop
 * arrives, which is how a long job and a stop meeting it are modelled. */
static struct {
    int active;
    ULONG64 jc;                                /* the job being run */
    ULONG tile;                                /* its next tile */
    int flag;                                  /* JOB_CHAIN_FLAG it was started with */
    unsigned as;                               /* its address space */
} slot_state[3];

#define R(o) sim_regs[(o) / 4]

/* What a job has looked up. */
static struct tlb {
    int valid;
    unsigned as;
    ULONG64 page, leaf;
} tlb[1024];

static void as_reset(void)
{
    memset(tlb, 0, sizeof(tlb));
    memset(as_root, 0, sizeof(as_root));
    memset(as_locked, 0, sizeof(as_locked));
}

/* The locked region: log2 of its size, less one, in the low bits. */
static void as_flush(unsigned as)
{
    ULONG64 l = ((ULONG64)R(AS_REGS(as) + AS_LOCKADDR_HI) << 32) | R(AS_REGS(as) + AS_LOCKADDR_LO);
    unsigned shift = (l & 63) + 1;
    ULONG64 start = l & ~63ull;

    for (int i = 0; i < 1024; i++)
        if (tlb[i].valid && tlb[i].as == as &&
            (shift >= 64 || (tlb[i].page << 12) >> shift == start >> shift))
            tlb[i].valid = 0;
}

void sim_reset(void)
{
    memset(sim_regs, 0, sizeof(sim_regs));
    memset(&sim, 0, sizeof(sim));
    job_raw = mmu_raw = gpu_raw = 0;
    memset(slot_state, 0, sizeof(slot_state));
    as_reset();
    sim_tile_budget = 0;
    R(GPU_ID) = 0x74021000;
    R(GPU_L2_FEATURES) = 0x07120206;
    R(GPU_CORE_FEATURES) = 0x2;
    R(GPU_TILER_FEATURES) = 0x209;
    R(GPU_MEM_FEATURES) = 0x1;
    R(GPU_MMU_FEATURES) = 0x2823;
    R(GPU_AS_PRESENT) = 0xff;
    R(GPU_JS_PRESENT) = 0x7;
    R(GPU_SHADER_PRESENT_LO) = 0x7;
    R(GPU_TILER_PRESENT_LO) = 0x1;
    R(GPU_L2_PRESENT_LO) = 0x1;
}

/* The GPU was without power (a hibernation): every register has its reset
 * value, nothing runs, no interrupt is unmasked, no core is on, no address
 * space has tables. Not a reset the driver asked for: the statistics and
 * the memory the page tables are in stay. */
void sim_power_cycle(void)
{
    struct sim_stats keep = sim;
    ULONG shader = R(GPU_SHADER_PRESENT_LO), budget = sim_tile_budget;

    pthread_mutex_lock(&lock);
    sim_reset();
    R(GPU_SHADER_PRESENT_LO) = shader;
    sim = keep;
    sim_tile_budget = budget;
    pthread_mutex_unlock(&lock);
}

/* RK3576: the values above, read on the board at M3. RK3566:
 * the Mali-G52 1-Core-2EE of mainline's rk356x node (810028668c6d), one
 * shader core and one L2. Its GPU_ID is 0x7402 r1p0 (Mesa's "G52 r1"),
 * as Panfrost read it on the TaishanPi 1M (2026-12-13); every other
 * register is taken as the RK3576's. */
void sim_reset_soc(ULONG soc)
{
    sim_reset();
    if (soc == MK_SOC_RK3566)
        R(GPU_SHADER_PRESENT_LO) = 0x1;
}

/* Walk an address space's tables. Returns the host address, or NULL. */
void *sim_walk(unsigned as, ULONG64 va, int write, ULONG64 *leaf)
{
    ULONG64 t = as_root[as];
    if ((t & 3) != 3)
        return NULL;                           /* not in table mode */
    ULONG64 *table = (ULONG64 *)(uintptr_t)(t & 0xFFFFFFFFF000ull);
    for (int lvl = 0; lvl < 4; lvl++) {
        ULONG64 e = table[(va >> (39 - 9 * lvl)) & 511];
        if (lvl < 3) {
            if ((e & 3) != 3)
                return NULL;
            table = (ULONG64 *)(uintptr_t)(e & 0xFFFFFFFFF000ull);
            continue;
        }
        /* Mali LPAE leaf: type 1 at level 3, read 0x40, write 0x80. */
        if ((e & 3) != 1 || !(e & 0x40) || (write && !(e & 0x80)))
            return NULL;
        if (leaf)
            *leaf = e;
        return (char *)(uintptr_t)(e & 0xFFFFFFFFF000ull) + (va & 0xFFF);
    }
    return NULL;
}

void *sim_translate(ULONG64 va, int write, ULONG64 *leaf)
{
    return sim_walk(0, va, write, leaf);
}

/* The same for a job: through the TLB. */
static void *look_up(unsigned slot, ULONG64 va)
{
    unsigned as = slot_state[slot].as;
    ULONG64 page = va >> 12, leaf = 0;
    struct tlb *e = &tlb[(page * 7 + as) & 1023];

    if (!e->valid || e->as != as || e->page != page) {
        if (!sim_walk(as, va, 1, &leaf))
            return NULL;
        e->valid = 1;
        e->as = as;
        e->page = page;
        e->leaf = leaf;
    }
    return (char *)(uintptr_t)(e->leaf & 0xFFFFFFFFF000ull) + (va & 0xFFF);
}

static void mmu_fault(unsigned slot, ULONG64 va)
{
    unsigned as = slot_state[slot].as;

    mmu_raw |= 1u << as;
    R(AS_REGS(as) + AS_FAULTSTATUS) = 0xC1;    /* translation fault */
    R(AS_REGS(as) + AS_FAULTADDRESS_LO) = (ULONG)va;
    R(AS_REGS(as) + AS_FAULTADDRESS_HI) = (ULONG)(va >> 32);
    sim.faults++;
}


static void finish(unsigned slot, ULONG status, int error)
{
    ULONG base = JS_SLOT(slot);
    slot_state[slot].active = 0;
    R(base + JS_STATUS) = status;
    job_raw |= error ? 1u << (16 + slot) : 1u << slot;
}

/* Run the slot's chain from slot_state[slot].jc for at most Budget tiles
 * (0: no limit). Returns 0 when it completed, 1 when it is still active,
 * -1 on an MMU fault (the job then stalls, as on hardware, until the driver
 * resets). */
static int run_chain(unsigned slot, ULONG budget)
{
    ULONG64 jc = slot_state[slot].jc;
    ULONG used = 0;

    for (int n = 0; jc && n < 64; n++) {
        volatile ULONG *h = look_up(slot, jc);
        if (!h || !look_up(slot, jc + 63)) {
            mmu_fault(slot, jc);
            return -1;
        }
        R(JS_SLOT(slot) + JS_HEAD_LO) = (ULONG)jc;
        R(JS_SLOT(slot) + JS_HEAD_HI) = (ULONG)(jc >> 32);
        ULONG type = (h[4] >> 1) & 0x7f;
        if (type == 2) {                       /* WRITE_VALUE */
            ULONG64 target = ((ULONG64)h[9] << 32) | h[8];
            ULONG *dst = look_up(slot, target);
            if (!dst) {
                mmu_fault(slot, target);
                return -1;
            }
            if (h[10] != 6)                    /* only immediate 32 */
                return -1;
            if (sim_delay_us)
                usleep(sim_delay_us);
            *dst = h[12];
            sim.writes++;
        } else if (type == 9) {                /* FRAGMENT, as the simulator has it */
            /* Words 8-9: a ULONG per tile, each tile adds 1 to its own;
             * word 10: tiles. A stopped job continues from its first
             * incomplete task, as the job header says. */
            ULONG64 target = ((ULONG64)h[9] << 32) | h[8];
            ULONG tiles = h[10];
            ULONG t = slot_state[slot].tile;
            if (h[0] == JS_STATUS_STOPPED && t == 0)
                t = h[1];
            for (; t < tiles; t++) {
                if (budget && used == budget) {
                    slot_state[slot].jc = jc;
                    slot_state[slot].tile = t;
                    return 1;
                }
                ULONG *dst = look_up(slot, target + 4ull * t);
                if (!dst) {
                    mmu_fault(slot, target + 4ull * t);
                    return -1;
                }
                (*dst)++;
                used++;
                sim.tiles++;
            }
        }
        slot_state[slot].tile = 0;
        h[0] = JS_STATUS_DONE;                 /* exception status */
        h[1] = 0;
        jc = ((ULONG64)h[7] << 32) | h[6];
    }
    return 0;
}

static void run(unsigned slot, ULONG budget)
{
    int r = run_chain(slot, budget);
    if (r == 0)
        finish(slot, JS_STATUS_DONE, 0);
    else if (r < 0)
        slot_state[slot].active = 0;           /* stalled on the fault */
}

static void start_slot(unsigned slot)
{
    ULONG base = JS_SLOT(slot);
    ULONG64 jc = ((ULONG64)R(base + JS_HEAD_NEXT_HI) << 32) | R(base + JS_HEAD_NEXT_LO);
    ULONG cfg = R(base + JS_CONFIG_NEXT);

    sim.jobs[slot]++;
    if ((!sim_spaces && (cfg & 0xf) != 0) || !(cfg & (3u << 8)) || !(cfg & (3u << 12)))
        sim.bad_config++;                      /* AS0 and both cache flushes */
    if (R(base + JS_AFFINITY_NEXT_LO) != R(GPU_SHADER_PRESENT_LO))
        sim.bad_config++;
    if (as_locked[cfg & 0xf])
        sim.started_while_locked++;
    if (slot_state[slot].active)
        sim.started_while_active++;            /* this driver never queues a second chain */
    slot_state[slot].active = 1;
    slot_state[slot].jc = jc;
    slot_state[slot].tile = 0;
    slot_state[slot].as = cfg & 0xf;
    slot_state[slot].flag = (cfg & JS_CONFIG_JOB_CHAIN_FLAG) != 0;
    R(base + JS_STATUS) = JS_STATUS_ACTIVE;
    run(slot, sim_tile_budget);
}

/* JS_COMMAND: soft and hard stops of the active chain. */
static void slot_command(unsigned slot, ULONG v)
{
    ULONG base = JS_SLOT(slot);
    int soft = v == JS_COMMAND_SOFT_STOP || v == JS_COMMAND_SOFT_STOP_0 || v == JS_COMMAND_SOFT_STOP_1;
    int hard = v == JS_COMMAND_HARD_STOP || v == JS_COMMAND_HARD_STOP_0 || v == JS_COMMAND_HARD_STOP_1;
    int want = v == JS_COMMAND_SOFT_STOP_1 || v == JS_COMMAND_HARD_STOP_1;

    if (!soft && !hard)
        return;
    if (!slot_state[slot].active || ((v >= JS_COMMAND_SOFT_STOP_0) && want != slot_state[slot].flag)) {
        sim.stops_ignored++;
        return;
    }
    if (soft) {
        ULONG64 jc = slot_state[slot].jc;
        volatile ULONG *h = look_up(slot, jc);
        h[0] = JS_STATUS_STOPPED;
        h[1] = slot_state[slot].tile;          /* first incomplete task */
        R(base + JS_HEAD_LO) = R(base + JS_TAIL_LO) = (ULONG)jc;
        R(base + JS_HEAD_HI) = R(base + JS_TAIL_HI) = (ULONG)(jc >> 32);
        sim.soft_stops++;
        finish(slot, JS_STATUS_STOPPED, 1);
    } else {
        sim.hard_stops++;
        finish(slot, JS_STATUS_TERMINATED, 1);
    }
}

void sim_run(unsigned slot, ULONG tiles)
{
    pthread_mutex_lock(&lock);
    if (slot_state[slot].active)
        run(slot, tiles);
    pthread_mutex_unlock(&lock);
}

ULONG READ_REGISTER_ULONG(volatile ULONG *p)
{
    uintptr_t off = (uintptr_t)p - (uintptr_t)sim_regs;
    if (off >= sizeof(sim_regs)) {
        mock_note_read(p);
        return *p;
    }
    pthread_mutex_lock(&lock);
    ULONG v;
    switch (off) {
    case GPU_INT_RAWSTAT: v = gpu_raw; break;
    case GPU_INT_STAT:    v = gpu_raw & R(GPU_INT_MASK); break;
    case JOB_INT_RAWSTAT: v = job_raw; break;
    case JOB_INT_STAT:    v = job_raw & R(JOB_INT_MASK); break;
    case MMU_INT_RAWSTAT: v = mmu_raw; break;
    case MMU_INT_STAT:    v = mmu_raw & R(MMU_INT_MASK); break;
    /* Every read of the low half is one tick; it stands still until started. */
    case GPU_TIMESTAMP_LO: v = (ULONG)(sim_timestamp += sim_timestamp_on); break;
    case GPU_TIMESTAMP_HI: v = (ULONG)(sim_timestamp >> 32); break;
    case JOB_INT_JS_STATE:
        v = 0;
        for (unsigned i = 0; i < 3; i++)
            v |= slot_state[i].active ? 1u << i : 0;
        break;
    default:              v = sim_regs[off / 4]; break;
    }
    pthread_mutex_unlock(&lock);
    return v;
}

static void as_command(unsigned as, ULONG v)
{
    if (v == AS_COMMAND_UPDATE) {
        as_root[as] = ((ULONG64)R(AS_REGS(as) + AS_TRANSTAB_HI) << 32) | R(AS_REGS(as) + AS_TRANSTAB_LO);
        sim.as_updates++;
    } else if (v == AS_COMMAND_LOCK) {
        as_locked[as] = 1;
    } else if (v == AS_COMMAND_FLUSH_PT || v == AS_COMMAND_FLUSH_MEM) {
        if (!as_locked[as])
            sim.flush_without_lock++;
        else
            as_flush(as);
        as_locked[as] = 0;                     /* a flush unlocks */
        sim.flushes++;
    }
}

void WRITE_REGISTER_ULONG(volatile ULONG *p, ULONG v)
{
    uintptr_t off = (uintptr_t)p - (uintptr_t)sim_regs;
    if (off >= sizeof(sim_regs)) {
        *p = v;
        return;
    }
    pthread_mutex_lock(&lock);
    switch (off) {
    case GPU_CMD:
        if ((v == GPU_CMD_SOFT_RESET || v == GPU_CMD_HARD_RESET) && sim_reset_fails) {
            /* a GPU that does not answer: the reset never completes */
        } else if (v == GPU_CMD_SOFT_RESET || v == GPU_CMD_HARD_RESET) {
            gpu_raw |= GPU_IRQ_RESET_COMPLETED;
            job_raw = mmu_raw = 0;
            memset(slot_state, 0, sizeof(slot_state));
            as_reset();
            for (unsigned a = 0; a < 16; a++)
                memset(&R(AS_REGS(a)), 0, 0x40);
            R(L2_READY_LO) = R(SHADER_READY_LO) = R(TILER_READY_LO) = 0;
            sim.resets++;
            sim_timestamp_on = 0;
        } else if (v == GPU_CMD_CYCLE_COUNT_START) {
            sim_timestamp_on = 1;
        }
        break;
    case GPU_INT_CLEAR: gpu_raw &= ~v; break;
    case JOB_INT_CLEAR: job_raw &= ~v; break;
    case MMU_INT_CLEAR: mmu_raw &= ~v; break;
    case L2_PWRON_LO:     R(L2_READY_LO) |= v; break;
    case SHADER_PWRON_LO: R(SHADER_READY_LO) |= v; break;
    case TILER_PWRON_LO:  R(TILER_READY_LO) |= v; break;
    default:
        if (off >= AS0 && off < AS_REGS(16) && (off & 0x3F) == AS_COMMAND) {
            as_command((off - AS0) / 0x40, v);
            break;
        }
        sim_regs[off / 4] = v;
        for (unsigned s = 0; s < 3; s++) {
            if (off == JS_SLOT(s) + JS_COMMAND_NEXT && v == JS_COMMAND_START) {
                if (!R(L2_READY_LO) || !R(SHADER_READY_LO))
                    sim.started_unpowered++;
                start_slot(s);
            }
            if (off == JS_SLOT(s) + JS_COMMAND)
                slot_command(s, v);
        }
        break;
    }
    pthread_mutex_unlock(&lock);
}
