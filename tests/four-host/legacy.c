// SPDX-License-Identifier: GPL-2.0
/*
 * hdmi.c with one HDMI output (Displays4 0): every register read and
 * write, delay and trace value of its entry points, in order, against
 * golden.txt, which is the same program over hdmi.c as it was before the
 * two ports got their own state (ed9929c), but for the RK3588's start, whose
 * reads and trace are newer (MwR88FwTake); it writes nothing. `legacy-host -v` prints the
 * whole log, to compare two trees with diff.
 */
#include "world.h"

static MW_ADAPTER A;
static const MK_SOC Soc88 = { .Id = MK_SOC_RK3588 };
static UCHAR hf[256], plain[256];
static int verbose;

/* ---- the rest of the driver ---- */
static ULONG set_port = 0xFFFFFFFFu;
ULONG MwSetting(MW_ADAPTER *a, PCWSTR n, ULONG d)
{
    if (!wcscmp((const wchar_t *)n, (const wchar_t *)L"Rk3588HdmiPort"))
        return set_port;
    return d;
}
/* The caller holds HwLock; hdmi.c takes no lock of its own. */
NTSTATUS KeWaitForSingleObject(PVOID o, int r, int m, BOOLEAN a, PLARGE_INTEGER t) { NEED(!"a lock with one output"); return 0; }
LONG KeReleaseMutex(KMUTEX *m, BOOLEAN w) { NEED(!"a lock with one output"); return 0; }
void MwVxVpOff(MW_ADAPTER *a, ULONG Vp) { }
void MwVxVpOn(MW_ADAPTER *a, ULONG Vp, ULONG D) { put('V', Vp, D, NULL); }
void MwAfbcOff(MW_ADAPTER *a) { put('A', 0, 0, NULL); }
void MwScanWin8(MW_ADAPTER *a) { put('8', 0, 0, NULL); }
ULONG MwScanMmuStatus(MW_ADAPTER *a, ULONG i, ULONG *f) { *f = i; return 3; }
ULONG MwScanDiag(MW_ADAPTER *a, ULONG v, ULONG *d0, ULONG *d1) { *d0 = *d1 = 1; return 2; }
NTSTATUS MwR68Map(MW_ADAPTER *a) { return 0; }
BOOLEAN MwR68CanSet(MW_ADAPTER *a, const MW_TIMING *T) { return 0; }
NTSTATUS MwR68SignalOff(MW_ADAPTER *a) { return 0; }
void MwR68Unmap(MW_ADAPTER *a) { }
BOOLEAN MwR68Powered(MW_ADAPTER *a) { return 0; }
BOOLEAN MwR68VopReadable(MW_ADAPTER *a) { return 0; }
BOOLEAN MwR68ReadHpd(MW_ADAPTER *a, ULONG *r) { return 0; }
NTSTATUS MwR68ReadEdid(MW_ADAPTER *a, UCHAR *b, ULONG m, ULONG *l) { return 0; }
NTSTATUS MwR68ModeSet(MW_ADAPTER *a, const MW_TIMING *T, ULONG f, ULONG p) { return 0; }
NTSTATUS MwR68DsiRestore(MW_ADAPTER *a, ULONG f, ULONG p) { return 0; }
NTSTATUS MwR68PanelToVp2(MW_ADAPTER *a, ULONG f, ULONG p, BOOLEAN v) { return 0; }
ULONG MwR68VpRawStatus(MW_ADAPTER *a) { return 0; }
#ifdef FOUR
BOOLEAN MwFourFind(MW_ADAPTER *a) { NEED(!"Displays4 is off"); }
void MwOutWindow(MW_ADAPTER *a, ULONG o, ULONG w, ULONG h, ULONG p, ULONG f, BOOLEAN on) { NEED(!"Displays4 is off"); }
#endif

#include "../../drivers/maliwddm/hdmi.c"

/* Reads that follow each other, by address: C leaves open in which order
 * the arguments of one call are read, and x86 and ARM compilers differ. */
static int by_pa(const void *X, const void *Y)
{
    const OP *a = X, *b = Y;

    return a->Pa != b->Pa ? (a->Pa < b->Pa ? -1 : 1) : a->Val != b->Val ? (a->Val < b->Val ? -1 : 1) : 0;
}

static void done(const char *Name)
{
    unsigned long long h = 0xcbf29ce484222325ull;
    int w = 0;

    for (int i = 0, k; i < nop; i = k + 1) {
        for (k = i; k < nop && op[k].Op == 'R'; k++)
            ;
        qsort(op + i, (size_t)(k - i), sizeof(op[0]), by_pa);
    }
    for (int i = 0; i < nop; i++) {
        const unsigned char *b = (const unsigned char *)&op[i];
        for (unsigned k = 0; k < sizeof(OP); k++)
            h = (h ^ b[k]) * 0x100000001b3ull;
        w += op[i].Op == 'W';
        if (verbose)
            printf("%c %08x %08x %s\n", op[i].Op, op[i].Pa, op[i].Val, op[i].Name);
    }
    printf("%-28s %6d %6d %016llx\n", Name, nop, w, h);
    nop = 0;
}

