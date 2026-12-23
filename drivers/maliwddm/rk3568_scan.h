/* SPDX-License-Identifier: GPL-2.0 */
/*
 * The RK3566/RK3568 VOP2's scan-out through its IOMMU, and its interrupt:
 * the decisions and register sequences, with every access through MW_R68_IO
 * so that tests/rk3568-host runs them on a model. scanout.c, rk356x.c and
 * command.c use them.
 *
 * Sources, mainline Linux:
 *   rockchip-iommu.c        rk_iommu_enable, rk_iommu_disable,
 *       rk_iommu_force_reset, rk_iommu_irq; "rockchip,rk3568-iommu" is
 *       iommu_data_ops_v2, and vop_mmu in rk356x-base.dtsi has no
 *       rockchip,disable-mmu-reset
 *   lima_mmu.c              lima_mmu_page_fault_resume: the same MMU
 *       block's way out of a page fault, a reset
 *   rockchip_drm_vop2.c     vop2_is_mirror_win, vop2_isr
 *   rockchip_drm_vop2.h     VP_INT_*, vop2_cfg_done
 */
#pragma once
#include "rk3568_calc.h"

typedef struct _MW_R68_IO {
    void *Ctx;
    mwh_u32 (*Rd)(void *Ctx, mwh_u32 Off);
    void (*Wr)(void *Ctx, mwh_u32 Off, mwh_u32 Val);
    void (*Us)(void *Ctx, mwh_u32 Us);
} MW_R68_IO;

/* ---- the windows ---- */

/* rk356x.c WindowsAtStart's order: Cluster0, Cluster1, Esmart0, Esmart1,
 * Smart0, Smart1. On the RK3566 the second of each pair has no fetch of its
 * own (vop2_is_mirror_win): it reads the first one's buffer, with its own
 * port's number of lines. Through the IOMMU that runs off the end of what
 * is entered. The page faults of 2026-12-12 are there: with HDMI (2560x1440)
 * on Esmart1, all at the first bytes after what was entered for the panel's
 * 480x800 framebuffer (Esmart0), and both screens stopped. */
#define MW_R68_MIRROR_WINS      0x2Au

MW_HC_INLINE int MwR68ScanWindowsOk(mwh_u32 Enabled)
{
    return (Enabled & MW_R68_MIRROR_WINS) == 0;
}

/* What an enabled window reads: MST, VIR (32-bit words a line), ACT_INFO
 * (lines - 1 in the high half). 0 for sizes not to believe. */
MW_HC_INLINE mwh_u32 MwR68WinBytes(mwh_u32 Vir, mwh_u32 Act)
{
    unsigned long long n = (unsigned long long)(Vir & 0xFFFFu) * 4u * ((Act >> 16) + 1u);

    return n == 0 || n > 64u * 1024 * 1024 ? 0 : (mwh_u32)n;
}

/* ---- REG_CFG_DONE ----
 *
 * "The write mask function is documented but missing on rk3566/8"
 * (vop2_cfg_done): a plain write of one port's bit clears another port's
 * that is still waiting for its frame start, and that port's flip is lost.
 * So the bits already set are kept. The caller serialises. */
MW_HC_INLINE mwh_u32 MwR68CfgDoneVal(mwh_u32 Now, mwh_u32 Add)
{
    return (Now & 7u) | Add;
}

/* ---- the IOMMU, both instances ---- */

#define R68_MMU_DTE_ADDR        0x00u
#define R68_MMU_STATUS          0x04u
#define R68_MMU_COMMAND         0x08u
#define R68_MMU_FAULT_ADDR      0x0Cu
#define R68_MMU_INT_RAWSTAT     0x14u
#define R68_MMU_INT_CLEAR       0x18u
#define R68_MMU_INT_MASK        0x1Cu
#define R68_MMU_INT_STATUS      0x20u
#define R68_MMU_AUTO_GATING     0x24u
#define R68_MMU_ST_PAGING       0x1u
#define R68_MMU_ST_FAULT        0x2u
#define R68_MMU_ST_STALL        0x4u
#define R68_MMU_CMD_PAGING_ON   0u
#define R68_MMU_CMD_PAGING_OFF  1u
#define R68_MMU_CMD_STALL       2u
#define R68_MMU_CMD_UNSTALL     3u
#define R68_MMU_CMD_ZAP         4u
#define R68_MMU_CMD_RESET       6u
#define R68_MMU_IRQS            3u          /* page fault, bus error */
#define R68_MMU_IRQ_BUS         2u
#define R68_MMU_DTE_DUMMY       0xCAFEB000u /* DTE_ADDR_DUMMY, the bits that read back */

MW_HC_INLINE mwh_u32 MwR68Mmu(unsigned I)
{
    return I ? R68_VOP_MMU1 : R68_VOP_MMU0;
}

