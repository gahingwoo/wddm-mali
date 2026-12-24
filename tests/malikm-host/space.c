/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * An address space for each process (drivers/common/malispace.c) on the
 * simulated G52, whose address spaces have TLBs that only a flush empties:
 * a job reaches what its process has open and nothing else, whichever AS it
 * is given, after evictions, resets, pages that move and processes that go.
 */
#include <stdio.h>
#include <string.h>
#include "mock/ntddk.h"
#include "../../drivers/common/malispace.h"
#include "sim.h"

extern int mock_contig_left;
static int checks, fails;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; if (fails < 30) { \
    printf("FAIL line %d: %s: ", __LINE__, #c); printf(__VA_ARGS__); printf("\n"); } } } while (0)

static MK_GPU gpu;
static MK_SPACES sp;
static ULONG syncs;

static void sync_now(void *owner, MK_SYNC_FN fn, void *ctx)
{
    CHECK(owner == &gpu, "owner");
    syncs++;
    fn(ctx);
}

/* An allocation of the test's: pages of its own to be mapped to. */
#define PAGES 3
typedef struct {
    MK_RANGE r;
    void *mem;                  /* PAGES pages twice: where it is, and where it can move to */
    int at, mapped;
} buf;

static void pfns(const buf *b, PFN_NUMBER *p)
{
    for (int i = 0; i < PAGES; i++)
        p[i] = ((uintptr_t)b->mem >> 12) + (ULONG)(b->at * PAGES + i);
}

static ULONG *cpu(const buf *b, ULONG at)
{
    return (ULONG *)((char *)b->mem + b->at * PAGES * 4096 + at);
}

static void buf_new(buf *b)
{
    memset(b, 0, sizeof(*b));
    b->mem = aligned_alloc(4096, 2 * PAGES * 4096);
    memset(b->mem, 0, 2 * PAGES * 4096);
    CHECK(MkVaAlloc(&gpu, PAGES, FALSE, &b->r.Va), "va");
}

static NTSTATUS buf_map(buf *b)
{
    PFN_NUMBER p[PAGES];
    NTSTATUS st;

    pfns(b, p);
    st = MkRangeMap(&sp, &b->r, p, PAGES, FALSE);
    b->mapped = NT_SUCCESS(st);
    return st;
}

static void buf_unmap(buf *b)
{
    MkRangeUnmap(&sp, &b->r);
    b->mapped = 0;
}

static void buf_free(buf *b)
{
    MkRangeForget(&sp, &b->r);
    MkVaFree(&gpu, b->r.Va, PAGES);
    free(b->mem);
    memset(b, 0, sizeof(*b));
}

/* A job of s: a WRITE_VALUE in its own buffer (job) writing v at va. 1 done,
 * 0 a fault, after which the GPU is started again as the driver does. */
static int job(MK_SPACE *s, buf *own, ULONG64 va, ULONG v)
{
    ULONG *j = cpu(own, 2 * 4096), as, bits;

    memset(j, 0, 64);
    j[4] = 2 << 1;
    j[8] = (ULONG)va;
    j[9] = (ULONG)(va >> 32);
    j[10] = 6;
    j[12] = v;
    as = MkSpaceBind(&sp, s);
    CHECK(as != 0 && as < 16 && sp.Slot[as] == s && s->As == as, "AS %u", as);
    MkJobStartAs(&gpu, 1, own->r.Va + 2 * 4096, FALSE, as);
    (void)MkIsr(&gpu);
    bits = MkJobTakeStatus(&gpu, 1);
    if (bits == 2 && gpu.MmuIrqStatus == 0)
        return 1;
    CHECK(gpu.MmuIrqStatus == (LONG)(1u << as) && gpu.LastFaultAs == as && gpu.LastMmuFault == 0xC1,
          "fault in AS %u, seen in %u (0x%x)", as, gpu.LastFaultAs, (unsigned)gpu.MmuIrqStatus);
    gpu.MmuIrqStatus = 0;
    CHECK(MkGpuBringup(&gpu), "bringup");
    CHECK(s->As == 0, "a reset leaves no AS");
    return 0;
}

static void up(ULONG as_present)
{
    memset(&gpu, 0, sizeof(gpu));
    sim_reset_soc(MK_SOC_RK3576);
    sim_spaces = 1;
    sim_regs[GPU_AS_PRESENT / 4] = as_present;
    gpu.Soc = MkSocById(MK_SOC_RK3576);
    gpu.Regs = sim_regs;
    gpu.RegsLength = sizeof(sim_regs);
    CHECK(MkMmuInit(&gpu) == STATUS_SUCCESS && MkGpuInit(&gpu) == STATUS_SUCCESS, "init");
    CHECK(MkSpacesStart(&sp, &gpu, sync_now, &gpu) == ((as_present & ~1u) != 0), "start");
}

static void down(void)
{
    MkSpacesStop(&sp);
    CHECK(sp.List == NULL && sp.Count == 0, "%u spaces left", sp.Count);
    MkGpuStop(&gpu);
    MkMmuFree(&gpu);
}

static void two(void)
{
    MK_SPACE *a, *b;
    buf ja, jb, secret, both;

    printf("== two processes\n");
    up(0xff);
    a = MkSpaceJoin(&sp, 100);
    b = MkSpaceJoin(&sp, 200);
    CHECK(a && b && a != b && MkSpaceJoin(&sp, 100) == a && sp.Count == 2, "joins");
    buf_new(&ja); buf_new(&jb); buf_new(&secret); buf_new(&both);
    CHECK(MkSpaceOpen(&sp, a, &ja.r) == STATUS_SUCCESS && buf_map(&ja) == STATUS_SUCCESS, "a's");
    CHECK(MkSpaceOpen(&sp, b, &jb.r) == STATUS_SUCCESS && buf_map(&jb) == STATUS_SUCCESS, "b's");
    CHECK(MkSpaceOpen(&sp, b, &secret.r) == STATUS_SUCCESS && buf_map(&secret) == STATUS_SUCCESS, "secret");
    CHECK(MkSpaceOpen(&sp, a, &both.r) == STATUS_SUCCESS && buf_map(&both) == STATUS_SUCCESS, "both");
    /* opened after it was mapped */
    CHECK(MkSpaceOpen(&sp, b, &both.r) == STATUS_SUCCESS, "both, b");

    CHECK(job(b, &jb, secret.r.Va, 0x5ec2e7) == 1 && *cpu(&secret, 0) == 0x5ec2e7, "b writes its own");
    CHECK(job(a, &ja, ja.r.Va, 1) == 1 && *cpu(&ja, 0) == 1, "a writes its own");
    CHECK(job(a, &ja, secret.r.Va, 0xbad) == 0 && *cpu(&secret, 0) == 0x5ec2e7, "a cannot write b's");
    CHECK(gpu.LastFaultAddress == secret.r.Va, "0x%llx", (unsigned long long)gpu.LastFaultAddress);
    CHECK(job(b, &jb, secret.r.Va, 7) == 1 && *cpu(&secret, 0) == 7, "b goes on");
    CHECK(job(a, &ja, both.r.Va, 8) == 1 && *cpu(&both, 0) == 8, "shared, a");
    CHECK(job(b, &jb, both.r.Va + 4096, 9) == 1 && *cpu(&both, 4096) == 9, "shared, b");
    /* AS 0 has nothing in it. */
    CHECK(sim_translate(both.r.Va, 0, NULL) == NULL, "AS 0 is empty");

    /* Open twice in one process: gone with the second close. */
    CHECK(MkSpaceOpen(&sp, b, &both.r) == STATUS_SUCCESS, "again");
    MkSpaceClose(&sp, b, &both.r);
    CHECK(job(b, &jb, both.r.Va, 10) == 1, "one close of two");
    MkSpaceClose(&sp, b, &both.r);
    CHECK(job(b, &jb, both.r.Va, 11) == 0 && *cpu(&both, 0) == 10, "closed");
    CHECK(job(a, &ja, both.r.Va, 12) == 1 && *cpu(&both, 0) == 12, "a still has it");

    /* Pages that go, and come back elsewhere: nothing stale in the TLB. */
    buf_unmap(&both);
    CHECK(job(a, &ja, both.r.Va, 13) == 0 && *cpu(&both, 0) == 12, "not resident");
    CHECK(buf_map(&both) == STATUS_SUCCESS && job(a, &ja, both.r.Va, 14) == 1 && *cpu(&both, 0) == 14, "back");
    both.at = 1;
    CHECK(buf_map(&both) == STATUS_SUCCESS && job(a, &ja, both.r.Va, 15) == 1 && *cpu(&both, 0) == 15, "moved");
    both.at = 0;
    CHECK(*cpu(&both, 0) == 14, "the old pages are left alone");
    both.at = 1;

    /* b's last device: its tables go; the one AS it had is another's. */
    MkSpaceLeave(&sp, b);
    CHECK(sp.Count == 1, "b is gone");
    b = MkSpaceJoin(&sp, 300);
    CHECK(MkSpaceOpen(&sp, b, &jb.r) == STATUS_SUCCESS, "jb");
    CHECK(job(b, &jb, secret.r.Va, 16) == 0 && *cpu(&secret, 0) == 7, "a new process has none of it");
    /* a has two devices */
    MkSpaceLeave(&sp, a);
    CHECK(job(a, &ja, ja.r.Va, 17) == 1, "a's other device");
    MkSpaceLeave(&sp, a);
    buf_free(&ja); buf_free(&jb); buf_free(&secret); buf_free(&both);
    down();
}

/* More processes than address spaces. */
static void many(void)
{
    enum { N = 12 };
    MK_SPACE *s[N];
    buf b[N], late;
    ULONG binds;

    printf("== %d processes, 7 address spaces\n", N);
    up(0xff);
    for (int i = 0; i < N; i++) {
        s[i] = MkSpaceJoin(&sp, 1000 + (ULONG)i);
        buf_new(&b[i]);
        CHECK(MkSpaceOpen(&sp, s[i], &b[i].r) == STATUS_SUCCESS && buf_map(&b[i]) == STATUS_SUCCESS, "%d", i);
    }
    for (int round = 0; round < 5; round++)
        for (int i = 0; i < N; i++)
            CHECK(job(s[i], &b[i], b[i].r.Va, (ULONG)(round * 100 + i)) == 1 &&
                  *cpu(&b[i], 0) == (ULONG)(round * 100 + i), "%d", i);
    CHECK(sp.Evicts > N && sp.Binds == 5 * N, "binds %u, evicted %u", sp.Binds, sp.Evicts);
    /* The ones in use keep theirs. */
    for (int i = 0; i < 7; i++)
        CHECK(job(s[i], &b[i], b[i].r.Va, 1) == 1, "%d", i);
    binds = sp.Binds;
    for (int round = 0; round < 10; round++)
        for (int i = 0; i < 7; i++)
            CHECK(job(s[i], &b[i], b[i].r.Va, 1) == 1, "%d", i);
    CHECK(sp.Binds == binds, "%u binds for spaces that had one", sp.Binds - binds);
    /* Pages move while the process has no AS (11 ran longest ago). */
    CHECK(s[11]->As == 0, "11 has an AS");
    b[11].at = 1;
    CHECK(buf_map(&b[11]) == STATUS_SUCCESS && job(s[11], &b[11], b[11].r.Va, 77) == 1 &&
          *cpu(&b[11], 0) == 77, "moved");

    /* No memory for tables: mapped nowhere, not in the space before it. */
    buf_new(&late);
    late.r.Va += 3ull << 30;    /* a part of the space without tables yet */
    CHECK(MkSpaceOpen(&sp, s[0], &late.r) == STATUS_SUCCESS && MkSpaceOpen(&sp, s[1], &late.r) == STATUS_SUCCESS,
          "late");
    mock_contig_left = 2;       /* the first one's L2 and L3, not the second's */
    CHECK(buf_map(&late) == STATUS_INSUFFICIENT_RESOURCES && late.r.Pfn == NULL, "no memory");
    CHECK(job(s[0], &b[0], late.r.Va, 1) == 0 && job(s[1], &b[1], late.r.Va, 1) == 0, "nowhere");
    CHECK(buf_map(&late) == STATUS_SUCCESS && job(s[1], &b[1], late.r.Va, 5) == 1 && *cpu(&late, 0) == 5, "now");
    late.r.Va -= 3ull << 30;
    MkRangeForget(&sp, &late.r);
    buf_free(&late);
    for (int i = 0; i < N; i++)
        buf_free(&b[i]);
    down();                     /* the spaces go with it */
}

/* Everything in any order, against what is open and mapped. */
static ULONG seed = 1;
static ULONG rnd(ULONG n)
{
    seed = seed * 1103515245u + 12345u;
    return (seed >> 8) % n;
}

static void any_order(ULONG steps)
{
    enum { P = 11, B = 24 };
    MK_SPACE *s[P] = {0};
    int devs[P] = {0};
    static int open[P][B];
    buf own[P], b[B];
    ULONG good = 0, bad = 0;

    printf("== %u steps in any order\n", steps);
    memset(open, 0, sizeof(open));
    up(0x1f);                   /* four to lend */
    for (int i = 0; i < P; i++) {
        buf_new(&own[i]);
        CHECK(buf_map(&own[i]) == STATUS_SUCCESS, "own");
    }
    for (int i = 0; i < B; i++)
        buf_new(&b[i]);
    for (ULONG n = 0; n < steps; n++) {
        int p = (int)rnd(P), i = (int)rnd(B);

        switch (rnd(12)) {
        case 0:
            s[p] = MkSpaceJoin(&sp, 500 + (ULONG)p);
            if (devs[p]++ == 0)
                CHECK(MkSpaceOpen(&sp, s[p], &own[p].r) == STATUS_SUCCESS, "own");
            break;
        case 1:
            if (devs[p] == 0)
                break;
            MkSpaceLeave(&sp, s[p]);
            if (--devs[p] == 0) {
                s[p] = NULL;
                for (int k = 0; k < B; k++)
                    open[p][k] = 0;
            }
            break;
        case 2: case 3:
            if (s[p] && MkSpaceOpen(&sp, s[p], &b[i].r) == STATUS_SUCCESS)
                open[p][i]++;
            break;
        case 4:
            if (s[p]) {
                MkSpaceClose(&sp, s[p], &b[i].r);       /* also what is not open */
                if (open[p][i])
                    open[p][i]--;
            }
            break;
        case 5:
            b[i].at ^= (int)rnd(2);
            CHECK(buf_map(&b[i]) == STATUS_SUCCESS, "map");
            break;
        case 6:
            buf_unmap(&b[i]);
            break;
        case 7:
            if (rnd(4) == 0) {                          /* destroyed, and its address given out again */
                buf_free(&b[i]);
                buf_new(&b[i]);
                for (int k = 0; k < P; k++)
                    open[k][i] = 0;
            }
            break;
        case 8:
            if (rnd(20) == 0)
                CHECK(MkGpuBringup(&gpu), "reset");
            break;
        default:
            /* mostly something that is there, or a reset ends all */
            for (int k = 0, any = rnd(20) == 0; k < 60 && !any; k++) {
                if (s[p] && open[p][i] && b[i].mapped)
                    break;
                p = (int)rnd(P);
                i = (int)rnd(B);
            }
            if (!s[p])
                break;
            {
                ULONG at = rnd(PAGES * 1024) * 4, was = *cpu(&b[i], at);
                int ok = open[p][i] && b[i].mapped;
                int did = job(s[p], &own[p], b[i].r.Va + at, n + 1);

                CHECK(did == ok, "step %u: process %d, buffer %d: %d, not %d", n, p, i, did, ok);
                CHECK(*cpu(&b[i], at) == (did ? n + 1 : was), "step %u: the value", n);
                *(ok ? &good : &bad) += 1;
            }
        }
    }
    printf("%u jobs ran, %u faulted; %u spaces made, AS set %u times, %u taken from another\n", good, bad, sp.Made,
           sp.Binds, sp.Evicts);
    CHECK(good > steps / 100 && bad > steps / 100 && sp.Evicts > 100, "too little happened");
    for (int i = 0; i < P; i++)
        buf_free(&own[i]);
    for (int i = 0; i < B; i++)
        buf_free(&b[i]);
    down();
}

int main(void)
{
    two();
    many();
    any_order(60000);
    up(0x1);                    /* AS 0 alone: refused, and nothing is touched */
    CHECK(!sp.On, "on");
    down();
    CHECK(sim.bad_config == 0 && sim.flush_without_lock == 0 && sim.started_while_locked == 0, "the simulator");
    printf("%d checks, %d failed -> %s\n", checks, fails, fails ? "FAIL" : "PASS");
    return fails != 0;
}