static void sink(int p, const UCHAR *E)
{
    port[p].Plugged = E != NULL;
    port[p].Edid = E;
    port[p].EdidBytes = E ? 256 : 0;
    memset(port[p].Scdc, 0, sizeof(port[p].Scdc));
    port[p].Scdc[1] = 1;
}

static void edid(const char *Name)
{
    UCHAR b[MW_EDID_MAX];
    ULONG n = 0;
    NTSTATUS st = MwHdmiReadEdid(&A, b, sizeof(b), &n);

    put('S', n, (ULONG)st, NULL);
    for (ULONG i = 0; i < n; i++)
        put('E', i, b[i], NULL);
    if (n)
        MwEdidSink(b, n, &A.Hdmi.Sink);
    A.Hdmi.DeepMaxKhz = n ? MwDeepMaxKhz(b, n, A.Hdmi.Deep, 1) : 0;
    done(Name);
}

static void set(const char *Name, MW_TIMING T)
{
    char n[64];
    NTSTATUS st = MwHdmiModeSet(&A, &T, 0x40000000, T.HDisplay * 4);

    put('S', A.Hdmi.Bpc | A.Hdmi.BpcWant << 8, (ULONG)st, NULL);
    snprintf(n, sizeof(n), "%s%s", Name, NT_SUCCESS(st) ? "" : " (fails)");
    done(n);
}

static void sets(void)
{
    set("1080p60", T1080);
    set("720p60", T720);
    set("2160p30", T2160L);
    set("2160p60", T2160);
    for (int i = 0; i < 2; i++) {
        if (i)
            port[0].Scdc[0x20] = port[1].Scdc[0x20] = 0;        /* the monitor forgot */
        put('S', 0, MwHdmiScrambleCheck(&A), NULL);
        done(i ? "scrambling lost" : "scrambling fine");
    }
    A.Hdmi.Deep = MW_DEEP_ON;
    edid("EDID, 10 bits");
    set("1080p60, 10 bits", T1080);
    for (int p = 0; p < 2; p++)
        port[p].NoPll10 = 1;
    set("1080p60, back to 8", T1080);
    for (int p = 0; p < 2; p++)
        port[p].NoPll10 = 0, port[p].NoPll = 1;
    set("1080p60, no PLL", T1080);
    for (int p = 0; p < 2; p++)
        port[p].NoPll = 0, port[p].NoLanes = 1;
    set("1080p60, no lanes", T1080);
    for (int p = 0; p < 2; p++)
        port[p].NoLanes = 0, port[p].Plugged = 0;
    set("2160p60, unplugged", T2160);
    edid("EDID, unplugged");
    A.Hdmi.Audio = FALSE;
    A.Hdmi.Diag = 1;
    set("1080p60, bars, no audio", T1080);
    A.Hdmi.Audio = TRUE;
    A.Hdmi.Diag = 0;
    A.Hdmi.Deep = 0;
    MwHdmiDdcReset(&A);
    done("DDC reset");
    put('S', 0, MwHdmiVpRawStatus(&A), NULL);
    done("raw status");
}

static void common(void)
{
    A.Hdmi.Audio = TRUE;
    A.Hdmi.ScrambleSetting = TRUE;
    A.Hdmi.Bpc = A.Hdmi.BpcWant = 8;
}

static void rk3576(void)
{
    MW_HDMI *H = &A.Hdmi;
    ULONG raw;

    world(0);
    memset(&A, 0, sizeof(A));
    common();
    sink(0, hf);
    put('S', 0, (ULONG)MwHdmiMap(&A), NULL);
    for (H->Source = 0; H->Source < 3; H->Source++)
        put('S', 0, MwHdmiReadHpd(&A, &raw), NULL);
    H->Source = 0;
    done("RK3576: map, HPD");
    edid("EDID");
    sets();
    sink(0, plain);
    edid("EDID, no SCDC");
    set("2160p60 without SCDC", T2160);
    set("1080p60 without SCDC", T1080);
    H->Panel = timing(800, 1280, 67000, 20, 20, 880, 16, 4, 1316, 0);
    H->HavePanel = TRUE;
    put('S', 0, (ULONG)MwHdmiDsiRestore(&A, 0x50000000, 3200), NULL);
    done("panel on VP0");
    put('S', 0, (ULONG)MwHdmiPanelToVp2(&A, 0x50000000, 3200, TRUE), NULL);
    H->PanelVp = MW_PANEL_VP2;
    done("panel to VP2");
    set("1080p60 next to it", T1080);
    MwHdmiVp2Park(&A);
    done("VP2 parked");
    port[0].Silent = 1;
    edid("EDID, no answer");
    MwHdmiUnmap(&A);
}