/* Both instances' status under Mask is Want, within N x 50 us. */
MW_HC_INLINE int MwR68MmuWait(const MW_R68_IO *Io, mwh_u32 Mask, mwh_u32 Want, unsigned N)
{
    for (unsigned i = 0; i < N; i++) {
        if ((Io->Rd(Io->Ctx, R68_VOP_MMU0 + R68_MMU_STATUS) & Mask) == Want &&
            (Io->Rd(Io->Ctx, R68_VOP_MMU1 + R68_MMU_STATUS) & Mask) == Want)
            return 1;
        Io->Us(Io->Ctx, 50);
    }
    return 0;
}

MW_HC_INLINE int MwR68MmuFaulted(const MW_R68_IO *Io)
{
    for (unsigned i = 0; i < 2; i++) {
        mwh_u32 st = Io->Rd(Io->Ctx, MwR68Mmu(i) + R68_MMU_STATUS);
        if ((st & R68_MMU_ST_PAGING) && (st & R68_MMU_ST_FAULT))
            return 1;
    }
    return 0;
}

/* Every register of both instances reset, translation off: the way out of
 * a page fault. Completing the fault and turning paging off did not work on
 * an instance that sat in one (board, 2026-12-12: status 0x28B for good).
 * 0 if an instance did not come back. Up to 10 ms each. */
MW_HC_INLINE int MwR68MmuReset(const MW_R68_IO *Io)
{
    int ok = 1;

    for (unsigned i = 0; i < 2; i++) {
        mwh_u32 b = MwR68Mmu(i);
        unsigned n;
        Io->Wr(Io->Ctx, b + R68_MMU_INT_MASK, 0);
        Io->Wr(Io->Ctx, b + R68_MMU_DTE_ADDR, R68_MMU_DTE_DUMMY);
        Io->Wr(Io->Ctx, b + R68_MMU_COMMAND, R68_MMU_CMD_RESET);
        for (n = 0; n < 200 && Io->Rd(Io->Ctx, b + R68_MMU_DTE_ADDR) != 0; n++)
            Io->Us(Io->Ctx, 50);
        if (n == 200)
            ok = 0;
    }
    return ok && MwR68MmuWait(Io, R68_MMU_ST_PAGING | R68_MMU_ST_FAULT, 0, 1);
}

/* rk_iommu_enable: a reset if an instance still translates (on the board
 * it went on without one from the state the firmware leaves), the
 * directory, zap, the interrupts (Irq: only with an ISR to take them),
 * "Workaround for iommu blocked", paging. 0: translation is off. */
MW_HC_INLINE int MwR68MmuOn(const MW_R68_IO *Io, mwh_u32 Dte, int Irq)
{
    if (!MwR68MmuWait(Io, R68_MMU_ST_PAGING | R68_MMU_ST_FAULT, 0, 1) && !MwR68MmuReset(Io))
        return 0;
    for (unsigned i = 0; i < 2; i++) {
        mwh_u32 b = MwR68Mmu(i);
        Io->Wr(Io->Ctx, b + R68_MMU_DTE_ADDR, Dte);
        Io->Wr(Io->Ctx, b + R68_MMU_COMMAND, R68_MMU_CMD_ZAP);
        Io->Wr(Io->Ctx, b + R68_MMU_INT_CLEAR, R68_MMU_IRQS);   /* none left from before (MwR68ScanBad) */
        Io->Wr(Io->Ctx, b + R68_MMU_INT_MASK, Irq ? R68_MMU_IRQS : 0);
        Io->Wr(Io->Ctx, b + R68_MMU_AUTO_GATING, Io->Rd(Io->Ctx, b + R68_MMU_AUTO_GATING) | 0x80000000u);
    }
    for (unsigned i = 0; i < 2; i++)
        Io->Wr(Io->Ctx, MwR68Mmu(i) + R68_MMU_COMMAND, R68_MMU_CMD_PAGING_ON);
    if (MwR68MmuWait(Io, R68_MMU_ST_PAGING, R68_MMU_ST_PAGING, 200))
        return 1;
    (void)MwR68MmuReset(Io);            /* never one instance on and one off */
    return 0;
}

/* rk_iommu_disable, and the reset when that does not do it. The windows are
 * on physically contiguous buffers entered at their own addresses by now.
 * 0: still translating. */
