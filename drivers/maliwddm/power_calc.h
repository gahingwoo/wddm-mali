/*
 * power_calc.h - PowerResume's decisions, apart from the hardware so that
 * tests/power-host can run them (docs/dev/POWER.md).
 *
 * SPDX-License-Identifier: GPL-2.0-only
 */
#pragma once

#ifndef MW_HC_INLINE
#define MW_HC_INLINE static __inline
#endif

/* The setting PowerResume. */
#define MW_PW_GPU       0x1u
#define MW_PW_DISPLAY   0x2u

/* The firmware's screen at D0 against the one the driver started with
 * (DxgkCbAcquirePostDisplayOwnership both times). */
#define MW_PW_FB_SAME       0u
#define MW_PW_FB_CHANGED    1u  /* another size, pitch or address: another monitor, or another firmware setting */
#define MW_PW_FB_NONE       2u  /* the callback failed or Width is 0: the firmware set no display up */

typedef struct _MW_PW_FB {
    unsigned Width, Height, Pitch;
    unsigned long long Pa;
} MW_PW_FB;

/* Ok: the callback's NT_SUCCESS. Microsoft Learn, DxgkCbAcquirePostDisplay-
 * Ownership: a Width of 0 says there is no POST display information. */
MW_HC_INLINE unsigned MwPwFbState(int Ok, const MW_PW_FB *Now, const MW_PW_FB *Start)
{
    if (!Ok || Now->Width == 0 || Now->Height == 0)
        return MW_PW_FB_NONE;
    if (Now->Width != Start->Width || Now->Height != Start->Height || Now->Pitch != Start->Pitch ||
        Now->Pa != Start->Pa)
        return MW_PW_FB_CHANGED;
    return MW_PW_FB_SAME;
}

/* The steps of the adapter's D3 and D0, in their order, for the trace
 * (Pw_Step) and the tests: no step may run before the one above it. */
#define MW_PW_S_IRQ_OFF     1u  /* D3: the RK3566's VOP2 interrupt */
#define MW_PW_S_EXTRAS_OFF  2u  /* cursor windows and gamma tables */
#define MW_PW_S_NO_DVFS     3u  /* no clock switch out of D0 */
#define MW_PW_S_FW_WINDOW   4u  /* the firmware's window, translation off */
#define MW_PW_S_GPU_DOWN    5u  /* the queue held or the MCU stopped, interrupts masked */
#define MW_PW_S_D3          6u
#define MW_PW_S_GPU_UP      7u  /* D0: PD_GPU, GPU_ID, clock, reset or firmware, address spaces */
#define MW_PW_S_FB          8u  /* what the firmware left */
#define MW_PW_S_MMU         9u  /* translation as the hardware has it */
#define MW_PW_S_WINDOW      10u /* the scaled window, translation on */
#define MW_PW_S_IRQ_ON      11u
#define MW_PW_S_OUTPUTS     12u /* outputs the driver had set, set again */
#define MW_PW_S_EXTRAS_ON   13u /* cursor and gamma, on the ports as they are now */
#define MW_PW_S_BACKLIGHT   14u
#define MW_PW_S_D0          15u

/* Is step Next allowed after step Last (0: none yet)? Down runs 1 to 6, up
 * 7 to 15; a step may be left out, never taken out of order, and up only
 * follows a whole down. */
MW_HC_INLINE int MwPwStepOk(unsigned Last, unsigned Next)
{
    if (Next == 0 || Next > MW_PW_S_D0)
        return 0;
    if (Next <= MW_PW_S_D3)
        return Last == 0 || Last == MW_PW_S_D0 || (Last < Next && Last < MW_PW_S_D3);
    return Last >= MW_PW_S_D3 && Last < Next;
}
