/* SPDX-License-Identifier: GPL-2.0 */
/*
 * The GPU clock governor shared by the RK3588 (r88dvfs.c) and the RK3576
 * (g52dvfs.c), the decisions only: no register is touched here. Plain C
 * with no WDK header, so that tests/r88dvfs-host replays load traces
 * through it.
 *
 * The base is r88dvfs_calc.h's MwDvOndemand: devfreq's simple_ondemand
 * (governor_simpleondemand.c) with the thresholds panthor_devfreq.c uses,
 * judged once a period over the busy share of that period. Preset 0 is
 * exactly that, as GpuDvfs 1 first had it.
 *
 * What it is weak at, on desktop work (window drags, scrolling, video,
 * Edge): the work comes in bursts of a frame or a few, after idle.
 *   - From idle the clock sits at the bottom step. The first period of a
 *     burst is mostly idle, its busy share low, and simple_ondemand keeps
 *     the bottom: a drag that needs 6 ms of GPU at 750 MHz takes 23 ms at
 *     198 and misses the frame, for one or two periods (50 to 100 ms).
 *   - It drops after one quiet period: a 60 ms pause between two scroll
 *     gestures puts the clock back at the bottom, and the next gesture
 *     starts slow again. On video, one light period after a heavy one
 *     drops it, and the next heavy period raises it: up and down.
 * The presets add three things, each off in preset 0:
 *   - FastUpMs: simple_ondemand also over this shorter window, up only,
 *     and its highest ask in a period is the least the period may go
 *     down to (a frame at 60 Hz is 16.7 ms);
 *   - BoostHz/BoostIdleMs/BoostHoldMs: work that starts after BoostIdleMs
 *     of idle gets at least BoostHz at once, for BoostHoldMs;
 *   - DownHoldMs: a lower step is taken only once every period for this
 *     long asked for less, and then the highest of what they asked for.
 * and MaxHz, a ceiling (the quiet preset).
 *
 * Time is in microseconds of any monotonic clock, busy the busy time up to
 * now in the same unit (it only grows). The caller asks at every worker
 * round, as often as it likes; nothing happens between periods except a
 * fast window or a boost.
 */
#pragma once

#include "r88dvfs_calc.h"

typedef struct {
    unsigned PeriodMs;          /* simple_ondemand's sampling period */
    unsigned UpThreshold;       /* % busy: the top step */
    unsigned DownDifferential;  /* % below UpThreshold: stay */
    unsigned FastUpMs;          /* 0: off */
    unsigned DownHoldMs;        /* 0: lower at once, as simple_ondemand */
    unsigned long BoostHz;      /* 0: off */
    unsigned BoostIdleMs;
    unsigned BoostHoldMs;
    unsigned long MaxHz;        /* 0: no ceiling of the preset's own */
} MW_DV_PARAMS;

/* GpuDvfsPreset, the fan modes' names (edk2 fan-mode: performance,
 * balanced, quiet). The numbers are a starting point, not a measurement:
 * docs/G610-M4.md says what was measured. */
#define MW_DV_PRESET_LEGACY     0u
#define MW_DV_PRESET_PERF       1u
#define MW_DV_PRESET_BALANCED   2u
#define MW_DV_PRESET_QUIET      3u
/* Not set, on the RK3588, where the governor is on by default: the fixed
 * 750 MHz it replaces had no slow start, and preset 0 leaves 198 MHz some
 * 60 ms into a drag. The RK3576 stays at 0, its GpuDvfs being off. */
#define MW_DV_PRESET_R88_DEFAULT MW_DV_PRESET_BALANCED