MW_HC_INLINE int MwR68MmuOff(const MW_R68_IO *Io)
{
    if (!MwR68MmuFaulted(Io)) {
        int off;
        for (unsigned i = 0; i < 2; i++)
            Io->Wr(Io->Ctx, MwR68Mmu(i) + R68_MMU_COMMAND, R68_MMU_CMD_STALL);
        (void)MwR68MmuWait(Io, R68_MMU_ST_STALL, R68_MMU_ST_STALL, 200);
        for (unsigned i = 0; i < 2; i++)
            Io->Wr(Io->Ctx, MwR68Mmu(i) + R68_MMU_COMMAND, R68_MMU_CMD_PAGING_OFF);
        off = MwR68MmuWait(Io, R68_MMU_ST_PAGING, 0, 200);
        for (unsigned i = 0; i < 2; i++) {
            Io->Wr(Io->Ctx, MwR68Mmu(i) + R68_MMU_INT_MASK, 0);
            Io->Wr(Io->Ctx, MwR68Mmu(i) + R68_MMU_COMMAND, R68_MMU_CMD_UNSTALL);
        }
        if (off)
            return 1;
    }
    return MwR68MmuReset(Io);
}

/* ---- is the picture still coming? ----
 *
 * Asked at every vsync tick and from the hot-plug thread (Windows turns
 * the vsync off on an idle desktop) while the IOMMU is to be translating.
 * Any answer but 0 ends scan-out until the next start: the windows go back
 * to the framebuffers, which are read with translation off, and the CPU
 * copies. It costs speed at most, so in doubt it says bad. */
#define MW_R68_BAD_FAULT        0x01u       /* a page fault: both ports' fetch stops */
#define MW_R68_BAD_BUS          0x02u       /* a bus error on a table walk (RK_MMU_IRQ_BUS_ERROR) */
#define MW_R68_BAD_OFF          0x04u       /* an instance that does not translate */
#define MW_R68_BAD_DTE          0x08u       /* or not with our directory */
#define MW_R68_BAD_EMPTY        0x10u       /* a port that keeps running dry */

MW_HC_INLINE mwh_u32 MwR68ScanBad(const MW_R68_IO *Io, mwh_u32 Dte)
{
    mwh_u32 bad = 0;

    for (unsigned i = 0; i < 2; i++) {
        mwh_u32 b = MwR68Mmu(i), st = Io->Rd(Io->Ctx, b + R68_MMU_STATUS);
        if (!(st & R68_MMU_ST_PAGING))
            bad |= MW_R68_BAD_OFF;
        else if (st & R68_MMU_ST_FAULT)
            bad |= MW_R68_BAD_FAULT;
        if (Io->Rd(Io->Ctx, b + R68_MMU_INT_RAWSTAT) & R68_MMU_IRQ_BUS)
            bad |= MW_R68_BAD_BUS;
        if ((Io->Rd(Io->Ctx, b + R68_MMU_DTE_ADDR) ^ Dte) & 0xFFFFF000u)
            bad |= MW_R68_BAD_DTE;
    }
    return bad;
}

/* VP_INT_POST_BUF_EMPTY, which mainline reports as an error: the port had
 * no pixels in time. Once is a glitch. Every check that finds it in one of
 * the ports of Vps counts one up, every other one down; MW_R68_DRY_MAX
 * (half a second of vsyncs) is a dead or starved picture. On the board
 * with CPU copies (2026-12-13, Chk1_VpRaw 0x2AF and 0x3AD) it was not set
 * on HDMI's port 3 s after the mode set. */
#define R68_INT_POST_BUF_EMPTY  (1u << 4)
#define MW_R68_DRY_MAX          30u

MW_HC_INLINE mwh_u32 MwR68Dry(const MW_R68_IO *Io, mwh_u32 Vps, unsigned *Count)
{
    int dry = 0;

    for (unsigned vp = 0; vp < 3; vp++) {
        if (!((Vps >> vp) & 1u) || !(Io->Rd(Io->Ctx, R68_VP_INT_RAW(vp)) & R68_INT_POST_BUF_EMPTY))
            continue;
        Io->Wr(Io->Ctx, R68_VP_INT_CLR(vp), R68_INT_POST_BUF_EMPTY << 16 | R68_INT_POST_BUF_EMPTY);
        dry = 1;
    }
    if (dry)
        ++*Count;
    else if (*Count != 0)
        --*Count;
    return *Count >= MW_R68_DRY_MAX ? MW_R68_BAD_EMPTY : 0;
}

/* ---- the guard (Rk356xIommuGuard) ----
 *
 * What the driver cannot see (a hang, a screen that is black all the same)
 * must not come back at every start. The guard is written to disk before
 * translation goes on, and cleared once scan-out has run MW_R68_PROVE_MS
 * with flips and without trouble. A start that finds it set copies. So the
 * way out of a black screen is to cut the power within two minutes. */
#define MW_R68_GUARD_CLEAR      0u
#define MW_R68_GUARD_TRYING     1u          /* started, not proven */
#define MW_R68_GUARD_FAILED     2u          /* MwR68ScanBad or MwR68Dry ended it */
#define MW_R68_PROVE_MS         120000u

/* Rk356xIommu: 0 off, 1 on unless the guard is set, 2 on without a guard
 * and with MwR68Dry only traced (for tests). */
