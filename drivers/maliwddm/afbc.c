/* SPDX-License-Identifier: GPL-2.0-only */
/* Compressed scan-out of a primary on the RK3588 (docs/SCANOUT.md): the
 * VOP2 reads the Mali-G610's AFBC frame itself. Behind AfbcScanOut (Device
 * Parameters, docs/SETTINGS.md), off by default; with it off nothing here
 * touches the hardware and no primary is ever compressed. NOT RUN ON A
 * BOARD YET.
 *
 * Who decides. The UMD asks for each primary it is about to make
 * (MW_ESCAPE_AFBC); on a yes it makes it with the one layout all of this is
 * for (MW_AFBC_MODIFIER) and says so to CreateAllocation (MW_ALLOC_AFBC).
 *
 * The windows. Linear primaries and the framebuffer stay in the firmware's
 * Esmart window. A compressed one goes in the Cluster window that is
 * already on the same port below it (afbc_calc.h MwAfbcPlace), with the
 * Esmart off. Both change at one config done, so each frame is one or the
 * other, and going back only takes the Esmart on again: it covers the
 * Cluster whatever that shows.
 *
 * The CPU cannot read AFBC, and this driver's fallbacks are CPU copies:
 * flips without scan-out, blt presents (screen capture), Duplicate. None
 * reads a compressed primary. The first time one is asked to, or the VOP2's
 * IOMMU faults, compressed primaries are over until the next start
 * (MwAfbcDeny): the UMD's next question gets a no, and a flip of one that
 * is left is refused at DxgkDdiPresent, which makes dwm.exe build its swap
 * chain again (seen on the TaishanPi 3M, command.c MwPresent), now linear.
 *
 * Without a picture. AfbcScanOut 1 is for one start only: the value is
 * written back to 0, and flushed, before a register is touched, so after a
 * black screen a power cycle comes up linear. 2 keeps it on.
 *
 * Levels. A flip comes at up to the device's interrupt level, a return to
 * the framebuffer from a DPC or a thread. The switch between the windows is
 * some 30 writes that must not mix with another's, so it is done at
 * HIGH_LEVEL under a lock of its own (a few microseconds). */

#include "maliwddm.h"
#include "afbc76_calc.h"

static __inline void VW(MW_ADAPTER *A, ULONG Off, ULONG V)
{
    WRITE_REGISTER_ULONG((PULONG)(A->VopVa + Off), V);
}

static __inline ULONG VR(MW_ADAPTER *A, ULONG Off)
{
    return READ_REGISTER_ULONG((PULONG)(A->VopVa + Off));
}

static void Writes(MW_ADAPTER *A, const MW_REGW *W, unsigned N)
{
    for (unsigned i = 0; i < N; i++)
        VW(A, W[i].Off, W[i].Val);
}

_IRQL_raises_(HIGH_LEVEL) _IRQL_saves_ static KIRQL Lock(MW_AFBC *F)
{
    KIRQL old;

    KeRaiseIrql(HIGH_LEVEL, &old);
    while (InterlockedCompareExchange(&F->Lock, 1, 0) != 0)
        YieldProcessor();
    return old;
}

_IRQL_requires_(HIGH_LEVEL) static void Unlock(MW_AFBC *F, _IRQL_restores_ KIRQL Old)
{
    InterlockedExchange(&F->Lock, 0);
    KeLowerIrql(Old);
}

/* From MwScanStart, before anything is mapped: the setting, and a one-shot
 * one put back to 0. Trace: Afbc_Setting. PASSIVE_LEVEL. */
void MwAfbcSettings(MW_ADAPTER *A)
{
    MW_AFBC *F = &A->Afbc;

    RtlZeroMemory(F, sizeof(*F));
    if (!A->ScanR88)
        return;
    F->Setting = MwSetting(A, L"AfbcScanOut", 0);
    if (F->Setting == 1) {
        MwSetSetting(A, L"AfbcScanOut", 0);
        if (MwSetting(A, L"AfbcScanOut", 1) != 0) {
            /* Not written back: the next start would do it again. */
            MwLog(A, L"Afbc_NotOnce", 1);
            F->Setting = 0;
        }
    } else if (F->Setting != 2) {
        F->Setting = 0;
    }
    MwLog(A, L"Afbc_Setting", F->Setting);
}

