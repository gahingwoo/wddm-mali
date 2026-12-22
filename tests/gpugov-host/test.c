// SPDX-License-Identifier: GPL-2.0
/*
 * drivers/maliwddm/gpugov_calc.h on replayed load: a GPU model whose work
 * takes cycles (so a slower clock takes longer), frames submitted on a
 * schedule, the governor asked as the CSF worker asks it (every 1 ms while
 * work is queued, every 20 ms when idle), and its answer applied at once.
 *
 * What is checked is the governor's logic on the model, not the board:
 * that preset 0 is exactly the simple_ondemand GpuDvfs 1 shipped with, that
 * a burst after idle gets a high clock within a frame, that no preset
 * switches more than once a second on steady video, that quiet stays at
 * or below 594 MHz, and that every preset reaches the bottom when idle.
 * Frame misses here are model frames, not measured ones.
 */
#include <stdio.h>
#include <string.h>
#include "../../drivers/maliwddm/gpuclk_calc.h"
#include "../../drivers/maliwddm/gpugov_calc.h"

static int fails, checks;

#define CHECK(cond, ...)                                                       \
    do {                                                                       \
        checks++;                                                              \
        if (!(cond)) {                                                         \
            fails++;                                                           \
            printf("FAIL %s:%d: ", __FILE__, __LINE__);                        \
            printf(__VA_ARGS__);                                               \
            printf("\n");                                                      \
        }                                                                      \
    } while (0)

/* The RK3588's five steps (r88dvfs_calc.h on the 4M's PLLs). */
static MW_DV_STEP s88[MW_DV_MAX_STEPS];
static unsigned n88;

/* One frame: its submit time and its work in MHz-milliseconds (work 4500
 * is 6 ms at 750 MHz, 22.7 ms at 198). */
typedef struct {
    unsigned long long At;
    unsigned long long Work;
} FRAME;

#define MAXF 4000

/* The clock the driver's times come from. Quantum 0: exact, as the CSF
 * worker's (csfgpu.c MwCsfBusyNow). Else it moves on once every Quantum us,
 * as KeQueryInterruptTime does at the clock interrupt. Wakes: a submission
 * to an empty queue wakes the worker at once (CallWorker), not at its next
 * 20 ms. */
static unsigned long long quantum;
static int wakes;

static unsigned long long Q(unsigned long long T)
{
    return quantum != 0 ? T - T % quantum : T;
}

typedef struct {
    FRAME F[MAXF];
    unsigned Count;
    unsigned long long EndUs;
    unsigned long long FrameUs;     /* the deadline after submit */
} TRACE;

typedef struct {
    unsigned Missed, Frames, Switches;
    unsigned long long FirstHighUs;  /* after the first frame, until >= 594 MHz */
    unsigned MaxStep;
    unsigned FinalStep;
    unsigned long long MhzUs;        /* integral of the clock */
    unsigned Seq[4096];              /* the step at every 10 ms, for the legacy check */
    unsigned SeqN;
} RESULT;

/* Legacy: GpuDvfs 1 as shipped, simple_ondemand every 50 ms of calls. */
typedef struct {
    unsigned long long LastTick, LastBusy;
    int Started;
} LEGACY;

static unsigned LegacyStep(LEGACY *L, unsigned Cur, unsigned long long Now, unsigned long long Busy)
{
    unsigned long long total, busy;

    if (!L->Started) {
        L->Started = 1;
        L->LastTick = Now;
        L->LastBusy = Busy;
        return Cur;
    }
    if (Now - L->LastTick < MW_DV_PERIOD_MS * 1000ull)
        return Cur;
    total = Now - L->LastTick;
    busy = Busy - L->LastBusy;
    L->LastTick = Now;
    L->LastBusy = Busy;
    return MwDvOndemand(s88, n88, busy, total, s88[Cur].Hz);
}

