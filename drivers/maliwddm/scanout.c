/* Scan-out of a primary by the display controller, in place of the copy
 * to the firmware framebuffer (docs/PERF.md, stage 2).
 *
 * The RK3576's VOP2 takes one address for the window it shows, and a
 * primary's pages are wherever VidMm found them. The VOP2 has an IOMMU of
 * its own (two instances, 0x27d07e00 and 0x27d07f00, "rockchip,iommu-v2"),
 * so a primary gets a fixed range of IO addresses and its pages are entered
 * there when VidMm maps it, from the same page list the Mali's MMU is
 * given. The firmware framebuffer is entered at its own physical address,
 * so the picture the VOP2 is already showing survives the moment
 * translation is switched on, and the bugcheck screen and a hand-back have
 * something to return to.
 *
 * A flip is then two writes: ESMART0's address, and the port's "config
 * done". The window's size, stride and format are the firmware's and are
 * the primary's too, or the primary is not scanned out and is copied.
 *
 * The VOP2's own registers are only ever written here. On this SoC reading
 * them back has cost the HDMI signal before (in the firmware). The IOMMU's
 * registers are read, as Linux reads them.
 *
 * It is on from the start unless the ScanOut setting (a DWORD in Device
 * Parameters) is 0; MW_ESCAPE_SCANOUT turns it on and off while running.
 * Until 2026-11-21 it was off unless the setting was 1, so every flip on
 * a board nobody had run "m5test scan 5" on was a CPU copy: about 25 ms a
 * frame on the TaishanPi 3M's 800x1280 panel.
 *
 * Rotation does not stop it. The source mode, and so every shared
 * primary, keeps the panel's own size at every rotation and DWM draws the
 * desktop already turned into it (display.c), so a 90 or 270 degree
 * desktop is scanned out like an unturned one. The VOP2 itself cannot
 * turn a picture by 90 or 270 degrees: on the RK3576 the Esmart windows
 * can only mirror vertically and the Cluster windows only mirror
 * (rk3576_vop_win_data in mainline rockchip_vop2_reg.c). Only a primary of
 * the turned size would need that, and it is copied (MwFlipDegrees).
 *
 * If the IOMMU reports a fault while a primary is shown, MwScanCheck puts
 * the window back on the framebuffer and flips are copied from then on.
 *
 * Smaller source modes (ScaledModes, docs/DISPLAY-MODES.md). The window
 * scales: committing a source mode smaller than the firmware's sets
 * Esmart0's size, position and scaler for it (MwScanScale, values from
 * scale.h) and from then on the window reads that size, from the top left
 * of the framebuffer or from a primary of that size. So both ways of
 * putting a frame on the screen keep working unchanged: a flip of a
 * primary of that size is the same two writes (three when its stride is
 * not the framebuffer's), and the copy puts the picture where it always
 * did, in the top left corner, which is now what the window stretches.
 * The mode back at the firmware's size, the device stopping or handing
 * the display back, and D3, put the firmware's window back
 * (MwScanNativeWindow). At HdmiHpd 3 none of this runs: hdmi.c sets real
 * modes there. */

#include "maliwddm.h"

/* The SoC's VOP2 (MwScanStart sets them): the RK3576's at 0x27D00000
 * with its IOMMU at +0x7E00/+0x7F00, the RK3568's at 0xFE040000 with
 * vop_mmu at +0x3E00/+0x3F00 (rk356x-base.dtsi; "rockchip,rk3568-iommu"
 * is the same v2 format, iommu_data_ops_v2). Both have CFG_DONE at 0 and
 * Esmart0 at 0x1800. */
#define VOP_PA                  (A->VopPa)
#define VOP_SIZE                (A->VopMapSize)
#define VOP_CFG_DONE            0x0000u
#define VOP_ESMART0_YRGB_MST    0x1814u
#define VOP_MMU0                (A->VopMmu0)
#define VOP_MMU1                (A->VopMmu1)

#define VMMU_DTE_ADDR            0x00
#define VMMU_STATUS              0x04
#define VMMU_COMMAND             0x08
#define VMMU_INT_MASK            0x1C
#define VMMU_AUTO_GATING         0x24
#define VMMU_STATUS_PAGING       0x1u
#define VMMU_STATUS_STALL        0x4u
#define VMMU_CMD_ENABLE_PAGING   0
#define VMMU_CMD_DISABLE_PAGING  1
#define VMMU_CMD_ENABLE_STALL    2
#define VMMU_CMD_DISABLE_STALL   3
#define VMMU_CMD_ZAP_CACHE       4
#define VMMU_CMD_PAGE_FAULT_DONE 5
#define VMMU_PAGE_FAULT_ADDR    0x0C
#define VMMU_STATUS_FAULT        0x2u

/* IO addresses. DRAM starts at 0x40000000 on the RK3576, so the firmware
 * framebuffer, entered at its physical address, cannot be down here. On
 * the RK3566 DRAM starts at 0: the slots go where no framebuffer entered
 * at its own address is (IovaBase). */
#define SCAN_IOVA_BASE          (A->ScanIovaBase)
#define SCAN_PT_SPAN            0x00400000u     /* one page table: 4 MB */
/* A slot is the framebuffer's size rounded up to whole page tables, so the
 * mode the firmware set decides it: 8 MB at 1920x1080, 16 at 2560x1440,
 * 36 at 3840x2160. Six of the largest end below 0x40000000. */
#define SCAN_SLOT_BYTES         (A->ScanSlotBytes)
#define SCAN_SLOT_PAGES         (SCAN_SLOT_BYTES >> PAGE_SHIFT)
#define SCAN_TABLES             (A->ScanTablesTotal)
#define SCAN_SLOT_MAX           0x04000000u     /* 64 MB */

static __inline void W(MW_ADAPTER *A, ULONG Off, ULONG V)
{
    MwWinNote(&A->Hdmi, Off, V);
    WRITE_REGISTER_ULONG((PULONG)(A->VopVa + Off), V);
}

static __inline ULONG R(MW_ADAPTER *A, ULONG Off)
{
    return READ_REGISTER_ULONG((PULONG)(A->VopVa + Off));
}

/* A port's config done. RK3566: with the other ports' kept (rk356x.c). */
static void CfgDone(MW_ADAPTER *A, ULONG Val)
{
    if (A->Hdmi.R68)
        MwR68CfgDone(A, A->VopVa, Val);
    else
        W(A, VOP_CFG_DONE, Val);
}

/* The v2 entry: bits 31:12 of the address in place, 35:32 in 11:8, 39:36
 * in 7:4 (rk_mk_dte_v2 in Linux). */
static ULONG Entry(ULONG64 Pa, ULONG Flags)
{
    return (ULONG)(Pa & 0xFFFFF000u) | (ULONG)((Pa >> 32) & 0xF) << 8 | (ULONG)((Pa >> 36) & 0xF) << 4 | Flags;
}

static PULONG Table(MW_ADAPTER *A, ULONG Index)
{
    return (PULONG)((PUCHAR)A->ScanTables + (SIZE_T)Index * PAGE_SIZE);
}

/* The page table for an IO address, entered in the directory on first use. */
static PULONG TableFor(MW_ADAPTER *A, ULONG Iova)
{
    PULONG dt = Table(A, 0);
    ULONG d = Iova >> 22;

    if ((dt[d] & 1) == 0) {
        if (A->ScanTablesUsed >= SCAN_TABLES)
            return NULL;
        dt[d] = Entry((ULONG64)A->ScanTablesPa.QuadPart + (ULONG64)A->ScanTablesUsed * PAGE_SIZE, 1);
        A->ScanTablesUsed++;
    }
    return (PULONG)((PUCHAR)A->ScanTables +
                    (SIZE_T)(((ULONG64)(dt[d] & 0xFFFFF000u) - (ULONG64)A->ScanTablesPa.QuadPart)));
}

static BOOLEAN Enter(MW_ADAPTER *A, ULONG Iova, ULONG64 Pa)
{
    PULONG pt = TableFor(A, Iova);

    if (pt == NULL)
        return FALSE;
    pt[(Iova >> 12) & 0x3FF] = Entry(Pa, 0x2 | 0x1);    /* readable, valid */
    return TRUE;
}

static void Zap(MW_ADAPTER *A)
{
    KeMemoryBarrier();
    if (A->ScanPaging) {
        W(A, VOP_MMU0 + VMMU_COMMAND, VMMU_CMD_ZAP_CACHE);
        W(A, VOP_MMU1 + VMMU_COMMAND, VMMU_CMD_ZAP_CACHE);
    }
}

static BOOLEAN WaitStatus(MW_ADAPTER *A, ULONG Mask, ULONG Want)
{
    for (int i = 0; i < 200; i++) {
        if ((R(A, VOP_MMU0 + VMMU_STATUS) & Mask) == Want && (R(A, VOP_MMU1 + VMMU_STATUS) & Mask) == Want)
            return TRUE;
        KeStallExecutionProcessor(50);
    }
    return FALSE;
}

/*
 * The RK3588 (TaishanPi 4M, docs/G610-M6.md): the VOP2 at 0xFDD90000 with
 * vop_mmu at +0x7E00 and +0x7F00 ("rockchip,rk3588-iommu", the v2 format of
 * the RK3568's), DRAM from 0 as on the RK3566. The firmware shows its
 * framebuffer on the primary plane of the port it drives (edk2-rk3588
 * Vop2Dxe: Esmart<n> on VP<n>; on the 4M, HDMI1, Esmart2 on VP2). Which
 * window that is, and its port, are read here: the Esmart window that is
 * on and reads the framebuffer, and its port from OVL_PORT_SEL (mainline
 * rockchip_vop2_reg.c: RK3568_OVL_PORT_SEL 0x604, Esmart0..3 in bits
 * 25:24, 27:26, 29:28, 31:30). Reads only, as the VOP peek already does on
 * this SoC. FALSE when no such window is found: every flip stays a copy.
 */
#define R88_VOP_PA              0xFDD90000u
#define R88_VOP_SIZE            0x8000u
#define R88_ESMART_BASE(n)      (0x1800u + (n) * 0x200u)
#define R88_WIN_REGION0_CTRL    0x10u   /* bit 0: WIN0_EN (mainline RK3568_SMART_REGION0_CTRL) */
#define R88_WIN_YRGB_MST        0x14u
#define R88_WIN_VIR             0x1Cu
#define R88_OVL_PORT_SEL        0x608u  /* 0x604 is OVL_LAYER_SEL */