/* The RK3576, reads only (afbc76_calc.h), behind Afbc76Probe: what the
 * firmware left, for a board to tell us. Nothing is written and no primary
 * is offered. Trace: Afbc76_LayerSel, Afbc76_PortSel (Cluster0's low half |
 * Cluster1's << 16), Afbc76_Why (MW_AFBC76_*), Afbc76_Place (as Afbc_Place
 * | the port << 16). PASSIVE_LEVEL. */
static void Probe76(MW_ADAPTER *A)
{
    ULONG sel, p0, p1, why;
    unsigned e = 4, vp = 0, c = 0, lc = 0, le = 0;

    if (A->VopVa == NULL || A->ScanR88 || A->Hdmi.R68 || !MwSocHas(A, MK_SOC_CAP_RK3576_DISPLAY))
        return;
    if (MwSetting(A, L"Afbc76Probe", 0) != 1 || !MwVxWinOf(A->Win0Mst, A->Win0Cfg, &e, &vp) || vp > 2)
        return;
    sel = VR(A, R76A_OVL_LAYER_SEL(vp));
    p0 = VR(A, R76A_CLUSTER(0) + R76A_CLUSTER_PORT_SEL);
    p1 = VR(A, R76A_CLUSTER(1) + R76A_CLUSTER_PORT_SEL);
    why = MwAfbc76Place(vp, sel, p0, p1, e, &c, &lc, &le);
    MwLog(A, L"Afbc76_LayerSel", sel);
    MwLog(A, L"Afbc76_PortSel", (p0 & 0xFFFF) | p1 << 16);
    MwLog(A, L"Afbc76_Why", why);
    if (why == MW_AFBC76_OK)
        MwLog(A, L"Afbc76_Place", c | lc << 4 | e << 8 | le << 12 | vp << 16);
}

/* After MwScanStart has mapped the VOP2 and knows the window: is there a
 * Cluster window for it. Reads only. Trace: Afbc_Why (MW_AFBC_*),
 * Afbc_Place (Cluster | its layer << 4 | the Esmart << 8 | its layer
 * << 12), Afbc_PdCtrl. PASSIVE_LEVEL. */
void MwAfbcStart(MW_ADAPTER *A)
{
    MW_AFBC *F = &A->Afbc;
    ULONG pd, why;
    unsigned e = 4, vp = 0;

    Probe76(A);
    if (F->Setting == 0 || !A->ScanR88 || A->VopVa == NULL)
        return;
    if (!MwVxWinOf(A->Win0Mst, A->Win0Cfg, &e, &vp))
        return;
    pd = VR(A, MW_R88_SYS_PD_CTRL);
    why = MwAfbcPlace(VR(A, R88H_OVL_PORT_SEL), VR(A, R88H_OVL_LAYER_SEL), pd, e, &F->Cluster, &F->LayerC, &F->LayerE);
    MwLog(A, L"Afbc_Why", why);
    MwLog(A, L"Afbc_PdCtrl", pd);
    if (why != MW_AFBC_OK)
        return;
    F->Esmart = e;
    F->Mst = A->Win0Mst;
    F->Cfg = A->Win0Cfg;
    MwLog(A, L"Afbc_Place", F->Cluster | F->LayerC << 4 | e << 8 | F->LayerE << 12);
    F->Ready = TRUE;
    InterlockedExchange(&F->Offer, 1);
}

/* No more compressed primaries in this start. Any IRQL: the reason is
 * traced by MwAfbcTrace. */
void MwAfbcDeny(MW_ADAPTER *A, ULONG Why)
{
    if (InterlockedExchange(&A->Afbc.Offer, 0) != 0)
        A->Afbc.Denied = Why;
}