static void Run(const TRACE *T, int Preset, int Legacy, unsigned StartStep, RESULT *R)
{
    MW_DV_PARAMS p;
    MW_DV_GOV g;
    LEGACY l;
    unsigned cur = StartStep, fi = 0;
    unsigned long long now, busy = 0, nextCall = 0, queue = 0;
    unsigned long long doneAt[MAXF];
    unsigned long long queued[MAXF];
    unsigned head = 0, tail = 0;
    int highSeen = 0, on = 0;
    unsigned long long since = 0, acc = 0;

    memset(R, 0, sizeof(*R));
    memset(&l, 0, sizeof(l));
    MwDvPreset((unsigned)(Preset < 0 ? 0 : Preset), &p);
    MwDvGovInit(&g, cur);
    for (now = 0; now < T->EndUs; now += 100) {          /* 100 us steps */
        unsigned long long cap = s88[cur].Hz / 1000000ul;   /* work units the GPU does in 100 us */

        while (fi < T->Count && T->F[fi].At <= now) {
            if (queue == 0 && wakes)
                nextCall = now;
            if (!on) {
                on = 1;
                since = Q(now);
            }
            queued[tail] = T->F[fi].Work * 10;
            doneAt[tail] = T->F[fi].At;
            tail++;
            queue += T->F[fi].Work * 10;
            fi++;
        }
        if (queue != 0) {
            unsigned long long w = queue < cap ? queue : cap;
            busy += queue < cap ? (100 * queue + cap - 1) / cap : 100;
            queue -= w;
            while (w != 0 && head < tail) {
                unsigned long long d = queued[head] < w ? queued[head] : w;
                queued[head] -= d;
                w -= d;
                if (queued[head] == 0) {
                    R->Frames++;
                    if (now + 100 - doneAt[head] > T->FrameUs)
                        R->Missed++;
                    head++;
                }
            }
        }
        if (queue == 0 && on) {
            on = 0;
            acc += Q(now + 100) - since;
        }
        R->MhzUs += s88[cur].Hz / 1000000ul * 100;
        if (now >= nextCall) {
            unsigned long long b = quantum != 0 ? acc + (on ? Q(now) - since : 0) : busy;
            unsigned next = Legacy ? LegacyStep(&l, cur, now, busy) : MwDvGovStep(&g, &p, s88, n88, cur, Q(now), b);
            if (next != cur)
                R->Switches++;
            cur = next;
            nextCall = now + (queue != 0 ? 1000 : 20000);
        }
        if (cur > R->MaxStep)
            R->MaxStep = cur;
        if (!highSeen && T->Count && now >= T->F[0].At && s88[cur].Hz >= 594000000ul) {
            highSeen = 1;
            R->FirstHighUs = now - T->F[0].At;
        }
        if (now % 10000 == 0 && R->SeqN < 4096)
            R->Seq[R->SeqN++] = cur;
    }
    if (!highSeen)
        R->FirstHighUs = ~0ull;
    R->FinalStep = cur;
}

/* Bursts: Gestures of Frames frames of Work each at 60 Hz, Gap apart. */
static void Bursts(TRACE *T, unsigned long long Start, unsigned Gestures, unsigned Frames, unsigned long long Work,
                   unsigned long long GapUs, unsigned long long Tail)
{
    unsigned long long t = Start;

    T->Count = 0;
    T->FrameUs = 16667;
    for (unsigned g = 0; g < Gestures; g++) {
        for (unsigned f = 0; f < Frames && T->Count < MAXF; f++) {
            T->F[T->Count].At = t;
            T->F[T->Count].Work = Work;
            T->Count++;
            t += 16667;
        }
        t += GapUs;
    }
    T->EndUs = t + Tail;
}

static TRACE tr;
static RESULT r0, r1, r2, r3, rl;

static void legacy_is_preset0(void)
{
    /* Scrolling: 8 gestures of 20 frames, 120 ms apart, 5 ms at 750 MHz. */
    Bursts(&tr, 500000, 8, 20, 3750, 120000, 500000);
    Run(&tr, 0, 1, 0, &rl);
    Run(&tr, 0, 0, 0, &r0);
    CHECK(rl.SeqN == r0.SeqN && memcmp(rl.Seq, r0.Seq, rl.SeqN * sizeof(unsigned)) == 0,
          "preset 0 makes the same steps as GpuDvfs 1 shipped");
    CHECK(rl.Switches == r0.Switches && rl.Missed == r0.Missed, "and the same switches (%u %u) and misses (%u %u)",
          rl.Switches, r0.Switches, rl.Missed, r0.Missed);
    /* Video at 30 fps alternating 3 and 9 ms at 750 MHz. */
    tr.Count = 0;
    tr.FrameUs = 33333;
    for (unsigned i = 0; i < 180; i++) {
        tr.F[i].At = 200000 + i * 33333ull;
        tr.F[i].Work = (i & 1) ? 6750 : 2250;
        tr.Count++;
    }
    tr.EndUs = 200000 + 180 * 33333ull + 300000;
    Run(&tr, 0, 1, 0, &rl);
    Run(&tr, 0, 0, 0, &r0);
    CHECK(rl.SeqN == r0.SeqN && memcmp(rl.Seq, r0.Seq, rl.SeqN * sizeof(unsigned)) == 0,
          "preset 0 on video: the same steps as shipped");
}