MW_DV_INLINE void MwDvPreset(unsigned Preset, MW_DV_PARAMS *P)
{
    P->PeriodMs = MW_DV_PERIOD_MS;
    P->UpThreshold = MW_DV_UPTHRESHOLD;
    P->DownDifferential = MW_DV_DOWNDIFFERENTIAL;
    P->FastUpMs = 0;
    P->DownHoldMs = 0;
    P->BoostHz = 0;
    P->BoostIdleMs = 0;
    P->BoostHoldMs = 0;
    P->MaxHz = 0;
    switch (Preset) {
    case MW_DV_PRESET_PERF:
        P->PeriodMs = 32;
        P->UpThreshold = 30;
        P->FastUpMs = 16;
        P->DownHoldMs = 300;
        P->BoostHz = 0xFFFFFFFFul;      /* the top step */
        P->BoostIdleMs = 32;
        P->BoostHoldMs = 100;
        break;
    case MW_DV_PRESET_BALANCED:
        P->FastUpMs = 33;
        P->DownHoldMs = 150;
        P->BoostHz = 594000000ul;
        P->BoostIdleMs = 64;
        P->BoostHoldMs = 50;
        break;
    case MW_DV_PRESET_QUIET:
        P->UpThreshold = 60;
        P->DownDifferential = 10;
        P->MaxHz = 600000000ul;
        break;
    default:
        break;
    }
}

/* simple_ondemand with the preset's thresholds (MwDvOndemand at 45/5). */
MW_DV_INLINE unsigned MwDvOndemandP(const MW_DV_STEP *S, unsigned N, unsigned long long Busy,
                                    unsigned long long Total, unsigned long CurHz, unsigned Up, unsigned Down)
{
    unsigned long long target;

    if (Busy > Total)
        Busy = Total;
    while (Busy >= (1ull << 24) || Total >= (1ull << 24)) {
        Busy >>= 7;
        Total >>= 7;
    }
    if (Total == 0 || Busy * 100 > Total * Up || CurHz == 0)
        return N - 1u;
    if (Busy * 100 > Total * (Up - Down))
        return MwDvCeil(S, N, CurHz);
    target = Busy * CurHz / Total;
    target = target * 100 / (Up - Down / 2);
    return MwDvCeil(S, N, target);
}

typedef struct {
    int Started;
    unsigned long long WinStart, WinBusy;       /* the period's start: time, busy */
    unsigned long long FastStart, FastBusy;     /* the fast window's */
    unsigned long long LastSeen, LastSeenBusy;  /* the previous call */
    unsigned long long LastBusyAt;              /* when busy last grew */
    unsigned long long BoostUntil;
    unsigned long long LowSince;                /* 0: no lower ask pending */
    unsigned LowMax;                            /* the highest lower ask since */
    unsigned FastPeak;                          /* the highest fast-window ask this period */
    unsigned Want;                              /* the load's step */
    unsigned Boosts, FastUps, HeldDowns;        /* counters for the trace */
} MW_DV_GOV;

MW_DV_INLINE void MwDvGovInit(MW_DV_GOV *G, unsigned Cur)
{
    G->Started = 0;
    G->WinStart = G->WinBusy = G->FastStart = G->FastBusy = 0;
    G->LastSeen = G->LastSeenBusy = G->LastBusyAt = 0;
    G->BoostUntil = 0;
    G->LowSince = 0;
    G->LowMax = 0;
    G->FastPeak = 0;
    G->Want = Cur;
    G->Boosts = G->FastUps = G->HeldDowns = 0;
}

/* One call: the step the load asks for now (before the caller's caps,
 * MwDvChoose). Cur is the step the clock is at. */