static BOOLEAN R88Window(MW_ADAPTER *A)
{
    PHYSICAL_ADDRESS pa;
    PUCHAR v;
    ULONG fbLo = A->Fb.PhysicAddress.LowPart, sel, win = 4, vp;

    A->VopPa = R88_VOP_PA;
    A->VopMapSize = R88_VOP_SIZE;
    A->VopMmu0 = 0x7E00u;
    A->VopMmu1 = 0x7F00u;
    pa.QuadPart = R88_VOP_PA;
    v = (PUCHAR)MmMapIoSpaceEx(pa, R88_VOP_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
    if (v == NULL)
        return FALSE;
    for (ULONG n = 0; n < 4 && win == 4; n++) {
        ULONG ctrl = READ_REGISTER_ULONG((PULONG)(v + R88_ESMART_BASE(n) + R88_WIN_REGION0_CTRL));
        ULONG mst = READ_REGISTER_ULONG((PULONG)(v + R88_ESMART_BASE(n) + R88_WIN_YRGB_MST));
        if ((ctrl & 1) && mst == fbLo)
            win = n;
    }
    /* None: the window hdmi.c took for its mode sets (R88_AnyWin). */
    if (win == 4 && A->Hdmi.R88 && A->Hdmi.R88AnyWin)
        win = A->Hdmi.R88Win;
    sel = READ_REGISTER_ULONG((PULONG)(v + R88_OVL_PORT_SEL));
    MmUnmapIoSpace(v, R88_VOP_SIZE);
    MwLog(A, L"ScanR88Window", win);
    MwLog(A, L"ScanR88PortSel", sel);
    if (win == 4) {
        MwLog(A, L"ScanOutSoc", 0);
        return FALSE;
    }
    vp = (sel >> (24 + 2 * win)) & 3;
    MwLog(A, L"ScanR88Vp", vp);
    A->Win0Mst = R88_ESMART_BASE(win) + R88_WIN_YRGB_MST;
    A->Win0Vir = R88_ESMART_BASE(win) + R88_WIN_VIR;
    A->Win0Cfg = MwCfgDone(vp);
    return TRUE;
}

/* RK3566, before translation goes on at a start: the guard on disk
 * (rk3568_scan.h). FALSE when it did not get there: then no scan-out. */
static BOOLEAN R68GuardSet(MW_ADAPTER *A)
{
    MW_HDMI *H = &A->Hdmi;

    if (!H->R68 || !H->R68Guarded)
        return TRUE;
    MwSetSetting(A, L"Rk356xIommuGuard", MW_R68_GUARD_TRYING);
    H->R68Guard = MwSetting(A, L"Rk356xIommuGuard", MW_R68_GUARD_CLEAR);
    MwLog(A, L"R68_Guard", H->R68Guard);
    return H->R68Guard == MW_R68_GUARD_TRYING;
}

/* Tables only; no register is touched. PASSIVE_LEVEL, after the
 * framebuffer is known. */
void MwScanStart(MW_ADAPTER *A)
{
    PHYSICAL_ADDRESS lo = {0}, hi, vop;
    ULONG64 fb = (ULONG64)A->Fb.PhysicAddress.QuadPart;
    ULONG64 res = A->Hdmi.ResVa != NULL ? (ULONG64)A->Hdmi.ResPa.QuadPart : 0;
    /* UsbcDp: DP's own framebuffer, entered the same way (hpd.c MwHpdReserve). */
    ULONG64 dpr = A->Hdmi.Dp.ResVa != NULL ? (ULONG64)A->Hdmi.Dp.ResPa.QuadPart : 0;
    SIZE_T dprBytes = A->Hdmi.Dp.ResBytes;
    /* HwCursor: the cursor buffers (vop2x.c), entered at their own address too. */
    ULONG64 cur = A->Vx.BufVa != NULL ? (ULONG64)A->Vx.BufPa.QuadPart : 0;
    SIZE_T curBytes = A->Vx.BufBytes;
    SIZE_T n;

    A->ScanReady = FALSE;
    A->Win0Mst = VOP_ESMART0_YRGB_MST;
    A->Win0Vir = MW_ESMART0_VIR;
    A->Win0Cfg = 0x00018001;
    A->ScanR88 = A->Gpu.Soc != NULL && A->Gpu.Soc->Id == MK_SOC_RK3588 && MwSetting(A, L"Rk3588Scan", 1) != 0;
    if (A->Hdmi.Four)
        RtlZeroMemory(&A->Afbc, sizeof(A->Afbc));       /* a port has one window there */
    else
        MwAfbcSettings(A);
    A->VopPa = 0x27D00000u;
    A->VopMapSize = 0x8000u;
    A->VopMmu0 = 0x7E00u;
    A->VopMmu1 = 0x7F00u;
    A->ScanIovaBase = 0x10000000u;
    if (A->Hdmi.R68) {
        A->VopPa = R68_VOP_PA;
        A->VopMapSize = R68_VOP_SIZE;
        A->VopMmu0 = R68_VOP_MMU0;
        A->VopMmu1 = R68_VOP_MMU1;
        /* Source 0 starts on the firmware's screen: Esmart0 on the panel's
         * port, or on VP0 for HDMI (rk356x.c). */
        if (A->Hdmi.R68Dsi)
            A->Win0Cfg = MwCfgDone(A->Hdmi.R68PanelVp);
    }
    /* HdmiExtend: room for both sources' primaries (DWM keeps three or so
     * per source). Without it the six there always were. */
    A->ScanSlotCount = (A->Hdmi.ExtendSetting || A->Hdmi.Dp.Setting) && A->Hdmi.Level >= 3 ? MW_SCAN_SLOTS_DUAL
                                                                                             : MW_SCAN_SLOTS;
    if (A->Hdmi.Four)
        A->ScanSlotCount = MW_SCAN_SLOTS_MAX;
    /* The RK3576's VOP2 only (malisoc.h). Elsewhere ScanReady stays FALSE:
     * every flip is copied into the firmware's framebuffer (command.c),
     * no smaller source modes, and nothing in this file runs. */
    if (!MwSocHas(A, MK_SOC_CAP_RK3576_DISPLAY) && !A->Hdmi.R68 && !A->ScanR88) {
        MwLog(A, L"ScanOutSoc", 0);
        return;
    }
    if (A->ScanR88 && !R88Window(A))
        return;
    /* RK3566: the VOP2 IOMMU only with Rk356xIommu 1. Without it (the
     * default) the VOP2 reads physical addresses as the firmware left it:
     * the panel the firmware's framebuffer, HDMI the reserved one, both
     * contiguous, and every flip is a CPU copy into them (command.c, hpd.c
     * MwDualCopy). The board run that faulted with it on (2026-12-12) had
     * HDMI on Esmart1, which reads Esmart0's buffer on the RK3566
     * (rk3568_scan.h); it has not been tried with Smart0 since. */
    if (A->Hdmi.R68 && !A->Hdmi.R68Iommu) {
        MwLog(A, L"ScanOutIommu", 0);
        return;
    }
    if (A->Hdmi.R68 && !MwR68ScanWindowsOk(A->Hdmi.R68WinOn)) {
        MwLog(A, L"ScanMirrorWin", A->Hdmi.R68WinOn);
        return;
    }
    if (A->Hdmi.R68 || A->ScanR88) {
        /* Translation already on (a start after a stop that could not turn
         * it off): its tables were the last start's. Not used. */
        PHYSICAL_ADDRESS mp;
        PUCHAR v;
        mp.QuadPart = (LONGLONG)VOP_PA + VOP_MMU0;
        v = (PUCHAR)MmMapIoSpaceEx(mp, 0x200, PAGE_READWRITE | PAGE_NOCACHE);
        if (v != NULL) {
            ULONG s0 = READ_REGISTER_ULONG((PULONG)(v + VMMU_STATUS));
            ULONG s1 = READ_REGISTER_ULONG((PULONG)(v + 0x100 + VMMU_STATUS));
            MmUnmapIoSpace(v, 0x200);
            MwLog(A, L"ScanMmuAtStart", (s0 & 0xFFFF) | s1 << 16);
            if ((s0 | s1) & VMMU_STATUS_PAGING) {
                /* RK3566: reset, which turns it off; the windows are on
                 * buffers entered at their own addresses. */
                MW_R68_IO io = MwR68Io(A->Hdmi.R68Vop);
                if (!A->Hdmi.R68 || !MwR68MmuReset(&io))
                    return;
            }
        }
    }
    {
        ULONG64 dram = (A->Hdmi.R68 || A->ScanR88) ? 0 : 0x40000000ull;
        if (A->FbVa == NULL || A->FbSize == 0 || fb < dram || fb + A->FbSize > 0x100000000ull)
            return;
        if (res != 0 && (res < dram || res + A->Hdmi.ResBytes > 0x100000000ull))
            res = 0;
        if (dpr != 0 && (dpr < dram || dpr + dprBytes > 0x100000000ull))
            dpr = 0;
        if (cur != 0 && (cur < dram || cur + curBytes > 0x100000000ull))
            cur = 0;
    }
    A->ScanSlotBytes = (ULONG)((A->FbSize + SCAN_PT_SPAN - 1) & ~((SIZE_T)SCAN_PT_SPAN - 1));
    /* HdmiHpd level 3 (hpd.c): the driver's own framebuffer is entered at its
     * address like the firmware's, and a slot must hold a primary of its
     * size. Without it (res 0) this is what it always was. */
    if (res != 0) {
        ULONG r = (ULONG)((A->Hdmi.ResBytes + SCAN_PT_SPAN - 1) & ~((SIZE_T)SCAN_PT_SPAN - 1));
        if (r > A->ScanSlotBytes)
            A->ScanSlotBytes = r;
    }
    if (dpr != 0) {
        ULONG r = (ULONG)((dprBytes + SCAN_PT_SPAN - 1) & ~((SIZE_T)SCAN_PT_SPAN - 1));
        if (r > A->ScanSlotBytes)
            A->ScanSlotBytes = r;
    }
    for (ULONG o = 0; A->Hdmi.Four && o < MW_OUTS; o++) {
        ULONG r = (ULONG)((A->Hdmi.Out[o].FbBytes + SCAN_PT_SPAN - 1) & ~((SIZE_T)SCAN_PT_SPAN - 1));
        if (A->Hdmi.Out[o].FbVa != NULL && r > A->ScanSlotBytes)
            A->ScanSlotBytes = r;
    }
    /* AfbcScanOut: a compressed primary has headers and whole blocks on top
     * (1920x1080 linear fits 8 MB, compressed it does not). */
    if (A->Afbc.Setting != 0) {
        ULONG r = MwAfbcBound((ULONG)max(max(A->FbSize, res != 0 ? A->Hdmi.ResBytes : 0), dpr != 0 ? dprBytes : 0));
        r = (r + SCAN_PT_SPAN - 1) & ~(SCAN_PT_SPAN - 1);
        if (r > A->ScanSlotBytes)
            A->ScanSlotBytes = r;
    }
    if (A->ScanSlotBytes > SCAN_SLOT_MAX)
        return;
    /* RK3566: also every buffer the firmware's windows read, and a guard
     * of 64 KB after each framebuffer (rk356x.c WindowsAtStart). */
    {
        ULONG64 idPa[2 + MW_R68_WINS + MW_KEEP_MAX + MW_OUTS], idEnd[2 + MW_R68_WINS + MW_KEEP_MAX + MW_OUTS];
        ULONG ids = 0;
        /* A framebuffer an earlier start left that a window still reads
         * (fbkeep.c): HDMI's, while the panel is source 0. */
        for (ULONG i = 0; i < A->Hdmi.Keeps; i++)
            if (A->Hdmi.Keep[i].Why == MW_KEEP_HOLD && A->Hdmi.Level >= 3) {
                idPa[ids] = A->Hdmi.Keep[i].B.Pa;
                idEnd[ids++] = A->Hdmi.Keep[i].B.Pa + A->Hdmi.Keep[i].B.Bytes;
            }
        /* Displays4: every output's own framebuffer, the panel's when it
         * is not dxgkrnl's. */
        for (ULONG o = 0; A->Hdmi.Four && o < MW_OUTS; o++) {
            const MW_OUT *out = &A->Hdmi.Out[o];
            ULONG64 b = (ULONG64)out->FbPa.QuadPart;
            if (out->FbVa == NULL || b == fb || b + out->FbBytes > 0x100000000ull)
                continue;
            idPa[ids] = b & ~0xFFFull;
            idEnd[ids++] = (b + out->FbBytes + PAGE_SIZE - 1) & ~0xFFFull;
        }
        if (A->Hdmi.R68 || A->ScanR88) {
            idPa[ids] = fb & ~0xFFFull;
            idEnd[ids++] = fb + A->FbSize + 0x10000;
            if (res != 0) {
                idPa[ids] = res;
                idEnd[ids++] = res + A->Hdmi.ResBytes + 0x10000;
            }
            for (ULONG i = 0; A->Hdmi.R68 && i < A->Hdmi.R68Wins; i++) {
                idPa[ids] = A->Hdmi.R68WinPa[i];
                idEnd[ids++] = (ULONG64)A->Hdmi.R68WinPa[i] + A->Hdmi.R68WinBytes[i] + 0x10000;
            }
            for (ULONG i = 0; i < ids; i++)
                if (idEnd[i] > 0x100000000ull)
                    idEnd[i] = 0x100000000ull;
            {
                /* The first 256 MB-aligned range for every slot that
                 * holds none of what is entered at its own address. */
                ULONG64 span = (ULONG64)A->ScanSlotCount * A->ScanSlotBytes, b;
                for (b = 0x10000000ull; b + span <= 0xF0000000ull; b += 0x10000000ull) {
                    BOOLEAN clash = FALSE;
                    for (ULONG i = 0; i < ids; i++)
                        if (idPa[i] < b + span && idEnd[i] > b)
                            clash = TRUE;
                    /* UsbcDp's framebuffer, entered at its own address below. */
                    if (dpr != 0 && dpr < b + span && dpr + dprBytes > b)
                        clash = TRUE;
                    if (cur != 0 && cur < b + span && cur + curBytes > b)
                        clash = TRUE;
                    if (!clash)
                        break;
                }
                if (b + span > 0xF0000000ull)
                    return;
                A->ScanIovaBase = (ULONG)b;
                MwLog(A, L"ScanIovaBase", A->ScanIovaBase);
                MwLog(A, L"ScanFbPa", (ULONG)fb);
            }
        }
        A->ScanTablesTotal = 1 + (ULONG)(((fb + A->FbSize - 1) >> 22) - (fb >> 22) + 1) +
                             A->ScanSlotCount * (A->ScanSlotBytes / SCAN_PT_SPAN);
        if (res != 0)
            A->ScanTablesTotal += (ULONG)(((res + A->Hdmi.ResBytes - 1) >> 22) - (res >> 22) + 1);
        if (dpr != 0)
            A->ScanTablesTotal += (ULONG)(((dpr + dprBytes - 1) >> 22) - (dpr >> 22) + 1);
        if (cur != 0)
            A->ScanTablesTotal += (ULONG)(((cur + curBytes - 1) >> 22) - (cur >> 22) + 1);
        for (ULONG i = 0; i < ids; i++)
            A->ScanTablesTotal += (ULONG)(((idEnd[i] - 1) >> 22) - (idPa[i] >> 22) + 1);
        hi.QuadPart = 0xFFFFFFFFll;
        n = (SIZE_T)SCAN_TABLES * PAGE_SIZE;
        A->ScanTables = MmAllocateContiguousMemorySpecifyCache(n, lo, hi, lo, MmNonCached);
        if (A->ScanTables == NULL)
            return;
        RtlZeroMemory(A->ScanTables, n);
        A->ScanTablesPa = MmGetPhysicalAddress(A->ScanTables);
        A->ScanTablesUsed = 1;                  /* the directory */
        for (ULONG64 p = fb & ~0xFFFull; p < fb + A->FbSize; p += PAGE_SIZE)
            if (!Enter(A, (ULONG)p, p))
                goto fail;
        for (ULONG64 p = res; res != 0 && p < res + A->Hdmi.ResBytes; p += PAGE_SIZE)
            if (!Enter(A, (ULONG)p, p))
                goto fail;
        for (ULONG64 p = dpr; dpr != 0 && p < dpr + dprBytes; p += PAGE_SIZE)
            if (!Enter(A, (ULONG)p, p))
                goto fail;
        for (ULONG64 p = cur; cur != 0 && p < cur + curBytes; p += PAGE_SIZE)
            if (!Enter(A, (ULONG)p, p))
                goto fail;
        for (ULONG i = 0; i < ids; i++)
            for (ULONG64 p = idPa[i]; p < idEnd[i]; p += PAGE_SIZE)
                if (!Enter(A, (ULONG)p, p))
                    goto fail;
        if (ids != 0)
            MwLog(A, L"ScanTablesUsed", A->ScanTablesUsed);
    }
    vop.QuadPart = VOP_PA;
    A->VopVa = (PUCHAR)MmMapIoSpaceEx(vop, VOP_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
    if (A->VopVa == NULL)
        goto fail;
    for (int i = 0; i < MW_SCAN_SLOTS_MAX; i++) {
        A->ScanSlot[i] = NULL;
        A->ScanSlotLeft[i] = 0;
    }
    A->ScanWinIova = 0;
    for (ULONG x = 0; x < MW_SRC_EXTRA; x++)
        A->Hdmi.X[x].WinIova = 0;
    A->ScanSaved = A->ScanSlotWaits = 0;
    A->ScanReady = TRUE;
    A->Vx.BufMapped = cur != 0;
    A->Scaled = FALSE;
    A->WinTen = FALSE;
    A->TenFlips = 0;
    A->WinVir = A->Fb.Pitch / 4;
    MwAfbcStart(A);
    MwLog(A, L"ScanSlotBytes", A->ScanSlotBytes);
    /* On from the start unless the setting says 0 (m5test scan 4, or
     * reg add ... /v ScanOut /d 0), on the RK3588 too since the 4M ran
     * with it for every start of 2026-12-17. */
    A->ScanSetting = MwSetting(A, L"ScanOut", 1) != 0;
    MwLog(A, L"ScanOutSetting", A->ScanSetting);
    /* HDMI's window was left on something that is not entered here (fbkeep.c
     * FbNotHdmi): off until the first mode set, or its first read stops the
     * IOMMU, and with it every window on that bus. */
    if (A->Hdmi.FbNotHdmi && A->Hdmi.Level >= 3) {
        W(A, MW_ESMART_BASE(0) + MW_ESMART_REGION0_CTRL, 0);
        CfgDone(A, MwCfgDone(0));
        {
            LARGE_INTEGER frame;
            frame.QuadPart = -500000;           /* the frame it is in */
            KeDelayExecutionThread(KernelMode, FALSE, &frame);
        }
    }
    if (A->ScanSetting && R68GuardSet(A)) {
        MW_ESCAPE_SCANOUT_DATA d = {0};
        d.Mode = 1;
        MwScanSet(A, &d);
        MwLog(A, L"ScanOutAtStart", d.Status);
    }
    return;
fail:
    MmFreeContiguousMemorySpecifyCache(A->ScanTables, (SIZE_T)SCAN_TABLES * PAGE_SIZE, MmNonCached);
    A->ScanTables = NULL;
}

/* ---- which primary a window shows ----
 *
 * Every write of a window's address says which slot it is on now
 * (ScanWinIova, MW_SRC2 WinIova; 0 the framebuffer), before the register is
 * written and before Showing is set. The write takes effect at the next
 * frame start: a slot the window has just left is still read until then. */
#define SCAN_SLOT_HOLD          700000ull   /* 70 ms: a frame at 24 Hz and a clock tick */

/* A window goes off Iova now. Any IRQL. */
static void SlotLeft(MW_ADAPTER *A, ULONG Iova)
{
    ULONG s;

    if (Iova < SCAN_IOVA_BASE)
        return;                         /* 0: the framebuffer */
    s = (Iova - SCAN_IOVA_BASE) / SCAN_SLOT_BYTES;
    if (s < A->ScanSlotCount)
        A->ScanSlotLeft[s] = KeQueryInterruptTime();
}

static void WinMoves(MW_ADAPTER *A, volatile ULONG *Win, ULONG Iova)
{
    ULONG old = *Win;

    if (old == Iova)
        return;
    SlotLeft(A, old);
    *Win = Iova;
    KeMemoryBarrier();
}

/* Does the window show, or is it about to show, the primary at Iova. */
static BOOLEAN WinShows(BOOLEAN Showing, ULONG Win, ULONG Iova)
{
    return Showing && Iova != 0 && Win == Iova;
}

/* ---- 10-bit primaries (Hdmi10Bit, deep_calc.h, docs/HDR10.md) ----
 *
 * RK3576 only: an Esmart window there reads linear 10-bit RGB
 * (rockchip_vop2_reg.c formats_rk3576_esmart). Esmart0, the window HDMI
 * is shown through, takes the format of whatever it is pointed at: a
 * 10-bit primary, or an 8-bit one or a framebuffer. REGION0_CTRL is
 * written only when that changes, in the same config done as the address;
 * with no 10-bit primary nothing here is ever written. */
static BOOLEAN IsTen(const MW_ALLOCATION *P)
{
    return P != NULL && P->Format == D3DDDIFMT_A2B10G10R10;
}

static BOOLEAN TenWindow(MW_ADAPTER *A, ULONG Mst)
{
    return A->Hdmi.Switch && A->Hdmi.TenPrimaries && Mst == VOP_ESMART0_YRGB_MST;
}

static void WinFormat(MW_ADAPTER *A, ULONG Mst, BOOLEAN Ten)
{
    if (!TenWindow(A, Mst) || A->WinTen == Ten)
        return;
    A->WinTen = Ten;
    W(A, MW_ESMART_BASE(0) + MW_ESMART_REGION0_CTRL, MwDeepWinCtrl(Ten));
}

/* Esmart0 back to 8 bits, for a mode set about to point it at a
 * framebuffer (hdmi.c VpProgram). HwLock held. */
void MwScanWin8(MW_ADAPTER *A)
{
    if (A->WinTen && A->VopVa != NULL)
        WinFormat(A, VOP_ESMART0_YRGB_MST, FALSE);
}

/* A row of N pixels of P into an 8-bit surface. */
void MwCopyRow8(void *Dst, const void *Src, ULONG N, const MW_ALLOCATION *P)
{
    if (IsTen(P))
        MwDeepRow((mwh_u32 *)Dst, (const mwh_u32 *)Src, N);
    else
        RtlCopyMemory(Dst, Src, (SIZE_T)N * 4);
}

/* Does any source's window. */
static BOOLEAN AnyShows(const MW_ADAPTER *A, ULONG Iova)
{
    if (WinShows(A->ScanShowing, A->ScanWinIova, Iova))
        return TRUE;
    for (ULONG x = 0; x < MW_SRC_EXTRA; x++)
        if (WinShows(A->Hdmi.X[x].Showing, A->Hdmi.X[x].WinIova, Iova))
            return TRUE;
    for (ULONG s = 0; Iova != 0 && s < MW_OUTS; s++)
        for (LONG i = 0; i < A->Hdmi.Dup[s].N; i++)
            if (A->Hdmi.Dup[s].M[i].At == Iova)
                return TRUE;
    return FALSE;
}

/* Duplicate with Displays4: the windows of a source's other outputs, each on
 * its own port, to what they are to show. One writer at a time; one that
 * comes meanwhile leaves it to the first, which looks again after letting
 * go. A window whose port is being set is left for the next vsync
 * (four.c MwFourDupTick). Any IRQL. */
void MwDupPush(MW_ADAPTER *A, MW_DUP *D)
{
    PUCHAR vop = A->VopVa != NULL ? A->VopVa : A->Hdmi.Vop;
    BOOLEAN again;

    if (D->N == 0 || vop == NULL)
        return;
    do {
        if (InterlockedExchange(&D->Pushing, 1) != 0)
            return;
        for (LONG i = 0; i < D->N; i++) {
            MW_MIRROR *m = &D->M[i];
            ULONG want = D->Upright ? D->UpAt : D->Lead;
            if (m->Mst == 0 || m->At == want || MwFlipHeld(A, m->Cfg) || A->Hdmi.Hold)
                continue;
            SlotLeft(A, m->At);
            m->At = want;
            MwWinNote(&A->Hdmi, m->Mst, want);
            WRITE_REGISTER_ULONG((PULONG)(vop + m->Mst), want);
            WRITE_REGISTER_ULONG((PULONG)(vop + VOP_CFG_DONE), m->Cfg);
        }
        InterlockedExchange(&D->Pushing, 0);
        again = FALSE;
        for (LONG i = 0; i < D->N; i++)
            again = again || (D->M[i].Mst != 0 && D->M[i].At != (D->Upright ? D->UpAt : D->Lead) &&
                              !MwFlipHeld(A, D->M[i].Cfg) && !A->Hdmi.Hold);
    } while (again);
}

/* The window of source Src is on Addr now, and those of its duplicates. */
static void Leads(MW_ADAPTER *A, ULONG Src, ULONG Addr)
{
    A->Hdmi.Dup[Src].Lead = Addr;
    KeMemoryBarrier();
    if (A->Hdmi.Dup[Src].N != 0)
        MwDupPush(A, &A->Hdmi.Dup[Src]);
}

/* Back to the firmware framebuffer. Any IRQL. */
void MwScanToFb(MW_ADAPTER *A)
{
    if (!A->ScanReady || !A->ScanShowing || MwFlipHeld(A, A->Win0Cfg) || A->Hdmi.Hold)
        return;
    if (!A->Hdmi.Switch && A->WinVir != A->Fb.Pitch / 4) {
        A->WinVir = A->Fb.Pitch / 4;
        W(A, A->Win0Vir, A->WinVir);
    }
    MwAfbcOff(A);
    /* Source 0's window: Esmart0 on VP0 unless HdmiExtend has the panel,
     * source 0's, on VP2. */
    WinFormat(A, A->Win0Mst, FALSE);
    WinMoves(A, &A->ScanWinIova, 0);
    W(A, A->Win0Mst, A->Fb.PhysicAddress.LowPart);
    CfgDone(A, A->Win0Cfg);
    Leads(A, 0, A->Fb.PhysicAddress.LowPart);
    A->ScanShowing = FALSE;
    A->ScanToFbs++;
    if (A->Hdmi.Switch)
        MwHpdBlackEvent(A, 0x20 | A->Hdmi.ToFbFrom);    /* window off a primary, onto A->Fb */
}

/* Would a flip to this allocation be scanned out? Not if the driver has to
 * turn it (MwFlipDegrees): the window cannot rotate, and the copy does. */
ULONG MwScanWhy(MW_ADAPTER *A, MW_ALLOCATION *P)
{
    /* HdmiDuplicate: every flip of the panel's source is copied, so that
     * the second display gets its copy too (hpd.c MwHpdCloneCopy). */
    if (A->Hdmi.Clone)
        return MW_SCAN_WHY_OFF;
    if (!A->ScanOn || !A->ScanPaging || A->Win0Mst == 0)     /* 0: Displays4, source 0 on no output */
        return MW_SCAN_WHY_OFF;
    if (P == NULL || P->ScanIova == 0 || !P->Mapped)
        return MW_SCAN_WHY_NOT_MAPPED;
    if (MwFlipDegrees(A, P) != 0)
        return MW_SCAN_WHY_ROTATED;
    if (IsTen(P) && !TenWindow(A, A->Win0Mst))
        return MW_SCAN_WHY_FORMAT;
    if (A->Hdmi.Switch && (P->Width != A->Fb.Width || P->Height != A->Fb.Height || P->Pitch != A->Fb.Pitch))
        return MW_SCAN_WHY_SIZE;
    /* Smaller source modes: only a primary of the size the window reads
     * now. Without them only primaries of the firmware's size are entered
     * (MwScanMap), which is the same condition. */
    if (!A->Hdmi.Switch && A->ScaledModes && (P->Width != MwScrW(A) || P->Height != MwScrH(A)))
        return MW_SCAN_WHY_SIZE;
    if ((P->Flags & MW_ALLOC_AFBC) && !MwAfbcUsable(A, P))
        return MW_SCAN_WHY_AFBC;
    return 0;
}

BOOLEAN MwScanUsable(MW_ADAPTER *A, MW_ALLOCATION *P)
{
    return MwScanWhy(A, P) == 0;
}

/* From the vsync DPC, every few vsyncs: an IOMMU fault while a primary is
 * shown means the window reads pages that are not entered, and the
 * display stalls on every one of them. The window goes back to the
 * framebuffer, which is always entered, the faults are acknowledged as
 * MwScanSet does, and flips are copied until scan-out is turned on again.
 * Only the IOMMU's registers are read. Any IRQL. */
/* Our own entry for an IO address, 0 if its table does not exist: what
 * a fault is checked against (RK3566 trace). Any IRQL; never allocates. */
static ULONG PteOf(MW_ADAPTER *A, ULONG Iova)
{
    PULONG dt = Table(A, 0);
    ULONG d = Iova >> 22;

    if ((dt[d] & 1) == 0)
        return 0;
    return ((PULONG)((PUCHAR)A->ScanTables +
                     (SIZE_T)(((ULONG64)(dt[d] & 0xFFFFF000u) - (ULONG64)A->ScanTablesPa.QuadPart))))[(Iova >> 12) & 0x3FF];
}

/* The windows were moved to the framebuffers and flips are copied from now
 * on: the current primaries too, at the next vsync, not only the next
 * flips. Any IRQL. */
static void CopyAgain(MW_ADAPTER *A)
{
    if (A->ScanAlloc != NULL)
        InterlockedExchange(&A->ShownSeq, A->FlipSeq - 1);
    for (ULONG x = 0; x < MW_SRC_EXTRA; x++)
        if (A->Hdmi.X[x].ScanAlloc != NULL)
            InterlockedExchange(&A->Hdmi.X[x].ShownSeq, A->Hdmi.X[x].FlipSeq - 1);
}

/* The current primaries into the framebuffers, by the copy thread: those
 * hold what was copied last, or nothing. Not from the next flip, which an
 * idle desktop does not make, nor from the next vsync, which it turns off.
 * Any IRQL <= DISPATCH_LEVEL. */
static void R68AskCopy(MW_ADAPTER *A)
{
    InterlockedExchange(&A->ShownSeq, A->FlipSeq - 1);
    if (MwDualOn(A))
        InterlockedExchange(&A->Hdmi.X[0].ShownSeq, A->Hdmi.X[0].FlipSeq - 1);
    if (A->CopyThread == NULL)
        return;
    if (MwDualOn(A) && A->Hdmi.X[0].Active)
        InterlockedExchange(&A->Hdmi.X[0].CopyBusy, 1);
    InterlockedExchange(&A->CopyBusy, 1);
    KeSetEvent(&A->CopyEvent, IO_NO_INCREMENT, FALSE);
}

/* The ports whose window is on a primary now. */
static ULONG R68ScanVps(const MW_ADAPTER *A)
{
    return (A->ScanShowing ? A->Win0Cfg & 7u : 0) |
           (MwDualOn(A) && A->Hdmi.X[0].Showing ? A->Hdmi.X[0].WinCfg & 7u : 0);
}

/* RK3566: a page fault of either instance stops the fetch of both ports,
 * and the other troubles of MwR68ScanBad and MwR68Dry are taken the same.
 * The windows back on the framebuffers, and both instances reset, which
 * ends the fault and the translation: the VOP2 reads the framebuffers at
 * their physical addresses from the next frame, and flips are copied until
 * the next start. For the frame in between it reads the slot's IO address
 * as a physical one, which is DRAM. The first fault is kept for the trace.
 * DISPATCH_LEVEL, under R68VsLock. */
static void R68FaultOff(MW_ADAPTER *A)
{
    MW_R68_IO io;
    ULONG bad, dry;

    if (!A->ScanReady || A->VopVa == NULL || A->Hdmi.R68MmuBusy)
        return;
    /* Translation off and a window still on a slot's IO address: a mode
     * set (Hold, Busy) kept MwScanToFb from moving it. Until it is moved. */
    if (!A->ScanPaging && (A->ScanShowing || (MwDualOn(A) && A->Hdmi.X[0].Showing))) {
        A->Hdmi.ToFbFrom = 7;
        MwScanToFb(A);
        MwScan2ToFb(A);
    }
    io = MwR68Io(A->VopVa);
    bad = MwR68MmuFaulted(&io) ? MW_R68_BAD_FAULT : 0;
    if (A->ScanPaging) {
        bad |= MwR68ScanBad(&io, Entry((ULONG64)A->ScanTablesPa.QuadPart, 1));
        dry = MwR68Dry(&io, R68ScanVps(A), &A->Hdmi.R68Dry);
        /* Rk356xIommu 2: a port running dry is only traced. */
        if (A->Hdmi.R68Guarded)
            bad |= dry;
        else if (dry != 0)
            InterlockedOr(&A->Hdmi.R68Bad, (LONG)dry);
    }
    /* An IOMMU that will not be reset is left alone after a few tries:
     * each one stalls this processor for up to 20 ms, at every vsync. */
    if (bad == 0 || A->Hdmi.R68ResetFails >= 5)
        return;
    InterlockedOr(&A->Hdmi.R68Bad, (LONG)bad);
    for (ULONG i = 0; i < 2; i++) {
        ULONG st = R(A, MwR68Mmu(i) + VMMU_STATUS), addr;
        if (!(st & VMMU_STATUS_FAULT))
            continue;
        addr = R(A, MwR68Mmu(i) + VMMU_PAGE_FAULT_ADDR);
        A->ScanFaultPte = PteOf(A, addr & ~0xFFFu);
        A->ScanFaultAddr = addr;
        if (A->ScanFaults++ == 0) {
            A->ScanFault0Addr = addr;
            A->ScanFault0Status = st | i << 31;
            A->ScanFault0Pte = A->ScanFaultPte;
        }
    }
    if (InterlockedExchange(&A->ScanOn, 0))
        A->ScanAutoOff++;
    A->Hdmi.ToFbFrom = 5;
    MwScanToFb(A);
    MwScan2ToFb(A);
    A->ScanPaging = !MwR68MmuReset(&io);
    if (A->ScanPaging)
        A->Hdmi.R68ResetFails++;
    A->ScanPagingOffs++;
    /* A few times (MwScanPoll): the first may meet a copy that began
     * before this, or a mode set. */
    InterlockedExchange(&A->Hdmi.R68Recopy, 5);
    R68AskCopy(A);
}

/* RK3566, from the hot-plug thread at every poll (200 ms): the check of
 * the vsync tick for when there is none, the copies a fallback still owes,
 * and the guard: cleared when proven, FAILED on disk when scan-out ended
 * itself, so that the next start copies from the beginning. Trace, when it
 * changes: R68_ScanBad (MW_R68_BAD_*), R68_Guard. PASSIVE_LEVEL. */
void MwScanPoll(MW_ADAPTER *A)
{
    MW_HDMI *H = &A->Hdmi;
    KIRQL irql;
    LONG bad;

    if (!H->R68 || !H->R68Iommu || !A->ScanReady || A->Stopping || !MwR68Powered(A))
        return;
    KeAcquireSpinLock(&H->R68VsLock, &irql);
    R68FaultOff(A);
    KeReleaseSpinLock(&H->R68VsLock, irql);
    if (H->R68Recopy > 0 && !A->ScanOn) {
        InterlockedDecrement(&H->R68Recopy);
        R68AskCopy(A);
    }
    bad = H->R68Bad;
    if (bad != 0 && H->R68Guard != MW_R68_GUARD_FAILED) {
        H->R68Guard = MW_R68_GUARD_FAILED;
        MwLog(A, L"R68_ScanBad", (ULONG)bad);
        if (H->R68Guarded)
            MwSetSetting(A, L"Rk356xIommuGuard", MW_R68_GUARD_FAILED);
        MwLog(A, L"R68_Guard", H->R68Guard);
    }
    if (H->R68Guard == MW_R68_GUARD_TRYING &&
        MwR68Proven(KeQueryInterruptTime() / 10000, A->ScanOn && A->ScanPaging && A->ScanFlips + H->X[0].ScanFlips != 0,
                    &H->R68GoodSince)) {
        H->R68Guard = MW_R68_GUARD_CLEAR;
        MwSetSetting(A, L"Rk356xIommuGuard", MW_R68_GUARD_CLEAR);
        MwLog(A, L"R68_Guard", H->R68Guard);
    }
}

/* RK3566: MwScanSet is about to switch translation (On), or has. A check
 * that is running ends first: half way through it would find an instance
 * off and take that for a failure. */
static void R68MmuHold(MW_ADAPTER *A, BOOLEAN On)
{
    KIRQL irql;

    if (!A->Hdmi.R68)
        return;
    KeAcquireSpinLock(&A->Hdmi.R68VsLock, &irql);
    InterlockedExchange(&A->Hdmi.R68MmuBusy, On);
    if (!On)
        R68FaultOff(A);
    KeReleaseSpinLock(&A->Hdmi.R68VsLock, irql);
}

/* RK3588: a page fault of either instance, from the vsync DPC, whether or
 * not scan-out is still on. (Written for the RK3566, board of 2026-12-12,
 * which now has R68FaultOff.)
 *
 * The fault is recorded with our own entry for its address. A page
 * outside the slots whose table exists is entered at its own address and
 * the fault completed, up to 64 times, so that the fetch goes on; the
 * windows go back to the framebuffers and flips are copied. Past that, or
 * when the page cannot be entered, translation goes off on each instance
 * alone: fault completed and cache zapped first, then paging off, and a
 * stall only if paging did not go off without one. */
static void R68FaultCheck(MW_ADAPTER *A)
{
    ULONG mmu[2] = { VOP_MMU0, VOP_MMU1 }, st, addr, page;
    BOOLEAN fault = FALSE, fixable = TRUE;

    if (!A->ScanReady || A->VopVa == NULL)
        return;
    for (ULONG i = 0; i < 2; i++) {
        st = R(A, mmu[i] + VMMU_STATUS);
        if (!(st & VMMU_STATUS_PAGING) || !(st & VMMU_STATUS_FAULT))
            continue;
        fault = TRUE;
        addr = R(A, mmu[i] + VMMU_PAGE_FAULT_ADDR);
        page = addr & ~0xFFFu;
        if (A->ScanFaults == 0) {
            A->ScanFault0Addr = addr;
            A->ScanFault0Status = st | i << 31;
            A->ScanFault0Pte = PteOf(A, page);
        }
        A->ScanFaults++;
        A->ScanFaultAddr = addr;
        A->ScanFaultPte = PteOf(A, page);
        if (A->ScanFixes < 64 && (page < SCAN_IOVA_BASE || page >= SCAN_IOVA_BASE + A->ScanSlotCount * SCAN_SLOT_BYTES) &&
            (Table(A, 0)[page >> 22] & 1) != 0) {
            PULONG dt = Table(A, 0);
            PULONG pt = (PULONG)((PUCHAR)A->ScanTables +
                                 (SIZE_T)(((ULONG64)(dt[page >> 22] & 0xFFFFF000u) - (ULONG64)A->ScanTablesPa.QuadPart)));
            pt[(page >> 12) & 0x3FF] = Entry(page, 0x2 | 0x1);
            A->ScanFixes++;
        } else {
            fixable = FALSE;
        }
        KeMemoryBarrier();
        W(A, mmu[i] + VMMU_COMMAND, VMMU_CMD_ZAP_CACHE);
        W(A, mmu[i] + VMMU_COMMAND, VMMU_CMD_PAGE_FAULT_DONE);
    }
    if (!fault)
        return;
    MwAfbcDeny(A, MW_AFBC_DENY_FAULT);
    if (A->ScanOn) {
        InterlockedExchange(&A->ScanOn, 0);
        A->Hdmi.ToFbFrom = 5;
        MwScanToFb(A);
        MwScan2ToFb(A);
        CopyAgain(A);
        A->ScanAutoOff++;
    }
    if (fixable)
        return;
    for (ULONG i = 0; i < 2; i++) {
        for (int k = 0; k < 50 && (R(A, mmu[i] + VMMU_STATUS) & VMMU_STATUS_PAGING); k++) {
            if (R(A, mmu[i] + VMMU_STATUS) & VMMU_STATUS_FAULT) {
                W(A, mmu[i] + VMMU_COMMAND, VMMU_CMD_ZAP_CACHE);
                W(A, mmu[i] + VMMU_COMMAND, VMMU_CMD_PAGE_FAULT_DONE);
            }
            W(A, mmu[i] + VMMU_COMMAND, VMMU_CMD_DISABLE_PAGING);
            KeStallExecutionProcessor(100);
            if (k == 25)
                W(A, mmu[i] + VMMU_COMMAND, VMMU_CMD_ENABLE_STALL);
        }
        W(A, mmu[i] + VMMU_COMMAND, VMMU_CMD_DISABLE_STALL);
    }
    A->ScanPaging = (R(A, VOP_MMU0 + VMMU_STATUS) & VMMU_STATUS_PAGING) ||
                    (R(A, VOP_MMU1 + VMMU_STATUS) & VMMU_STATUS_PAGING);
    A->ScanPagingOffs++;
}

void MwScanCheck(MW_ADAPTER *A)
{
    BOOLEAN fault = FALSE;
    ULONG addr = 0;

    if (A->Hdmi.R68) {
        R68FaultOff(A);
        return;
    }
    if (A->ScanR88) {
        R68FaultCheck(A);
        return;
    }
    if (!A->ScanReady || !A->ScanPaging || !A->ScanOn)
        return;
    for (ULONG m = VOP_MMU0; m <= VOP_MMU1; m += VOP_MMU1 - VOP_MMU0)
        if (R(A, m + VMMU_STATUS) & VMMU_STATUS_FAULT) {
            fault = TRUE;
            addr = R(A, m + VMMU_PAGE_FAULT_ADDR);
        }
    if (!fault)
        return;
    InterlockedExchange(&A->ScanOn, 0);
    A->Hdmi.ToFbFrom = 5;
    MwScanToFb(A);
    MwScan2ToFb(A);
    CopyAgain(A);
    /* The rest of the frame being read can fault again before the window
     * moves: acknowledge for a little while, about a millisecond. */
    for (int i = 0; i < 64; i++) {
        for (ULONG m = VOP_MMU0; m <= VOP_MMU1; m += VOP_MMU1 - VOP_MMU0)
            if (R(A, m + VMMU_STATUS) & VMMU_STATUS_FAULT) {
                W(A, m + VMMU_COMMAND, VMMU_CMD_ZAP_CACHE);
                W(A, m + VMMU_COMMAND, VMMU_CMD_PAGE_FAULT_DONE);
            }
        KeStallExecutionProcessor(20);
    }
    A->ScanFaults++;
    A->ScanFaultAddr = addr;
    A->ScanAutoOff++;
}

/* An IOMMU instance's status (0 or 1), and its last page fault address;
 * read as MwScanCheck reads them. 0xFFFFFFFF without scan-out set up. For
 * the HDMI hot-plug trace (hpd.c). Any IRQL. */
ULONG MwScanMmuStatus(MW_ADAPTER *A, ULONG Which, ULONG *FaultAddr)
{
    ULONG m = Which ? VOP_MMU1 : VOP_MMU0;

    *FaultAddr = 0;
    if (!A->ScanReady || A->VopVa == NULL)
        return 0xFFFFFFFFu;
    *FaultAddr = R(A, m + VMMU_PAGE_FAULT_ADDR);
    return R(A, m + VMMU_STATUS);
}

/* For a trace (hdmi.c MwR88Readback): our IOMMU entry for Iova (0: none),
 * and both instances' directory addresses. 0 without scan-out. Any IRQL. */
ULONG MwScanDiag(MW_ADAPTER *A, ULONG Iova, ULONG *Dte0, ULONG *Dte1)
{
    *Dte0 = *Dte1 = 0;
    if (!A->ScanReady || A->VopVa == NULL || A->ScanTables == NULL)
        return 0;
    *Dte0 = R(A, VOP_MMU0 + VMMU_DTE_ADDR);
    *Dte1 = R(A, VOP_MMU1 + VMMU_DTE_ADDR);
    return PteOf(A, Iova & ~0xFFFu);
}

/* The adapter leaving D0 (shutdown, restart, sleep): the window on the
 * framebuffer and translation off, so that whatever runs next finds the
 * VOP2 reading physical addresses again; back on when it returns to D0 if
 * it was on. PASSIVE_LEVEL. */
void MwScanPower(MW_ADAPTER *A, BOOLEAN On)
{
    MW_ESCAPE_SCANOUT_DATA d = {0};

    if (!A->ScanReady)
        return;
    if (!On) {
        /* A smaller source mode: the firmware's window while in D3, the
         * scaled one back at D0. */
        A->SclResume = A->Scaled;
        MwScanNativeWindow(A);
        if (A->ScanOn || A->ScanPaging) {
            A->ScanResume = A->ScanOn != 0;
            d.Mode = 2;
            MwScanSet(A, &d);
        }
    } else {
        if (A->SclResume) {
            A->SclResume = FALSE;
            (void)MwScanScale(A, A->ScrW, A->ScrH, A->ScrHow);
        }
        if (A->ScanResume) {
            A->ScanResume = FALSE;
            d.Mode = 1;
            MwScanSet(A, &d);
        }
    }
}

/* A flip: point the window at the primary. Called at the level
 * SetVidPnSourceAddress is. */
BOOLEAN MwScanFlip(MW_ADAPTER *A, MW_ALLOCATION *P)
{
    ULONG iova;

    if (!MwScanUsable(A, P) || MwFlipHeld(A, A->Win0Cfg) || A->Hdmi.Hold)
        return FALSE;
    iova = P->ScanIova;
    if (iova == 0)
        return FALSE;
    /* Compressed: another window, on at the same config done (afbc.c). */
    if (P->Flags & MW_ALLOC_AFBC) {
        if (!MwAfbcFlip(A, P))
            return FALSE;
        WinMoves(A, &A->ScanWinIova, iova);
        CfgDone(A, A->Win0Cfg);
        A->ScanShowing = TRUE;
        A->ScanFlips++;
        return TRUE;
    }
    MwAfbcOff(A);
    /* A primary of a smaller source mode has a stride of its own. One of
     * the firmware's size has the framebuffer's, and nothing is written. */
    if (!A->Hdmi.Switch) {
        ULONG vir = (P->Pitch ? P->Pitch : P->Width * 4) / 4;
        if (vir != A->WinVir) {
            A->WinVir = vir;
            W(A, A->Win0Vir, vir);
        }
        if (A->Scaled)
            A->SclFlips++;
    }
    WinFormat(A, A->Win0Mst, IsTen(P));
    if (IsTen(P))
        A->TenFlips++;
    WinMoves(A, &A->ScanWinIova, iova);
    W(A, A->Win0Mst, iova);
    CfgDone(A, A->Win0Cfg);
    Leads(A, 0, iova);
    A->ScanShowing = TRUE;
    A->ScanFlips++;
    return TRUE;
}

/* ---- HdmiExtend: source 1 (hpd.c has its state, dual_calc.h the windows) ----
 *
 * The same two writes as a flip of source 0, to the window source 1 is
 * shown through: Esmart0 on VP0 when it is HDMI's, Esmart1 on VP2 when it
 * is the panel's (RK3588 UsbcDp: source 2 through Esmart1 on VP1). A
 * primary is scanned out only at the size and stride of the source's
 * framebuffer, which is its committed mode. */
ULONG MwScanXWhy(MW_ADAPTER *A, const MW_SRC2 *S, MW_ALLOCATION *P)
{
    if (!A->ScanOn || !A->ScanPaging || S->WinMst == 0)
        return MW_SCAN_WHY_OFF;
    if (P == NULL || P->ScanIova == 0 || !P->Mapped)
        return MW_SCAN_WHY_NOT_MAPPED;
    if (P->Width != S->FbW || P->Height != S->FbH || P->Pitch != S->FbPitch)
        return MW_SCAN_WHY_SIZE;
    if (IsTen(P) && !TenWindow(A, S->WinMst))
        return MW_SCAN_WHY_FORMAT;
    if (P->Flags & MW_ALLOC_AFBC)
        return MW_SCAN_WHY_AFBC;        /* source 0's window only */
    return 0;
}

ULONG MwScan2Why(MW_ADAPTER *A, MW_ALLOCATION *P)
{
    return MwScanXWhy(A, &A->Hdmi.X[0], P);
}

/* At the level SetVidPnSourceAddress is. */
BOOLEAN MwScanXFlip(MW_ADAPTER *A, MW_SRC2 *S, MW_ALLOCATION *P)
{
    ULONG iova;

    if (MwScanXWhy(A, S, P) != 0 || MwFlipHeld(A, S->WinCfg) || A->Hdmi.Hold)
        return FALSE;
    iova = P->ScanIova;
    if (iova == 0)
        return FALSE;
    WinFormat(A, S->WinMst, IsTen(P));
    if (IsTen(P))
        A->TenFlips++;
    WinMoves(A, &S->WinIova, iova);
    W(A, S->WinMst, iova);
    CfgDone(A, S->WinCfg);
    Leads(A, (ULONG)(S - A->Hdmi.X) + 1, iova);
    S->Showing = TRUE;
    S->ScanFlips++;
    return TRUE;
}

BOOLEAN MwScan2Flip(MW_ADAPTER *A, MW_ALLOCATION *P)
{
    return MwScanXFlip(A, &A->Hdmi.X[0], P);
}

/* An extra source's window back on its framebuffer. Any IRQL. */
void MwScanXToFb(MW_ADAPTER *A, MW_SRC2 *S)
{
    if (!MwDualOn(A) || !A->ScanReady || !S->Showing || S->WinMst == 0 || MwFlipHeld(A, S->WinCfg) ||
        A->Hdmi.Hold)
        return;
    WinFormat(A, S->WinMst, FALSE);
    WinMoves(A, &S->WinIova, 0);
    W(A, S->WinMst, S->FbPa.LowPart);
    CfgDone(A, S->WinCfg);
    Leads(A, (ULONG)(S - A->Hdmi.X) + 1, S->FbPa.LowPart);
    S->Showing = FALSE;
    S->ToFbs++;
}

/* Every extra source's window back on its framebuffer. Any IRQL. */
void MwScan2ToFb(MW_ADAPTER *A)
{
    for (ULONG s = 1; s < A->Hdmi.Sources; s++)
        MwScanXToFb(A, &A->Hdmi.X[s - 1]);
}

/* A window onto a framebuffer whatever it showed, for a commit that has
 * just given a source its target (hpd.c). PASSIVE_LEVEL, flips held off. */
void MwScanWinToFb(MW_ADAPTER *A, ULONG Mst, ULONG Cfg, ULONG Pa)
{
    if (A->VopVa == NULL || Mst == 0)
        return;
    WinFormat(A, Mst, FALSE);
    W(A, Mst, Pa);
    CfgDone(A, Cfg);
}

/* A primary of one of the smaller source modes, with a stride Esmart0 can
 * take (whole 32-bit words, VIR is 16 bits of them). */
static BOOLEAN ScaledPrimary(MW_ADAPTER *A, MW_ALLOCATION *P)
{
    ULONG pitch = P->Pitch ? P->Pitch : P->Width * 4;

    if (!A->ScaledModes || P->Width == 0 || P->Height == 0 || (pitch & 3) || pitch < P->Width * 4 ||
        pitch / 4 > 0xFFFF)
        return FALSE;
    for (ULONG i = 1; i < A->ModeCount; i++)
        if (A->Modes[i].W == P->Width && A->Modes[i].H == P->Height)
            return TRUE;
    return FALSE;
}

/* Esmart0's size, position and scaler, and the window onto the
 * framebuffer, in one commit. */
static void WriteWindow(MW_ADAPTER *A, const MW_SCL_WIN *Win)
{
    A->WinVir = A->Fb.Pitch / 4;
    W(A, MW_ESMART0_VIR, A->WinVir);
    W(A, VOP_ESMART0_YRGB_MST, A->Fb.PhysicAddress.LowPart);
    W(A, MW_ESMART0_ACT_INFO, Win->ActInfo);
    W(A, MW_ESMART0_DSP_INFO, Win->DspInfo);
    W(A, MW_ESMART0_DSP_ST, Win->DspSt);
    W(A, MW_ESMART0_SCL_FACTOR, Win->SclFactor);
    W(A, MW_ESMART0_SCL_CTRL, Win->SclCtrl);
    CfgDone(A, 0x00018001);
    A->ScanShowing = FALSE;
}

/* Can the window scale a smaller source mode up now: scan-out set up, and
 * the window the RK3576's Esmart0, whose values scale.h has. The RK3566 and
 * the RK3588 show the screen's own size only. */
BOOLEAN MwScanCanScale(MW_ADAPTER *A)
{
    return A->ScanReady && A->VopVa != NULL && !A->Hdmi.Switch && !A->ScanR88 && !A->Hdmi.R68;
}

/* The window for the source mode just committed (display.c): Width x Height shown
 * with scaling How (MW_SCL_*) on the firmware's timing. The framebuffer is
 * cleared first: until the next flip or copy the window shows its top
 * left corner. The firmware's size when the window was never changed
 * writes nothing at all. FALSE if the window cannot show it (no scan-out
 * set up, HdmiHpd 3, a size scale.h refuses). PASSIVE_LEVEL, from
 * CommitVidPn, UpdateActiveVidPnPresentPath and D0. */
BOOLEAN MwScanScale(MW_ADAPTER *A, UINT Width, UINT Height, UINT How)
{
    BOOLEAN native = Width == A->Fb.Width && Height == A->Fb.Height;
    MW_SCL_WIN win;

    if (native)
        How = MW_SCL_IDENTITY;
    if (!MwScanCanScale(A))
        return native;
    if (native && !A->Scaled)
        return TRUE;
    if (!native && A->Scaled && Width == A->ScrW && Height == A->ScrH && How == A->ScrHow)
        return TRUE;
    if (!MwSclWindow(Width, Height, A->Fb.Width, A->Fb.Height, How, &win)) {
        MwLog(A, L"Fail_ScanScale", Width << 16 | (Height & 0xFFFF));
        return FALSE;
    }
    /* Under CopyLock: the copy thread is not writing the framebuffer, or
     * reading a primary of the old size, while the window changes. */
    ExAcquireFastMutex(&A->CopyLock);
    if (A->FbVa != NULL)
        RtlZeroMemory(A->FbVa, A->FbSize);
    A->ScrW = Width;
    A->ScrH = Height;
    A->ScrHow = How;
    KeMemoryBarrier();
    A->Scaled = !native;
    WriteWindow(A, &win);
    A->SclApplied++;
    ExReleaseFastMutex(&A->CopyLock);
    MwLog(A, L"Scl_Src", Width << 16 | (Height & 0xFFFF));
    MwLog(A, L"Scl_How", How);
    MwLog(A, L"Scl_Dst", win.W << 16 | (win.H & 0xFFFF));
    MwLog(A, L"Scl_DstSt", win.DspSt);
    MwLog(A, L"Scl_Factor", win.SclFactor);
    MwLog(A, L"Scl_Ctrl", win.SclCtrl);
    MwLog(A, L"Scl_Applied", A->SclApplied);
    return TRUE;
}

/* The firmware's window again, onto the framebuffer: for whatever shows
 * the framebuffer next at its own size (Basic Display after a hand-back,
 * the firmware after a restart). ScrW, ScrH and ScrHow are kept for D0.
 * Nothing if the window was never changed. PASSIVE_LEVEL. */
void MwScanNativeWindow(MW_ADAPTER *A)
{
    MW_SCL_WIN win;

    if (!A->ScanReady || A->VopVa == NULL || A->Hdmi.Switch || !A->Scaled || A->ScanR88)
        return;
    if (!MwSclWindow(A->Fb.Width, A->Fb.Height, A->Fb.Width, A->Fb.Height, MW_SCL_IDENTITY, &win))
        return;
    A->Scaled = FALSE;
    WriteWindow(A, &win);
    MwLog(A, L"Scl_Native", A->SclApplied);
}

/* The slot a primary goes in: its own, else the free one no window has been
 * on for the longest. The display reads a slot to the end of the frame in
 * which its window left it, so with only such slots free this waits for
 * that frame. -1: none. Under MmuLock (APC_LEVEL). */
static int SlotFor(MW_ADAPTER *A, MW_ALLOCATION *P)
{
    ULONG64 now = KeQueryInterruptTime(), best = 0;
    int s = -1;

    for (int i = 0; i < (int)A->ScanSlotCount; i++) {
        ULONG iova = SCAN_IOVA_BASE + (ULONG)i * SCAN_SLOT_BYTES;
        ULONG64 left = A->ScanSlotLeft[i];

        if (A->ScanSlot[i] == P)
            return i;
        if (A->ScanSlot[i] != NULL)
            continue;
        /* Still there: a mode set held the window (Hdmi.Busy). */
        if (AnyShows(A, iova))
            left = now;
        if (s < 0 || left < best) {
            s = i;
            best = left;
        }
    }
    if (s >= 0 && best != 0 && now < best + SCAN_SLOT_HOLD) {
        LARGE_INTEGER t;

        t.QuadPart = -(LONGLONG)(best + SCAN_SLOT_HOLD - now);
        KeDelayExecutionThread(KernelMode, FALSE, &t);
        A->ScanSlotWaits++;
    }
    return s;
}

/* VidMm has given a primary its pages. Under MmuLock. */
void MwScanMap(MW_ADAPTER *A, MW_ALLOCATION *P, PPFN_NUMBER Pfn, ULONG Pages)
{
    int s;
    ULONG iova;

    if (!A->ScanReady || !(P->Flags & MW_ALLOC_PRIMARY) || Pages > SCAN_SLOT_PAGES)
        return;
    /* The window reads all of the picture: a primary with fewer pages than
     * its own size says would show whatever the slot held before. */
    if (!MwPixelsFit(P->Width, P->Height, P->Pitch, (ULONG64)Pages << PAGE_SHIFT)) {
        A->ScanMismatch++;
        return;
    }
    /* Only what the window is already set up for. At HdmiHpd 3 the mode can
     * change under a primary: dxgkrnl creates and maps the primary of the
     * new mode before CommitVidPn, while A->Fb is still the old one (board,
     * 2026-11-22: the 2560x1440 primary refused, every flip copied). So any
     * primary of a row length some mode has (its width's, or MwFbPitch)
     * that fits a slot is entered, and MwScanWhy decides per flip whether
     * its size is the one on the screen. */
    if (A->Hdmi.Switch ? ((P->Pitch != P->Width * 4 && P->Pitch != MwFbPitch(P->Width)) || P->Width == 0 || P->Height == 0)
                       : !(P->Width == A->Fb.Width && P->Height == A->Fb.Height && P->Pitch == A->Fb.Pitch) &&
                         !ScaledPrimary(A, P)) {
        A->ScanMismatch++;
        A->ScanLastW = P->Width;
        A->ScanLastH = P->Height;
        A->ScanLastPitch = P->Pitch;
        return;
    }
    s = SlotFor(A, P);
    if (s < 0) {
        A->ScanNoSlot++;
        return;
    }
    iova = SCAN_IOVA_BASE + (ULONG)s * SCAN_SLOT_BYTES;
    for (ULONG i = 0; i < Pages; i++)
        if (!Enter(A, iova + i * PAGE_SIZE, (ULONG64)Pfn[i] << PAGE_SHIFT)) {
            A->ScanNoSlot++;
            return;
        }
    A->ScanSlot[s] = P;
    Zap(A);
    P->ScanIova = iova;
    A->ScanMaps++;
}

/* A flip came while a window was taken off a primary: its write may have
 * been before ours. Again, then. Under CopyLock or MmuLock, either of which
 * keeps ScanAlloc from being freed (MwCopyForget, FreeAllocation). */
static void FlippedMeanwhile(MW_ADAPTER *A, LONG Seq)
{
    if (A->FlipSeq != Seq && A->SourceVisible)
        (void)MwScanFlip(A, A->ScanAlloc);
}

static void XFlippedMeanwhile(MW_ADAPTER *A, MW_SRC2 *S, LONG Seq)
{
    if (S->FlipSeq != Seq && S->Visible)
        (void)MwScanXFlip(A, S, S->ScanAlloc);
}

/* An extra source's part of MwScanLeave. CopyLock held. */
static void LeaveX(MW_ADAPTER *A, MW_SRC2 *S, MW_ALLOCATION *P, ULONG Iova)
{
    LONG seq = S->FlipSeq;
    MW_ALLOCATION *cur = S->ScanAlloc;

    if (!S->Showing && cur == P && S->Visible && S->ShownSeq != seq) {
        MwDualSave(A, S, P);            /* its copy was still to come */
        A->ScanSaved++;
        return;
    }
    if (!WinShows(S->Showing, S->WinIova, Iova))
        return;
    A->ScanSaved++;
    if (cur != P && S->Visible && MwScanXFlip(A, S, cur))
        return;
    MwDualSave(A, S, P);
    MwScanXToFb(A, S);
    XFlippedMeanwhile(A, S, seq);
}

/* P is about to lose its pages, and the CPU can still read them. Nothing
 * for a primary no window shows: dwm.exe lets go of its spare ones when the
 * desktop is idle, and the one on the screen stays there. For the one that
 * is shown: the newest flip's primary if that is another and can be shown,
 * else the framebuffer, once it has the picture. The framebuffer holds none
 * otherwise, and with nothing drawn no flip comes to put that right (black
 * until the mouse moved, TaishanPi 4M, 2026-12-23). A compressed primary
 * (AfbcScanOut) cannot be copied.
 *
 * With flips copied, the current primary's copy is made at a vsync, and
 * one asked for again after the framebuffer was cleared may still be to
 * come when the pages go: it is made now.
 *
 * PASSIVE_LEVEL, no lock held: CopyLock is never taken inside MmuLock. */
static BOOLEAN CopyOwed(MW_ADAPTER *A, const MW_ALLOCATION *P)
{
    return !A->ScanShowing && A->ScanAlloc == P && A->SourceVisible && A->ShownSeq != A->FlipSeq;
}

void MwScanLeave(MW_ADAPTER *A, MW_ALLOCATION *P)
{
    ULONG iova = P->ScanIova;

    if (P->Mdl == NULL)
        return;                         /* no pages: left already */
    if (!CopyOwed(A, P) && !AnyShows(A, iova)) {
        BOOLEAN cur = FALSE;
        for (ULONG x = 0; x < MW_SRC_EXTRA; x++)
            cur = cur || A->Hdmi.X[x].ScanAlloc == P;
        if (!cur)
            return;
    }
    ExAcquireFastMutex(&A->CopyLock);
    if (CopyOwed(A, P)) {
        MwShowSave(A, P);
        A->ScanSaved++;
    }
    if (WinShows(A->ScanShowing, A->ScanWinIova, iova)) {
        LONG seq = A->FlipSeq;
        MW_ALLOCATION *cur = A->ScanAlloc;

        A->ScanSaved++;
        if (cur == P || !A->SourceVisible || !MwScanFlip(A, cur)) {
            MwShowSave(A, P);
            A->Hdmi.ToFbFrom = 4;
            MwScanToFb(A);
            FlippedMeanwhile(A, seq);
        }
    }
    for (ULONG x = 0; x < MW_SRC_EXTRA; x++)
        LeaveX(A, &A->Hdmi.X[x], P, iova);
    ExReleaseFastMutex(&A->CopyLock);
}

/* The primary is losing its pages or going away. Under MmuLock. MwScanLeave
 * has taken the windows off it; one that is on it all the same goes to its
 * framebuffer, and only that one. */
void MwScanUnmap(MW_ADAPTER *A, MW_ALLOCATION *P)
{
    ULONG iova = P->ScanIova;
    LONG seq = A->FlipSeq, seqX[MW_SRC_EXTRA];
    BOOLEAN on = A->ScanWinIova == iova;

    for (ULONG x = 0; x < MW_SRC_EXTRA; x++) {
        seqX[x] = A->Hdmi.X[x].FlipSeq;
        on = on || A->Hdmi.X[x].WinIova == iova;
    }

    if (!A->ScanReady || iova == 0)
        return;
    P->ScanIova = 0;                    /* no flip to it from here on */
    KeMemoryBarrier();
    /* A mode set takes a window off without saying so (hpd.c UseFb, BindX,
     * DualBind): the slot counts as left now. */
    if (on)
        SlotLeft(A, iova);
    if (WinShows(A->ScanShowing, A->ScanWinIova, iova)) {
        A->Hdmi.ToFbFrom = 4;
        MwScanToFb(A);
        FlippedMeanwhile(A, seq);
    }
    for (ULONG x = 0; x < MW_SRC_EXTRA; x++)
        if (WinShows(A->Hdmi.X[x].Showing, A->Hdmi.X[x].WinIova, iova)) {
            MwScanXToFb(A, &A->Hdmi.X[x]);
            XFlippedMeanwhile(A, &A->Hdmi.X[x], seqX[x]);
        }
    /* The entries stay. The window moves at the next frame start, and
     * until then the VOP2 is still reading this primary: with the entries
     * cleared it faulted (IOMMU status 0x40b, seen when dwm.exe was ended
     * a dozen times in a row). It reads at most one frame from pages that
     * are no longer ours, and the slot is not given to another primary
     * before that frame is over (SlotFor). */
    for (int s = 0; s < (int)A->ScanSlotCount; s++)
        if (A->ScanSlot[s] == P)
            A->ScanSlot[s] = NULL;
}

/* MW_ESCAPE_SCANOUT. PASSIVE_LEVEL.
 *   1: translation on if it is not, and flips scan out from now on
 *   0: flips are copied again; the window goes back to the framebuffer
 *   2: as 0, and translation off as well
 *   5: as 1, and at every start from now on; 4: as 0, and not at start
 *   anything else: only report */
NTSTATUS MwScanSet(MW_ADAPTER *A, MW_ESCAPE_SCANOUT_DATA *D)
{
    if (!A->ScanReady) {
        D->Status = 0xFFFFFFFFu;
        return STATUS_SUCCESS;
    }
    if (D->Mode == 4 || D->Mode == 5) {
        MwSetSetting(A, L"ScanOut", D->Mode == 5);
        A->ScanSetting = D->Mode == 5;
        D->Mode = D->Mode == 5 ? 1 : 0;
    }
    ExAcquireFastMutex(&A->MmuLock);
    R68MmuHold(A, TRUE);
    if (D->Mode == 1) {
        if (!A->ScanPaging) {
            ULONG dte = Entry((ULONG64)A->ScanTablesPa.QuadPart, 1);
            if (A->Hdmi.R68) {
                MW_R68_IO io = MwR68Io(A->VopVa);
                A->Hdmi.R68Dry = A->Hdmi.R68ResetFails = 0;
                KeMemoryBarrier();
                A->ScanPaging = MwR68MmuOn(&io, dte, A->Hdmi.R68IrqOn != 0) != 0;
                if (!A->ScanPaging)
                    InterlockedOr(&A->Hdmi.R68Bad, MW_R68_BAD_OFF);
            } else {
                for (ULONG m = VOP_MMU0; m <= VOP_MMU1; m += VOP_MMU1 - VOP_MMU0) {
                    W(A, m + VMMU_DTE_ADDR, dte);
                    W(A, m + VMMU_COMMAND, VMMU_CMD_ZAP_CACHE);
                    W(A, m + VMMU_INT_MASK, 0);
                    /* "Workaround for iommu blocked" in Linux: bit 31. */
                    W(A, m + VMMU_AUTO_GATING, R(A, m + VMMU_AUTO_GATING) | 0x80000000u);
                }
                W(A, VOP_MMU0 + VMMU_COMMAND, VMMU_CMD_ENABLE_PAGING);
                W(A, VOP_MMU1 + VMMU_COMMAND, VMMU_CMD_ENABLE_PAGING);
                A->ScanPaging = WaitStatus(A, VMMU_STATUS_PAGING, VMMU_STATUS_PAGING);
            }
            /* RK3566: what each instance took, to compare with ScanDte. */
            if (A->Hdmi.R68 || A->ScanR88) {
                MwLog(A, L"ScanDte", dte);
                MwLog(A, L"ScanDte0", R(A, VOP_MMU0 + VMMU_DTE_ADDR));
                MwLog(A, L"ScanDte1", R(A, VOP_MMU1 + VMMU_DTE_ADDR));
                MwLog(A, L"ScanMmu0On", R(A, VOP_MMU0 + VMMU_STATUS));
                MwLog(A, L"ScanMmu1On", R(A, VOP_MMU1 + VMMU_STATUS));
            }
        }
        InterlockedExchange(&A->ScanOn, A->ScanPaging ? 1 : 0);
    } else if (D->Mode == 0 || D->Mode == 2) {
        InterlockedExchange(&A->ScanOn, 0);
        A->Hdmi.ToFbFrom = 6;
        MwScanToFb(A);
        MwScan2ToFb(A);
        if (D->Mode == 2 && A->ScanPaging) {
            LARGE_INTEGER frames;
            frames.QuadPart = -500000;          /* 50 ms: the window has moved */
            KeDelayExecutionThread(KernelMode, FALSE, &frames);
            if (A->Hdmi.R68) {
                MW_R68_IO io = MwR68Io(A->VopVa);
                A->ScanPaging = !MwR68MmuOff(&io);
            } else {
                W(A, VOP_MMU0 + VMMU_COMMAND, VMMU_CMD_ENABLE_STALL);
                W(A, VOP_MMU1 + VMMU_COMMAND, VMMU_CMD_ENABLE_STALL);
                WaitStatus(A, VMMU_STATUS_STALL, VMMU_STATUS_STALL);
                W(A, VOP_MMU0 + VMMU_COMMAND, VMMU_CMD_DISABLE_PAGING);
                W(A, VOP_MMU1 + VMMU_COMMAND, VMMU_CMD_DISABLE_PAGING);
                A->ScanPaging = !WaitStatus(A, VMMU_STATUS_PAGING, 0);
                W(A, VOP_MMU0 + VMMU_COMMAND, VMMU_CMD_DISABLE_STALL);
                W(A, VOP_MMU1 + VMMU_COMMAND, VMMU_CMD_DISABLE_STALL);
            }
        }
    }
    R68MmuHold(A, FALSE);
    D->Status = (A->ScanOn ? 1u : 0) | (A->ScanPaging ? 2u : 0) | (A->ScanShowing ? 4u : 0);
    D->Mmu0Status = R(A, VOP_MMU0 + VMMU_STATUS);
    D->Mmu1Status = R(A, VOP_MMU1 + VMMU_STATUS);
    /* A fault is reported once, with its address, and then cleared so
     * translation goes on. (RK3566: R68FaultOff has reset it above;
     * completing one there leaves the instance stuck.) */
    for (ULONG m = VOP_MMU0; !A->Hdmi.R68 && m <= VOP_MMU1; m += VOP_MMU1 - VOP_MMU0)
        if (R(A, m + VMMU_STATUS) & VMMU_STATUS_FAULT) {
            A->ScanFaults++;
            A->ScanFaultAddr = R(A, m + VMMU_PAGE_FAULT_ADDR);
            W(A, m + VMMU_COMMAND, VMMU_CMD_ZAP_CACHE);
            W(A, m + VMMU_COMMAND, VMMU_CMD_PAGE_FAULT_DONE);
        }
    D->Faults = A->ScanFaults;
    D->FaultAddr = A->ScanFaultAddr;
    D->Flips = A->ScanFlips;
    D->Maps = A->ScanMaps;
    D->ToFbs = A->ScanToFbs;
    D->Mismatch = A->ScanMismatch;
    D->NoSlot = A->ScanNoSlot;
    D->FbPa = A->Fb.PhysicAddress.LowPart;
    ExReleaseFastMutex(&A->MmuLock);
    return STATUS_SUCCESS;
}

/* The device is stopping or handing the display back: the window on the
 * framebuffer, translation off, and only then the tables freed. */
void MwScanStop(MW_ADAPTER *A)
{
    MW_ESCAPE_SCANOUT_DATA d = {0};
    BOOLEAN on = A->ScanOn != 0;

    if (!A->ScanReady)
        return;
    MwScanNativeWindow(A);
    d.Mode = 2;
    MwScanSet(A, &d);
    /* RK3566: a stop in good order (a driver update, a device restart)
     * inside the guard's two minutes is no failed start. A restart of
     * Windows does not come here. */
    if (A->Hdmi.R68 && A->Hdmi.R68Guarded && A->Hdmi.R68Guard == MW_R68_GUARD_TRYING && on && !A->ScanPaging &&
        A->Hdmi.R68Bad == 0) {
        A->Hdmi.R68Guard = MW_R68_GUARD_CLEAR;
        MwSetSetting(A, L"Rk356xIommuGuard", MW_R68_GUARD_CLEAR);
        MwLog(A, L"R68_Guard", A->Hdmi.R68Guard);
    }
    A->ScanReady = FALSE;
    if (A->VopVa != NULL && !A->ScanPaging) {
        MmUnmapIoSpace(A->VopVa, VOP_SIZE);
        A->VopVa = NULL;
        MmFreeContiguousMemorySpecifyCache(A->ScanTables, (SIZE_T)SCAN_TABLES * PAGE_SIZE, MmNonCached);
        A->ScanTables = NULL;
    }
    /* If translation would not go off the tables stay: the VOP2 still
     * reads the framebuffer through them. */
}