static void bursts_after_idle(void)
{
    /* A window drag after a second of idle: 30 frames of 6 ms at 750. */
    Bursts(&tr, 1000000, 1, 30, 4500, 0, 300000);
    Run(&tr, 0, 0, 0, &r0);
    Run(&tr, MW_DV_PRESET_PERF, 0, 0, &r1);
    Run(&tr, MW_DV_PRESET_BALANCED, 0, 0, &r2);
    Run(&tr, MW_DV_PRESET_QUIET, 0, 0, &r3);
    printf("drag after idle: misses legacy %u, performance %u, balanced %u, quiet %u of %u; "
           "594 MHz after %llu / %llu / %llu us\n",
           r0.Missed, r1.Missed, r2.Missed, r3.Missed, r0.Frames, r0.FirstHighUs, r1.FirstHighUs, r2.FirstHighUs);
    CHECK(r1.FirstHighUs <= 1000, "performance: a high clock within 1 ms of the burst (%llu us)", r1.FirstHighUs);
    CHECK(r2.FirstHighUs <= 1000, "balanced: within 1 ms (%llu us)", r2.FirstHighUs);
    CHECK(r0.FirstHighUs > 16667, "legacy needs more than a frame (%llu us): the weakness", r0.FirstHighUs);
    CHECK(r1.Missed < r0.Missed && r2.Missed < r0.Missed, "fewer model misses than legacy (%u %u vs %u)",
          r1.Missed, r2.Missed, r0.Missed);
    CHECK(r1.Missed <= 1 && r2.Missed <= 1, "at most the first frame late (%u %u)", r1.Missed, r2.Missed);
    CHECK(s88[r3.MaxStep].Hz <= 600000000ul, "quiet never above 594 MHz");
}

/* What a TaishanPi 4M with nothing set does (GpuDvfs 1 and its preset), as
 * the fixed 750 MHz's replacement: no slow start of a drag, whatever the
 * top GpuClkR88 gives; idle at the bottom; small work once a second (a
 * clock, a caret) without a stream of switches. */
static void r88_default(void)
{
    unsigned full = n88;

    CHECK(MW_DV_MODE_R88_DEFAULT == MW_DV_MODE_ONDEMAND, "the governor is on by default");
    Bursts(&tr, 1000000, 1, 30, 4500, 0, 1000000);
    Run(&tr, MW_DV_PRESET_R88_DEFAULT, 0, 0, &r0);
    CHECK(r0.FirstHighUs <= 1000 && r0.Missed <= 1, "a drag after idle: high after %llu us, %u late",
          r0.FirstHighUs, r0.Missed);
    CHECK(r0.FinalStep == 0, "and idle again after it");
    Bursts(&tr, 1000000, 1, 30, 9000, 0, 1000000);
    for (n88 = 1; n88 <= full; n88++) {
        Run(&tr, MW_DV_PRESET_R88_DEFAULT, 0, 0, &r0);
        CHECK(r0.MaxStep == n88 - 1, "a top of %lu Hz: reached and not passed (step %u)", s88[n88 - 1].Hz,
              r0.MaxStep);
    }
    n88 = full;
    /* 1 ms at 750 MHz once a second for 20 s. */
    Bursts(&tr, 500000, 20, 1, 750, 983333, 0);
    Run(&tr, MW_DV_PRESET_R88_DEFAULT, 0, 0, &r0);
    CHECK(r0.Switches <= 2 * 20, "small work once a second: %u switches in 20 s", r0.Switches);
}

/* The same burst, begun just after a clock interrupt, with the worker woken
 * by it: with interrupt time the boost waits for the next interrupt, most
 * of a frame; with the precise time it is there at once. And a job shorter
 * than an interrupt period is not seen at all by interrupt time. */