MW_DV_INLINE unsigned MwDvGovStep(MW_DV_GOV *G, const MW_DV_PARAMS *P, const MW_DV_STEP *S, unsigned N,
                                  unsigned Cur, unsigned long long NowUs, unsigned long long BusyUs)
{
    unsigned long long total, busy;
    unsigned want = G->Want;

    if (N == 0)
        return 0;
    if (Cur > N - 1u)
        Cur = N - 1u;
    if (!G->Started) {
        G->Started = 1;
        G->WinStart = G->FastStart = G->LastSeen = G->LastBusyAt = NowUs;
        G->WinBusy = G->FastBusy = G->LastSeenBusy = BusyUs;
        G->Want = Cur;
        return Cur;
    }
    if (want > N - 1u)
        want = N - 1u;

    /* A burst after idle: at least the boost step, at once. */
    if (BusyUs > G->LastSeenBusy) {
        if (P->BoostHz != 0 && NowUs - G->LastBusyAt >= (unsigned long long)P->BoostIdleMs * 1000ull) {
            G->BoostUntil = NowUs + (unsigned long long)P->BoostHoldMs * 1000ull;
            G->Boosts++;
        }
        G->LastBusyAt = NowUs;
    }
    G->LastSeen = NowUs;
    G->LastSeenBusy = BusyUs;

    /* The fast window: simple_ondemand over a frame or two, up only; its
     * highest ask also keeps the period from going below it (a light
     * frame between heavy ones is not a reason to go down). */
    if (P->FastUpMs != 0 && NowUs - G->FastStart >= (unsigned long long)P->FastUpMs * 1000ull) {
        unsigned tf;

        total = NowUs - G->FastStart;
        busy = BusyUs - G->FastBusy;
        tf = MwDvOndemandP(S, N, busy, total, S[Cur].Hz, P->UpThreshold, P->DownDifferential);
        if (tf > G->FastPeak)
            G->FastPeak = tf;
        if (tf > want) {
            want = tf;
            G->FastUps++;
            G->LowSince = 0;
        }
        G->FastStart = NowUs;
        G->FastBusy = BusyUs;
    }

    /* The period: simple_ondemand, and the hold on the way down. */
    if (NowUs - G->WinStart >= (unsigned long long)P->PeriodMs * 1000ull) {
        unsigned t;
        unsigned long long b, tot = NowUs - G->WinStart;

        b = BusyUs - G->WinBusy;
        t = MwDvOndemandP(S, N, b, tot, S[Cur].Hz, P->UpThreshold, P->DownDifferential);
        if (P->FastUpMs != 0 && t < G->FastPeak && G->FastPeak <= Cur)
            t = G->FastPeak;
        G->FastPeak = 0;
        G->WinStart = NowUs;
        G->WinBusy = BusyUs;
        if (t >= Cur || P->DownHoldMs == 0) {
            want = t;
            G->LowSince = 0;
        } else {
            if (G->LowSince == 0) {
                G->LowSince = NowUs;
                G->LowMax = t;
            } else if (t > G->LowMax) {
                G->LowMax = t;
            }
            if (NowUs - G->LowSince >= (unsigned long long)P->DownHoldMs * 1000ull) {
                want = G->LowMax;
                G->LowSince = 0;
            } else {
                want = Cur;
                G->HeldDowns++;
            }
        }
    }
    G->Want = want;

    if (NowUs < G->BoostUntil) {
        unsigned b = P->BoostHz >= S[N - 1u].Hz ? N - 1u : MwDvCeil(S, N, P->BoostHz);
        if (b > want)
            want = b;
    }
    if (P->MaxHz != 0) {
        unsigned m = MwDvFloor(S, N, P->MaxHz);
        if (want > m)
            want = m;
    }
    return want;
}

/* ---- the RK3576's steps (CRU_CLKSEL_CON165, gpuclk_calc.h) ----
 * GPLL (1188 MHz) / 6, 4, 3, 2, CPLL (1000) / 2 and SPLL (702) / 1:
 * 198, 297, 396, 500, 594, 702 MHz, each kept when its PLL is known and it
 * is at or below AllowedHz. AllowedHz is adapter.c's GpuAllowedHz: 600 MHz
 * without GpuClkHigh and its temperature guard, else the highest rate whose
 * mainline (rk3576.dtsi gpu_opp_table) or vendor voltage the rail the
 * firmware set covers. This driver never sets the voltage on any RK3576
 * board: it only takes clocks that are safe at the firmware's rail. */
MW_DV_INLINE unsigned MwDvBuildStepsRk3576(const unsigned long Pll[8], unsigned long AllowedHz,
                                           MW_DV_STEP Out[MW_DV_MAX_STEPS])
{
    static const struct { unsigned Mux, Div; } cand[] = {
        { 0, 6 }, { 0, 4 }, { 0, 3 }, { 1, 2 }, { 0, 2 }, { 3, 1 },
    };
    unsigned n = 0;

    for (unsigned i = 0; i < sizeof(cand) / sizeof(cand[0]) && n < MW_DV_MAX_STEPS; i++) {
        unsigned long hz;

        if (Pll[cand[i].Mux] == 0)
            continue;
        hz = Pll[cand[i].Mux] / cand[i].Div;
        if (hz > AllowedHz || (n != 0 && hz <= Out[n - 1].Hz))
            continue;
        Out[n].Sel = ((unsigned long)cand[i].Mux << 5) | (cand[i].Div - 1u);
        Out[n].Hz = hz;
        n++;
    }
    return n;
}
