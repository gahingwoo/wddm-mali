/*
 * dispoff_calc.h - DisplayOffSignal: when the signal of an output whose
 * monitor Windows powered down is off, what a lost hot-plug level means
 * then, and when a mode set that failed at the wake is tried again. Plain
 * C, no WDK: hpd.c uses it, tests/scan-host checks it.
 *
 * Copyright (c) 2026 Ga Hing Woo <gahing@gahingwoo.com>
 * SPDX-License-Identifier: GPL-2.0-only
 */

#pragma once

#include "hdmi_calc.h"

#define MW_SIG_HDMI     0u
#define MW_SIG_DP       1u
#define MW_SIG_N        2u

/* One output. HwLock, but Lost and NextLook, which are the poll thread's. */
typedef struct _MW_SIG {
    unsigned char D3;           /* Windows has the monitor powered down */
    unsigned char Off;          /* the driver took the signal away and has not brought it back */
    unsigned char Lost;         /* the monitor's hot-plug level went away meanwhile, not reported */
    unsigned char Look;         /* DP: on again, is it still the same monitor (once) */
    unsigned Tries;             /* mode sets that failed since the wake */
    unsigned long long OnAt;    /* when Windows wanted it back (100 ns), 0 never */
    unsigned long long NextTry; /* the next attempt, 0 none */
    unsigned long long NextLook; /* HDMI: the next EDID read after a loss */
    MW_TIMING T;                /* DP: the timing to come back with (HDMI's is Hdmi.Wire) */
} MW_SIG;

/* Is a monitor that went away to be kept from Windows? While the signal is
 * off, and for HoldMs after it came back: many monitors drop hot plug when
 * they fall asleep and again while they wake, and Windows would move every
 * window to the other display. Still gone after that, it is reported. */
MW_HC_INLINE int MwSigHold(const MW_SIG *S, unsigned long long Now, unsigned HoldMs)
{
    if (S->Off && S->D3)
        return 1;
    return S->OnAt != 0 && Now - S->OnAt < (unsigned long long)HoldMs * 10000u;
}

/* ms to wait after the Tries-th failure in a row, 0: no more. */
MW_HC_INLINE unsigned MwSigRetryMs(unsigned Tries)
{
    if (Tries == 0 || Tries > 8)
        return 0;
    return Tries >= 5 ? 8000u : 250u << Tries;
}