static void time_source(void)
{
    wakes = 1;
    Bursts(&tr, 1000300, 1, 30, 4500, 0, 300000);
    quantum = 15625;
    Run(&tr, MW_DV_PRESET_BALANCED, 0, 0, &r0);
    quantum = 0;
    Run(&tr, MW_DV_PRESET_BALANCED, 0, 0, &r1);
    printf("burst after idle, balanced: 594 MHz after %llu us on interrupt time, %llu us on the precise time\n",
           r0.FirstHighUs, r1.FirstHighUs);
    CHECK(r0.FirstHighUs > 10000, "interrupt time: the boost is late (%llu us)", r0.FirstHighUs);
    CHECK(r1.FirstHighUs <= 1000, "precise time: at once (%llu us)", r1.FirstHighUs);
    /* One job of 2 ms at 198 MHz, wholly between two interrupts. */
    Bursts(&tr, 1000300, 1, 1, 396, 0, 300000);
    quantum = 15625;
    Run(&tr, MW_DV_PRESET_BALANCED, 0, 0, &r0);
    quantum = 0;
    Run(&tr, MW_DV_PRESET_BALANCED, 0, 0, &r1);
    CHECK(r0.MaxStep == 0, "interrupt time: a short job is no load (step %u)", r0.MaxStep);
    CHECK(s88[r1.MaxStep].Hz == 594000000ul, "precise time: it gets the boost (step %u)", r1.MaxStep);
    wakes = 0;
}

static void scrolling(void)
{
    /* Scroll gestures 80 ms apart: the gap must not drop the clock. */
    Bursts(&tr, 500000, 10, 12, 4500, 80000, 600000);
    Run(&tr, 0, 0, 0, &r0);
    Run(&tr, MW_DV_PRESET_PERF, 0, 0, &r1);
    Run(&tr, MW_DV_PRESET_BALANCED, 0, 0, &r2);
    printf("scrolling: misses legacy %u, performance %u, balanced %u of %u; switches %u / %u / %u\n",
           r0.Missed, r1.Missed, r2.Missed, r0.Frames, r0.Switches, r1.Switches, r2.Switches);
    CHECK(r1.Missed <= r0.Missed && r2.Missed <= r0.Missed, "no more model misses than legacy");
    CHECK(r2.Switches <= r0.Switches, "balanced switches no more than legacy (%u vs %u)", r2.Switches, r0.Switches);
}

static void video(void)
{
    /* 30 fps alternating 3 and 9 ms at 750: the light frames must not
     * swing the clock. */
    tr.Count = 0;
    tr.FrameUs = 33333;
    for (unsigned i = 0; i < 300; i++) {
        tr.F[i].At = 200000 + i * 33333ull;
        tr.F[i].Work = (i & 1) ? 6750 : 2250;
        tr.Count++;
    }
    tr.EndUs = 200000 + 300 * 33333ull + 500000;
    Run(&tr, 0, 0, 0, &r0);
    Run(&tr, MW_DV_PRESET_PERF, 0, 0, &r1);
    Run(&tr, MW_DV_PRESET_BALANCED, 0, 0, &r2);
    Run(&tr, MW_DV_PRESET_QUIET, 0, 0, &r3);
    printf("video 10 s: switches legacy %u, performance %u, balanced %u, quiet %u; misses %u %u %u %u; "
           "mean MHz %llu %llu %llu %llu\n",
           r0.Switches, r1.Switches, r2.Switches, r3.Switches, r0.Missed, r1.Missed, r2.Missed, r3.Missed,
           r0.MhzUs / tr.EndUs, r1.MhzUs / tr.EndUs, r2.MhzUs / tr.EndUs, r3.MhzUs / tr.EndUs);
    CHECK(r1.Switches <= 10 && r2.Switches <= 10 && r3.Switches <= 10,
          "at most one switch a second on steady video (%u %u %u)", r1.Switches, r2.Switches, r3.Switches);
    CHECK(r1.Missed <= r0.Missed && r2.Missed <= r0.Missed, "no more model misses than legacy");
}

static void sustained(void)
{
    /* FurMark: always more work queued than the GPU does. */
    tr.Count = 0;
    tr.FrameUs = 1000000;
    for (unsigned i = 0; i < 400; i++) {
        tr.F[i].At = 100000 + i * 10000ull;
        tr.F[i].Work = 20000;
        tr.Count++;
    }
    tr.EndUs = 4100000;
    for (int p = 0; p <= 3; p++) {
        Run(&tr, p, 0, 0, &r0);
        CHECK(r0.FinalStep == (p == MW_DV_PRESET_QUIET ? 3u : n88 - 1u), "preset %d under full load: step %u", p,
              r0.FinalStep);
        CHECK(r0.Switches <= 3, "preset %d: no swinging under full load (%u switches)", p, r0.Switches);
    }
}