/* What edk2-rk3588 leaves: Kind 0 the panel, 1 HDMI0, 2 HDMI1, on VP2. */
static void firmware(int Kind)
{
    const ULONG vop = 0xFDD90000, vp = vop + 0xE00, w = vop + 0x1C00;

    *reg(vop + 0x28) = Kind == 0 ? 1u << 6 : Kind == 1 ? (1u << 3 | 2u << 16) : (1u << 5 | 2u << 18);
    *reg(vop + 0x2C) = 0x100;
    *reg(vop + 0x600) = 1u << 28;
    *reg(vop + 0x604) = 0x76543210;
    *reg(vop + 0x608) = 0xA5A47738;
    *reg(vp) = 0x00010000;
    *reg(vp + 4) = 0x10;
    *reg(vp + 8) = 0x00640100;
    *reg(vp + 0xC) = 1;
    *reg(vp + 0x48) = 880u << 16 | 20;
    *reg(vp + 0x4C) = 40u << 16 | 840;
    *reg(vp + 0x50) = 1316u << 16 | 4;
    *reg(vp + 0x54) = 20u << 16 | 1300;
    *reg(w + 0x10) = 1;
    *reg(w + 0x14) = 0x50000000;
    *reg(w + 0x1C) = 800;
}

static void rk3588(int Kind, int Extend)
{
    MW_HDMI *H = &A.Hdmi;
    char n[64];
    ULONG raw;

    world(1);
    firmware(Kind);
    memset(&A, 0, sizeof(A));
    A.Gpu.Soc = &Soc88;
    A.Fb.PhysicAddress.LowPart = 0x50000000;
    A.TimingPixelRate = 67000000;
    common();
    sink(Kind == 1 ? 0 : 1, hf);
    put('S', 0, MwR88Settings(&A, 3), NULL);
    put('S', 0, (ULONG)MwHdmiMap(&A), NULL);
    NEED(H->R88);
    if (Extend) {
        NEED(H->R88DualWhy == 0);
        H->R88HdmiVp = R88H_EXT_VP;
        H->Sources = 2;
        H->PanelVp = MW_PANEL_VP2;
    }
    for (H->Source = 0; H->Source < 3; H->Source++)
        put('S', 0, MwHdmiReadHpd(&A, &raw), NULL);
    H->Source = 0;
    put('S', 0, MwHdmiVopReadable(&A), NULL);
    snprintf(n, sizeof(n), "RK3588 boot %d, extend %d", Kind, Extend);
    done(n);
    *reg(0xFD7C0000 + 0x800 + 59 * 4) = 1;                      /* a gate closed */
    edid("EDID");
    sets();
    MwR88Readback(&A, L"Chk1");
    done("readback");
    if (Kind == 0) {
        MW_R88_SCL s;
        put('S', 0, (ULONG)MwHdmiPanelToVp2(&A, 0, 0, FALSE), NULL);
        MwR88CloneWin(&A, MW_DUAL_HDMI, NULL, 1920, 1080, 0x40000000, 7680);
        if (MwR88CloneScale(1280, 800, 1920, 1080, &s))
            MwR88CloneWin(&A, MW_DUAL_HDMI, &s, 1280, 800, 0x40000000, 5120);
        MwR88PanelWindow(&A, FALSE);
        done("windows");
        put('S', 0, (ULONG)MwHdmiDsiRestore(&A, 0x50000000, 3200), NULL);
        done("back to the panel");
    }
    /* The monitor moves to the other port. */
    sink(H->R88Port, NULL);
    sink(H->R88Port ^ 1, plain);
    put('S', 0, raw = MwR88PortWanted(&A), NULL);
    MwR88UsePort(&A, raw);
    done("the other port");
    edid("EDID");
    set("1080p60", T1080);
    set("720p60", T720);
    vp_silent[0] = vp_silent[2] = 1;
    set("1080p60, no hold", T1080);
    MwHdmiUnmap(&A);
}

int main(int argc, char **argv)
{
    verbose = argc > 1 && !strcmp(argv[1], "-v");
    edid_make(hf, 1, 1);
    edid_make(plain, 2, 0);
    rk3576();
    rk3588(0, 1);
    rk3588(0, 0);
    rk3588(1, 0);
    rk3588(2, 0);
    return 0;
}