MW_HC_INLINE int MwR68IommuUse(mwh_u32 Setting, mwh_u32 Guard)
{
    return Setting >= 2 || (Setting == 1 && Guard == MW_R68_GUARD_CLEAR);
}

/* 1: proven. *Since: when it was first seen good, 0 not yet. Now and Since
 * in ms. */
MW_HC_INLINE int MwR68Proven(unsigned long long Now, int Good, unsigned long long *Since)
{
    if (!Good) {
        *Since = 0;
        return 0;
    }
    if (*Since == 0)
        *Since = Now ? Now : 1;
    return Now - *Since >= MW_R68_PROVE_MS && Now > *Since;
}

/* ---- the VOP2's interrupt (GIC SPI 148 = GSIV 180, shared with its IOMMU) ---- */

#define R68_VOP_GSIV            180u
#define R68_VP_INT_EN(vp)       (0xA0u + (mwh_u32)(vp) * 0x10u)
#define R68_VP_INT_STATUS(vp)   (0xA8u + (mwh_u32)(vp) * 0x10u)
#define R68_INT_FS_FIELD        (1u << 5)
#define R68_VPS                 3u

#define MW_R68_IRQ_FAULT        0x100u      /* with the ports' bits 2:0 */

/* The interrupt's causes, taken and cleared as vop2_isr and rk_iommu_irq
 * do: bit n, a frame started on port n; MW_R68_IRQ_FAULT, an IOMMU
 * instance faulted. A faulted instance is masked, not completed, and its
 * cause is left for the DPC to see (MwR68ScanBad), which resets it
 * (MwR68MmuReset). *Any: the interrupt was the VOP2's. */
MW_HC_INLINE mwh_u32 MwR68IrqTake(const MW_R68_IO *Io, int *Any)
{
    mwh_u32 out = 0;

    *Any = 0;
    for (unsigned vp = 0; vp < R68_VPS; vp++) {
        mwh_u32 st = Io->Rd(Io->Ctx, R68_VP_INT_STATUS(vp)) & 0xFFFFu;
        if (st == 0)
            continue;
        Io->Wr(Io->Ctx, R68_VP_INT_CLR(vp), st << 16 | st);
        *Any = 1;
        if (st & R68_INT_FS_FIELD)
            out |= 1u << vp;
    }
    for (unsigned i = 0; i < 2; i++) {
        mwh_u32 st = Io->Rd(Io->Ctx, MwR68Mmu(i) + R68_MMU_INT_STATUS);
        if (st == 0)
            continue;
        Io->Wr(Io->Ctx, MwR68Mmu(i) + R68_MMU_INT_MASK, 0);
        *Any = 1;
        out |= MW_R68_IRQ_FAULT;
    }
    return out;
}

/* The frame-start interrupt of the ports in Vps (bits), off for the rest. */
MW_HC_INLINE void MwR68IrqEnable(const MW_R68_IO *Io, mwh_u32 Vps)
{
    for (unsigned vp = 0; vp < R68_VPS; vp++) {
        Io->Wr(Io->Ctx, R68_VP_INT_CLR(vp), R68_INT_FS_FIELD << 16 | R68_INT_FS_FIELD);
        Io->Wr(Io->Ctx, R68_VP_INT_EN(vp), R68_INT_FS_FIELD << 16 | ((Vps >> vp) & 1u ? R68_INT_FS_FIELD : 0));
    }
}

/* Which flip a frame start completes (vop2_isr: only once the port's
 * CFG_DONE bit has gone). Shown was read before CfgDone, and is written by a
 * flip after CFG_DONE: a new address with its bit gone is on the screen. A
 * bit that stays for three frames is not a flip waiting (a port that takes
 * nothing): the flip is reported all the same, or Windows waits for it for
 * ever. */
typedef struct _MW_R68_LATCH {
    unsigned long long Last;
    unsigned Waited;
} MW_R68_LATCH;

MW_HC_INLINE unsigned long long MwR68Latch(MW_R68_LATCH *L, unsigned long long Shown, mwh_u32 CfgDone, mwh_u32 VpBit)
{
    if ((CfgDone & VpBit) == 0 || L->Last == 0 || ++L->Waited >= 3) {
        L->Last = Shown;
        L->Waited = 0;
    }
    return L->Last;
}

/* The timer stays armed under the interrupt and stands in for a source
 * whose port has raised none for two periods (off, or an interrupt that
 * never comes). Srcs: the sources (bits) the tick still has to do. */
MW_HC_INLINE mwh_u32 MwR68TimerSrcs(unsigned long long Now, const long long *Last, unsigned N,
                                    unsigned long long Period)
{
    mwh_u32 s = 0;

    for (unsigned i = 0; i < N; i++)
        if (Last[i] == 0 || Now - (unsigned long long)Last[i] >= 2 * Period)
            s |= 1u << i;
    return s;
}