static void idle_down(void)
{
    /* One burst, then 2 s of nothing: every preset ends at the bottom. */
    Bursts(&tr, 100000, 1, 20, 4500, 0, 2000000);
    for (int p = 0; p <= 3; p++) {
        Run(&tr, p, 0, 0, &r0);
        CHECK(r0.FinalStep == 0, "preset %d: idle ends at 198 MHz (step %u)", p, r0.FinalStep);
    }
}

static void hold(void)
{
    MW_DV_PARAMS p;
    MW_DV_GOV g;
    unsigned st;

    /* The down hold on its own: at the top, idle periods ask for the
     * bottom; balanced keeps the top for 150 ms of them. */
    MwDvPreset(MW_DV_PRESET_BALANCED, &p);
    p.BoostHz = 0;
    p.FastUpMs = 0;
    MwDvGovInit(&g, n88 - 1);
    st = MwDvGovStep(&g, &p, s88, n88, n88 - 1, 0, 0);
    for (unsigned long long t = 50000; t < 150000; t += 50000) {
        st = MwDvGovStep(&g, &p, s88, n88, st, t, 0);
        CHECK(st == n88 - 1, "held at the top at %llu ms", t / 1000);
    }
    st = MwDvGovStep(&g, &p, s88, n88, st, 200000, 0);
    CHECK(st == 0, "down once the hold is over (step %u)", st);
    /* Preset values. */
    MwDvPreset(MW_DV_PRESET_LEGACY, &p);
    CHECK(p.PeriodMs == 50 && p.UpThreshold == 45 && p.DownDifferential == 5 && p.FastUpMs == 0 &&
          p.DownHoldMs == 0 && p.BoostHz == 0 && p.MaxHz == 0, "preset 0 is panthor's simple_ondemand");
    MwDvPreset(99, &p);
    CHECK(p.PeriodMs == 50 && p.BoostHz == 0 && p.MaxHz == 0, "an unknown preset is preset 0");
    MwDvGovInit(&g, 0);
    CHECK(MwDvGovStep(&g, &p, s88, 0, 0, 0, 0) == 0, "no steps");
}

static void rk3576_steps(void)
{
    static const unsigned long pll[8] = { 1188000000ul, 1000000000ul, 0, 702000000ul, 0, 0, 0, 0 };
    static const unsigned long mhz[] = { 198, 297, 396, 500, 594, 702 };
    MW_DV_STEP st[MW_DV_MAX_STEPS];
    unsigned n = MwDvBuildStepsRk3576(pll, 702000000ul, st);

    CHECK(n == 6, "RK3576 with GpuClkHigh: six steps (%u)", n);
    for (unsigned i = 0; i < n && i < 6; i++)
        CHECK((st[i].Hz + 500000) / 1000000 == mhz[i], "RK3576 step %u is %lu MHz (%lu)", i, mhz[i], st[i].Hz);
    CHECK(st[5].Sel == MwClkVal(3, 1) && st[3].Sel == MwClkVal(1, 2), "702 is SPLL / 1, 500 is CPLL / 2");
    n = MwDvBuildStepsRk3576(pll, 600000000ul, st);
    CHECK(n == 5 && st[4].Hz == 594000000ul, "without GpuClkHigh: at most 594 (%u)", n);
    n = MwDvBuildStepsRk3576(pll, 100000000ul, st);
    CHECK(n == 0, "nothing allowed: no steps");
    /* The governor on these steps: a burst after idle gets 594 at once. */
    {
        MW_DV_PARAMS p;
        MW_DV_GOV g;
        unsigned c;

        n = MwDvBuildStepsRk3576(pll, 600000000ul, st);
        MwDvPreset(MW_DV_PRESET_BALANCED, &p);
        MwDvGovInit(&g, 0);
        c = MwDvGovStep(&g, &p, st, n, 0, 0, 0);
        c = MwDvGovStep(&g, &p, st, n, c, 200000, 0);         /* 200 ms idle */
        c = MwDvGovStep(&g, &p, st, n, c, 208000, 500);       /* work began */
        CHECK(st[c].Hz == 594000000ul, "RK3576 balanced: 594 MHz 8 ms into a burst (%lu)", st[c].Hz);
    }
}

int main(void)
{
    rk3576_steps();
    n88 = MwDvBuildSteps(1188000000ul, 1500000000ul, 750000000ul, MW_DV_FW_RAIL_UV, s88);
    CHECK(n88 == 5, "the 4M's five steps");
    legacy_is_preset0();
    bursts_after_idle();
    r88_default();
    time_source();
    scrolling();
    video();
    sustained();
    idle_down();
    hold();
    printf("%d checks, %d failed\n", checks, fails);
    return fails != 0;
}