void MwAfbcTrace(MW_ADAPTER *A)
{
    if (A->Afbc.Setting == 0)
        return;
    MwLog(A, L"T_AfbcDenied", A->Afbc.Denied);
    MwLog(A, L"T_AfbcFlips", A->Afbc.Flips);
    MwLog(A, L"T_AfbcEnters", A->Afbc.Enters);
    MwLog(A, L"T_AfbcLeaves", A->Afbc.Leaves);
    MwLog(A, L"T_AfbcRefused", (ULONG)A->Afbc.Refused);
}

/* Source 0 is shown through the window MwAfbcStart found (HdmiExtend and
 * UsbcDp can give it another). */
static BOOLEAN SameWindow(const MW_ADAPTER *A)
{
    return A->Win0Mst == A->Afbc.Mst && A->Win0Cfg == A->Afbc.Cfg;
}

/* MW_ESCAPE_AFBC: may a primary of this size be compressed. */
void MwAfbcEscape(MW_ADAPTER *A, MW_ESCAPE_AFBC_DATA *D)
{
    MW_AFBC_LAYOUT l;
    ULONG src = MwSrcIn(A, D->Source);

    D->Allowed = 0;
    if (A->Afbc.Ready && A->Afbc.Offer && A->ScanOn && A->ScanPaging && src == 0 && !A->Hdmi.Clone &&
        SameWindow(A) && MwAfbcSizeOk(D->Width, D->Height, D->Pitch, &l) && l.Bytes <= A->ScanSlotBytes)
        D->Allowed = 1;
}

/* A new allocation says it is compressed: does it have the size it needs,
 * so that the VOP2 never reads past it. */
BOOLEAN MwAfbcAllocOk(MW_ADAPTER *A, const MW_ALLOCATION_INFO *In)
{
    MW_AFBC_LAYOUT l;

    return A->Afbc.Ready && (In->Flags & MW_ALLOC_PRIMARY) && MwAfbcSizeOk(In->Width, In->Height, In->Pitch, &l) &&
           In->Size >= l.Bytes;
}

/* Could a flip to P be shown now. MwScanWhy has checked everything a
 * linear one needs. Any IRQL. */
BOOLEAN MwAfbcUsable(MW_ADAPTER *A, const MW_ALLOCATION *P)
{
    UNREFERENCED_PARAMETER(P);
    return A->Afbc.Ready && SameWindow(A) && !A->Hdmi.Clone;
}

/* The Esmart back on, the Cluster off, no config done. Lock held. */
static void OffLocked(MW_ADAPTER *A)
{
    MW_AFBC *F = &A->Afbc;
    MW_REGW w[MW_AFBC_OFF_WRITES];

    if (!F->On || A->VopVa == NULL)
        return;
    VW(A, MW_ESMART_BASE(F->Esmart) + MW_ESMART_REGION0_CTRL, F->EsmartCtrl);
    for (ULONG l = F->LayerC + 1; l <= F->LayerE; l++)
        for (ULONG i = 0; i < MW_MIX_WRITES; i++)
            VW(A, R88A_LAYER_MIX(l) + i * 4, F->Mix[l][i]);
    Writes(A, w, MwAfbcOffWrites(F->Cluster, &F->Now, w));
    F->On = FALSE;
    F->Leaves++;
}

/* Back to the Esmart window, whose address the caller writes, and then the
 * port's config done. Also from a mode set, before it writes the window.
 * Any IRQL. */
void MwAfbcOff(MW_ADAPTER *A)
{
    KIRQL old;

    if (!A->Afbc.Ready)
        return;
    old = Lock(&A->Afbc);
    OffLocked(A);
    Unlock(&A->Afbc, old);
}

/* A flip to a compressed primary at Addr; the caller writes the config
 * done. FALSE: not possible, nothing written. */
static BOOLEAN FlipLocked(MW_ADAPTER *A, ULONG W, ULONG H, ULONG Addr)
{
    MW_AFBC *F = &A->Afbc;
    MW_REGW w[MW_AFBC_WIN_WRITES], m[MW_MIX_WRITES];
    ULONG b = R88A_CLUSTER(F->Cluster), esm, ctrl;
    unsigned c, lc, le;

    if (F->On && F->W == W && F->H == H) {
        Writes(A, w, MwAfbcFlipWrites(F->Cluster, Addr, w));
        F->Flips++;
        return TRUE;
    }
    if (!F->On) {
        esm = MW_ESMART_BASE(F->Esmart) + MW_ESMART_REGION0_CTRL;
        ctrl = VR(A, esm);
        if (!(ctrl & 1))
            return FALSE;       /* the panel's window is off (MwR88PanelWindow) */
        if (MwAfbcPlace(VR(A, R88H_OVL_PORT_SEL), VR(A, R88H_OVL_LAYER_SEL), VR(A, MW_R88_SYS_PD_CTRL), F->Esmart,
                        &c, &lc, &le) != MW_AFBC_OK ||
            c != F->Cluster || lc != F->LayerC || le != F->LayerE) {
            MwAfbcDeny(A, MW_AFBC_DENY_OVERLAY);
            return FALSE;
        }
        F->EsmartCtrl = ctrl;
        F->Now.Ctrl1 = VR(A, b + R88A_CTRL1);
        F->Now.Ctrl2 = VR(A, b + R88A_CTRL2);
        F->Now.OutputCtrl = VR(A, b + R88A_AFBC_OUTPUT_CTRL);
        F->Now.ClusterCtrl = VR(A, b + R88A_CLUSTER_CTRL);
        for (ULONG l = F->LayerC + 1; l <= F->LayerE; l++)
            for (ULONG i = 0; i < MW_MIX_WRITES; i++)
                F->Mix[l][i] = VR(A, R88A_LAYER_MIX(l) + i * 4);
        /* vop2_enable: "avoid display image shift when a window enabled". */
        VW(A, R88A_AUTO_GATING, VR(A, R88A_AUTO_GATING) & ~(1u << 31));
        Writes(A, m, MwMixWrites(R88A_CLUSTER_MIX(F->Cluster), MwAfbcClusterAlpha(), m));
        /* The layers over it, all off: transparent by their own alpha. */
        for (ULONG l = F->LayerC + 1; l <= F->LayerE; l++)
            Writes(A, m, MwMixWrites(R88A_LAYER_MIX(l), MwCurAlpha(), m));
        VW(A, esm, ctrl & ~1u);
        F->Enters++;
    }
    Writes(A, w, MwAfbcWinWrites(F->Cluster, W, H, Addr, &F->Now, w));
    F->W = W;
    F->H = H;
    F->On = TRUE;
    F->Flips++;
    return TRUE;
}

BOOLEAN MwAfbcFlip(MW_ADAPTER *A, const MW_ALLOCATION *P)
{
    BOOLEAN ok;
    KIRQL old;

    if (!MwAfbcUsable(A, P) || A->VopVa == NULL)
        return FALSE;
    old = Lock(&A->Afbc);
    ok = FlipLocked(A, P->Width, P->Height, P->ScanIova);
    Unlock(&A->Afbc, old);
    return ok;
}

/* DxgkDdiPresent of a flip: TRUE for a compressed primary that cannot be
 * shown any more. Refusing it has dwm.exe make its swap chain again. Not
 * for ever: should dwm.exe not, the flips go through with the last frame
 * kept on the screen, rather than fail 60 times a second. */
BOOLEAN MwAfbcRefuseFlip(MW_ADAPTER *A, const MW_ALLOCATION *P)
{
    if (P == NULL || !(P->Flags & MW_ALLOC_AFBC) || (A->Afbc.Offer && A->ScanOn))
        return FALSE;
    return InterlockedIncrement(&A->Afbc.Refused) <= MW_AFBC_REFUSE_MAX;
}
