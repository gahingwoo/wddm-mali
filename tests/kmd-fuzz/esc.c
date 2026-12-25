// SPDX-License-Identifier: GPL-2.0
/*
 * Every escape of maliwddm (MW_ESCAPE_*) on the host: MwEscape and the
 * handlers behind it are the driver's own functions, cut out of its files
 * by the Makefile (cut.py) or built whole (hitch.c, vdecexport.c,
 * vdecproxy.c), over the mock WDK in wdk/. Around them two processes with a
 * device each, four allocations, a decoder's driver that answers anything,
 * and an administrator who comes and goes.
 *
 * Beside what ASan and UBSan see, after every escape: no lock is held, no
 * allocation is still pinned, no answer names the driver's memory, and a
 * caller who is not an administrator has changed no clock, no setting, no
 * scan-out and no recorder.
 *
 * As the fuzzer's entry (esc-fuzz, esc-replay), or with ESC_TEST a sweep of
 * every code, operation and length (esc-test).
 */
#include <stdio.h>
#include <stdlib.h>
#include "../../drivers/maliwddm/maliwddm.h"
#include "../../drivers/maliwddm/wddm2.h"
#include "../../video/vdpu383/vdpu383_ioctl.h"
#include "../../video/vdec_kmd.h"
#include "../../video/vdpu383/vdpu383_import.h"
#include "shape.h"
#include "esc.h"

#define NEED(c) do { if (!(c)) { fprintf(stderr, "esc: %s:%d: %s\n", __FILE__, __LINE__, #c); abort(); } } while (0)

/* ---- the world ---- */

static MW_ADAPTER A;
static MW_DEVICE devs[2];
static MW_ALLOCATION allocs[4];
static MDL mdls[4];
static int alloc_pid[4], alloc_gone[4];
static ULONG vop[0x8000 / 4], page[PAGE_SIZE / 4], tables[PAGE_SIZE / 4];
static LONGLONG now;
static int pid, admin;
static ULONG settings;          /* a bit for each setting that is not its default */
static unsigned locks, pool_live, files_open, maps_live, irps, registered;
static unsigned set_writes, clk_writes, traces;     /* what only an administrator may cause */
static struct { void *p; size_t n; } pool[4096];
static unsigned npool;

#define SOC(id, caps) { .Id = (id), .Name = L"", .Caps = (caps) }
static const MK_SOC socs[3] = {
    SOC(MK_SOC_RK3576, MK_SOC_CAP_RK3576_DISPLAY | MK_SOC_CAP_RK3576_GPUCLK | MK_SOC_CAP_VDPU383),
    SOC(MK_SOC_RK3566, MK_SOC_CAP_RK3568_DISPLAY),
    SOC(MK_SOC_RK3588, MK_SOC_CAP_CSF | MK_SOC_CAP_VDPU381),
};

/* ---- the WDK ---- */

void MkLock(int *Held) { NEED(!*Held); *Held = 1; locks++; }
void MkUnlock(int *Held) { NEED(*Held); *Held = 0; locks--; }

void KeInitializeEvent(PKEVENT e, int type, BOOLEAN state) { e->Signalled = state; e->Auto = type == SynchronizationEvent; }
LONG KeSetEvent(PKEVENT e, LONG incr, BOOLEAN wait) { (void)incr; (void)wait; e->Signalled = 1; return 0; }

NTSTATUS KeWaitForSingleObject(PVOID obj, int reason, int mode, BOOLEAN alertable, PLARGE_INTEGER timeout)
{
    PKEVENT e = obj;

    (void)reason; (void)mode; (void)alertable; (void)timeout;
    NEED(e->Signalled);         /* nobody else will set it */
    if (e->Auto)
        e->Signalled = 0;
    return STATUS_SUCCESS;
}

NTSTATUS KeDelayExecutionThread(int mode, BOOLEAN alertable, PLARGE_INTEGER t)
{
    (void)mode; (void)alertable;
    now += -t->QuadPart;
    return STATUS_SUCCESS;
}

void ExInitializeRundownProtection(EX_RUNDOWN_REF *r) { r->N = r->Down = 0; }
BOOLEAN ExAcquireRundownProtection(EX_RUNDOWN_REF *r) { if (r->Down) return FALSE; r->N++; return TRUE; }
void ExReleaseRundownProtection(EX_RUNDOWN_REF *r) { NEED(r->N > 0); r->N--; }
void ExWaitForRundownProtectionRelease(EX_RUNDOWN_REF *r) { NEED(r->N == 0); r->Down = 1; }

LARGE_INTEGER KeQueryPerformanceCounter(PLARGE_INTEGER hz)
{
    LARGE_INTEGER t;

    if (hz)
        hz->QuadPart = 24000000;
    t.QuadPart = ++now;
    return t;
}

ULONG64 KeQueryInterruptTime(void) { return (ULONG64)++now; }
HANDLE PsGetCurrentProcessId(void) { return (HANDLE)(ULONG_PTR)pid; }

PVOID ExAllocatePool2(ULONG flags, SIZE_T size, ULONG tag)
{
    void *p = size <= 64u << 20 ? calloc(1, size ? size : 1) : NULL;

    (void)flags; (void)tag;
    if (p) {
        NEED(npool < 4096);
        pool[npool].p = p;
        pool[npool++].n = size;
        pool_live++;
    }
    return p;
}

void ExFreePoolWithTag(PVOID p, ULONG tag)
{
    unsigned i;

    (void)tag;
    for (i = npool; i > 0 && pool[i - 1].p != p; i--)
        ;
    NEED(i > 0);
    pool[i - 1] = pool[--npool];
    pool_live--;
    free(p);
}

PVOID MmMapIoSpaceEx(PHYSICAL_ADDRESS pa, SIZE_T n, ULONG prot)
{
    (void)pa; (void)prot;
    NEED(n <= PAGE_SIZE);
    maps_live++;
    return page;
}

void MmUnmapIoSpace(PVOID va, SIZE_T n) { (void)n; NEED(va == page); maps_live--; }

/* The decoder's driver. */
static DEVICE_OBJECT decoder_dev = { 1 };
static PVOID file_type;
PVOID *IoFileObjectType = &file_type;
static uint8_t answer;          /* what the next call of it says */
static ULONG64 last_token;      /* of the last export */

NTSTATUS ZwCreateFile(HANDLE *h, ULONG access, OBJECT_ATTRIBUTES *oa, IO_STATUS_BLOCK *io, PVOID size, ULONG attr,
                      ULONG share, ULONG disposition, ULONG options, PVOID ea, ULONG ealen)
{
    PFILE_OBJECT f;

    (void)access; (void)oa; (void)io; (void)size; (void)attr; (void)share; (void)disposition; (void)options;
    (void)ea; (void)ealen;
    if (answer == 0xff)
        return STATUS_NOT_FOUND;
    f = calloc(1, sizeof(*f));
    NEED(f);
    f->Open = f->Refs = 1;
    files_open++;
    *h = f;
    return STATUS_SUCCESS;
}

static void file_put(PFILE_OBJECT f)
{
    if (--f->Refs == 0) {
        files_open--;
        free(f);
    }
}

NTSTATUS ZwClose(HANDLE h) { NEED(((PFILE_OBJECT)h)->Open); ((PFILE_OBJECT)h)->Open = 0; file_put(h); return 0; }

NTSTATUS ObReferenceObjectByHandle(HANDLE h, ULONG access, PVOID type, int mode, PVOID *obj, PVOID info)
{
    (void)access; (void)type; (void)mode; (void)info;
    if (answer == 0xfe)
        return STATUS_INVALID_HANDLE;
    ((PFILE_OBJECT)h)->Refs++;
    *obj = h;
    return STATUS_SUCCESS;
}

static int callback_object;
void ObDereferenceObject(PVOID obj) { if (obj != &callback_object) file_put(obj); }
PDEVICE_OBJECT IoGetRelatedDeviceObject(PFILE_OBJECT fo) { NEED(fo->Open); return &decoder_dev; }

PIRP IoAllocateIrp(int stack, BOOLEAN quota)
{
    (void)stack; (void)quota;
    if (answer == 0xfd)
        return NULL;
    irps++;
    return calloc(1, sizeof(IRP));
}

void IoFreeIrp(PIRP irp) { irps--; free(irp); }

NTSTATUS IoCallDriver(PDEVICE_OBJECT dev, PIRP irp)
{
    ULONG code = irp->Next.Parameters.DeviceIoControl.IoControlCode, i;
    ULONG in = irp->Next.Parameters.DeviceIoControl.InputBufferLength;
    ULONG out = irp->Next.Parameters.DeviceIoControl.OutputBufferLength;
    unsigned want_in, want_out;
    uint8_t *b = irp->AssociatedIrp.SystemBuffer, sum = 0;

    NEED(dev == &decoder_dev && irp->Next.FileObject->Open);
    NEED(v383_session_ioctl_ok(code) && v383_session_sizes(code, &want_in, &want_out));
    NEED(in == want_in && out == want_out);
    if (code == IOCTL_VDPU383_RUN)
        NEED(((VDPU383_RUN_IN *)(void *)b)->timeout_ms <= V383_SESSION_TIMEOUT_MS);
    for (i = 0; i < in; i++)
        sum ^= b[i];
    memset(b, sum ^ answer, out);
    irp->IoStatus.Status = answer & 1 ? STATUS_UNSUCCESSFUL : STATUS_SUCCESS;
    /* a driver may say what it likes */
    irp->IoStatus.Information = answer & 2 ? out + answer : answer & 4 ? 0xffffffffu : out;
    (void)irp->Done(dev, irp, irp->DoneContext);
    return irp->IoStatus.Status;
}

static CALLBACK_FUNCTION *importer_call;
static PVOID importer_context;
NTSTATUS ExCreateCallback(PVOID *cb, OBJECT_ATTRIBUTES *oa, BOOLEAN create, BOOLEAN multiple)
{
    (void)oa; (void)create; (void)multiple;
    *cb = &callback_object;
    return STATUS_SUCCESS;
}
PVOID ExRegisterCallback(PVOID cb, CALLBACK_FUNCTION *f, PVOID context)
{
    importer_call = f;
    importer_context = context;
    registered++;
    return cb;
}
void ExUnregisterCallback(PVOID reg) { NEED(reg == &callback_object); registered--; importer_call = NULL; }

/* ---- the rest of the driver ---- */

volatile unsigned char MwStage[MW_ST_COUNT];
MW2_PLAN MwPlan;
ULONG MwWddmVersion = 0x2000;

void MwLog(MW_ADAPTER *a, PCWSTR Name, ULONG Value) { (void)a; (void)Name; (void)Value; }
ULONG64 MkGpuTimestamp(MK_GPU *g) { static ULONG64 t; (void)g; return ++t; }
LONG MwLogBegin(void) { return 0; }
void MwLogEnd(MW_ADAPTER *a, LONG Token, BOOLEAN Flush) { (void)a; (void)Token; (void)Flush; }
void MwBc(PCSTR Fmt, ...) { (void)Fmt; }

ULONG MwSetting(MW_ADAPTER *a, PCWSTR Name, ULONG Default)
{
    unsigned h = 0;

    (void)a;
    while (*Name)
        h = h * 31 + (unsigned)*Name++;
    return settings >> (h % 32) & 1 ? !Default : Default;
}
void MwSetSetting(MW_ADAPTER *a, PCWSTR Name, ULONG Value) { (void)a; (void)Name; (void)Value; set_writes++; }
ULONG MwUmdVideo(MW_ADAPTER *a) { return MwSetting(a, L"UmdVideo", 1); }
ULONG MwUmdVideoZeroCopy(MW_ADAPTER *a) { return MwSetting(a, L"UmdVideoZeroCopy", 1); }

static NTSTATUS GpuClkWrite(MW_ADAPTER *a, ULONG Parent, ULONG Div)
{
    clk_writes++;
    if (Parent > 7 || Div < 1 || Div > 32)
        return STATUS_INVALID_PARAMETER;
    a->GpuClk = Parent << 8 | Div;
    return STATUS_SUCCESS;
}
static ULONG GpuAllowedHz(MW_ADAPTER *a) { (void)a; return 594000000u; }
static ULONG GpuRequiredUv(MW_ADAPTER *a, ULONG Hz) { (void)a; return Hz / 1000; }
static void GpuClkRead(mw_u32 *Raw, mw_u32 *Hz) { *Raw = *Hz = 0; }
static void DeferQueue(MW_ADAPTER *a, LONG Why) { (void)a; (void)Why; }
static void StatsTrace(MW_ADAPTER *a) { (void)a; traces++; }
static BOOLEAN CallerIsAdmin(void) { return (BOOLEAN)admin; }
static BOOLEAN Synchronize(MW_ADAPTER *a, BOOLEAN (*Routine)(PVOID), PVOID Context) { (void)a; return Routine(Context); }

/* dxgkrnl knows a handle in the process that has it. */
MW_ALLOCATION *MwAllocPinHandle(MW_ADAPTER *a, D3DKMT_HANDLE H)
{
    (void)a;
    if (H < 1 || H > 4 || alloc_gone[H - 1] || !(alloc_pid[H - 1] & 1 << pid))
        return NULL;
    allocs[H - 1].Pins++;
    return &allocs[H - 1];
}
void MwAllocUnpin(MW_ALLOCATION *P) { NEED(P->Pins > 0); P->Pins--; }

ULONG MwCsfGpuId(const MW_CSF *C) { return C ? 0xa8670005u : 0; }
ULONG64 MwCsfShaderPresent(const MW_CSF *C) { return C ? 0x50005 : 0; }
ULONG MwCsfBusy(MW_CSF *C) { (void)C; return 0; }
ULONG64 MwCsfBusyTime(MW_CSF *C) { (void)C; return 0; }
NTSTATUS MwCsfProbePrimary(MW_ADAPTER *a, MW_CSF_PROBE_DATA *D) { (void)a; memset(D, 0, sizeof(*D)); return 0; }

void MwScanToFb(MW_ADAPTER *a) { a->ScanShowing = FALSE; }
void MwScan2ToFb(MW_ADAPTER *a) { (void)a; }
/* The check of the RK3566's scan-out itself is in tests/rk3568-host. Here:
 * held once, let go once, and nothing switched outside of it. */
static void R68MmuHold(MW_ADAPTER *a, BOOLEAN on)
{
    if (!a->Hdmi.R68)
        return;
    NEED(a->Hdmi.R68MmuBusy != on);
    a->Hdmi.R68MmuBusy = on;
}
static mwh_u32 r68_rd(void *Ctx, mwh_u32 Off) { NEED(Off < sizeof(vop)); return ((ULONG *)Ctx)[Off / 4]; }
static void r68_wr(void *Ctx, mwh_u32 Off, mwh_u32 Val) { NEED(Off < sizeof(vop) && A.Hdmi.R68MmuBusy); ((ULONG *)Ctx)[Off / 4] = Val; }
static void r68_us(void *Ctx, mwh_u32 Us) { (void)Ctx; now += Us; }
MW_R68_IO MwR68Io(PUCHAR Vop) { MW_R68_IO io = { Vop, r68_rd, r68_wr, r68_us }; return io; }

#include "esc.inc"

/* ---- escapes ---- */

static NO_COVERAGE void check(const void *b, const void *was, size_t len)
{
    size_t i = 0;
    uint64_t v;
    unsigned k;

    NEED(locks == 0 && maps_live == 0 && irps == 0 && !A.Hdmi.R68MmuBusy);
    for (k = 0; k < 4; k++)
        NEED(allocs[k].Pins == 0);
    if (A.Csf && EscCsfError(A.Csf)) {
        fprintf(stderr, "esc: %s\n", EscCsfError(A.Csf));
        abort();
    }
    NEED(A.CsfRun.N == 0);
    while (shape_word(b, was, len, &i, &v)) {
        NEED(!(v >= (ULONG64)(uintptr_t)&A && v < (ULONG64)(uintptr_t)(&A + 1)));
        NEED(!(v >= (ULONG64)(uintptr_t)allocs && v < (ULONG64)(uintptr_t)(allocs + 4)));
        NEED(!(v >= (ULONG64)(uintptr_t)devs && v < (ULONG64)(uintptr_t)(devs + 2)));
        for (k = 0; k < npool; k++)
            NEED(!(v >= (ULONG64)(uintptr_t)pool[k].p && v < (ULONG64)(uintptr_t)pool[k].p + pool[k].n));
        NEED(!A.Csf || !EscCsfOwns(A.Csf, v));
    }
}

/* The escape as dxgkrnl hands it over: the program's bytes in memory of
 * exactly their length. */
static NTSTATUS escape(const void *bytes, size_t len, int dev)
{
    DXGKARG_ESCAPE e;
    uint8_t *b = malloc(len ? len : 1);
    unsigned sets = set_writes, clks = clk_writes, tr = traces;
    LONG on = A.ScanOn;
    BOOLEAN paging = A.ScanPaging;
    MW_HITCH *hitch = MwHitchOn;
    ULONG clk = A.GpuClk;
    NTSTATUS st;

    NEED(b);
    memcpy(b, bytes, len);
    memset(&e, 0, sizeof(e));
    e.hDevice = dev ? &devs[pid - 1] : NULL;        /* a program names its own device */
    e.pPrivateDriverData = b;
    e.PrivateDriverDataSize = (UINT)len;
    st = MwEscape(&A, &e);
    check(b, bytes, len);
    if (!admin) {
        NEED(sets == set_writes && clks == clk_writes && tr == traces && clk == A.GpuClk);
        NEED(on == A.ScanOn && paging == A.ScanPaging && hitch == MwHitchOn);
        if (len >= sizeof(MW_ESCAPE_SCANOUT_DATA) && *(mw_u32 *)(void *)b == MW_ESCAPE_SCANOUT && NT_SUCCESS(st))
            NEED(((MW_ESCAPE_SCANOUT_DATA *)(void *)b)->FbPa == 0);
    }
    if (NT_SUCCESS(st) && *(mw_u32 *)(void *)b == MW_ESCAPE_VDEC_EXPORT)
        last_token = ((MW_ESCAPE_VDEC_EXPORT_DATA *)(void *)b)->Token;
    free(b);
    return st;
}

static void world(unsigned chip, ULONG set, unsigned how)
{
    unsigned i, k;

    memset(&A, 0, sizeof(A));
    memset(devs, 0, sizeof(devs));
    memset(allocs, 0, sizeof(allocs));
    memset(alloc_gone, 0, sizeof(alloc_gone));
    memset(vop, 0, sizeof(vop));
    settings = set;
    now = 1000000000;
    pid = 1;
    admin = 0;
    answer = 0;
    last_token = 0;
    A.Gpu.Soc = &socs[chip % 3];
    A.GpuUp = (BOOLEAN)!(how & 1);
    A.PerfHz = how & 2 ? 0 : 24000000;
    A.VopVa = (PUCHAR)vop;
    A.VopMmu0 = 0x7e00;
    A.VopMmu1 = 0x7f00;
    A.ScanTables = tables;
    A.ScanTablesPa.QuadPart = 0x40000000;
    A.ScanReady = (BOOLEAN)!(how & 4);
    A.Hdmi.R68 = (BOOLEAN)(chip % 3 == 1);
    A.Fb.PhysicAddress.QuadPart = 0xf0000000;
    A.TsadcVa = how & 8 ? (PUCHAR)page : NULL;
    A.JobTicks = ~0ull;         /* sums that are far along */
    A.JobMaxTicks = ~0ull;
    MwVdecInit(&A);
    MwVdecStart(&A);
    for (i = 0; i < 2; i++) {
        devs[i].Adapter = &A;
        devs[i].Pid = i + 1;
        devs[i].HighPriority = (BOOLEAN)i;
    }
    for (i = 0; i < 4; i++) {
        allocs[i].Pages = 1u << (2 * i);
        allocs[i].Size = (SIZE_T)allocs[i].Pages << PAGE_SHIFT;
        allocs[i].GpuVa = 0x2000000 + i * 0x100000ull;
        allocs[i].Mapped = TRUE;
        allocs[i].Mdl = &mdls[i];
        allocs[i].MdlPage = i;
        allocs[i].MdlPages = allocs[i].Pages;
        for (k = 0; k < 128; k++)
            mdls[i].Pfn[k] = 0x80000 + i * 0x1000 + k;
        alloc_pid[i] = i == 0 ? 2 : i == 1 ? 4 : 6;     /* the first process, the second, both */
    }
    if (chip % 3 == 2 && !(how & 1)) {
        A.Csf = EscCsfStart(how >> 4);
        A.DeskNode = (BOOLEAN)(how >> 6 & 1);
        A.Afbc.Ready = TRUE;
        A.Afbc.Offer = how >> 5 & 1;
        A.ScanSlotBytes = 16u << 20;
    }
}

static void world_end(void)
{
    MW_CSF *c = A.Csf;

    pid = 1;
    MwVdecKmdDeviceGone(&devs[0]);
    MwVdecKmdDeviceGone(&devs[1]);
    MwVdecStop(&A);
    if (c) {
        A.Csf = NULL;
        EscCsfStop(c);
    }
    MwHitchFree();
    NEED(locks == 0 && maps_live == 0 && irps == 0 && files_open == 0 && registered == 0);
    if (pool_live) {
        fprintf(stderr, "esc: %u pool allocations left\n", pool_live);
        abort();
    }
}

static const struct { mw_u32 code; size_t size; } kinds[] = {
    { MW_ESCAPE_ALLOC_INFO, sizeof(MW_ESCAPE_ALLOC_INFO_DATA) },
    { MW_ESCAPE_GPU_INFO, sizeof(MW_ESCAPE_GPU_INFO_DATA) },
    { MW_ESCAPE_STATS, sizeof(MW_ESCAPE_STATS_DATA) },
    { MW_ESCAPE_SCANOUT, sizeof(MW_ESCAPE_SCANOUT_DATA) },
    { MW_ESCAPE_MEMORY, sizeof(MW_ESCAPE_MEMORY_DATA) },
    { MW_ESCAPE_UMDMEM, sizeof(MW_ESCAPE_UMDMEM_DATA) },
    { MW_ESCAPE_GPUCLK, sizeof(MW_ESCAPE_GPUCLK_DATA) },
    { MW_ESCAPE_UMD, sizeof(MW_ESCAPE_UMD_DATA) },
    { MW_ESCAPE_WDDM, sizeof(MW_ESCAPE_WDDM_DATA) },
    { MW_ESCAPE_VDEC_EXPORT, sizeof(MW_ESCAPE_VDEC_EXPORT_DATA) },
    { MW_ESCAPE_VDEC_CALL, sizeof(VDEC_KMD_CALL) },
    { MW_ESCAPE_CSF, sizeof(MW_ESCAPE_CSF_DATA) + sizeof(MW_CSF_PROBE_DATA) },
    { MW_ESCAPE_HITCH, sizeof(MW_ESCAPE_HITCH_DATA) },
    { MW_ESCAPE_PERF, sizeof(MW_ESCAPE_PERF_DATA) },
    { MW_ESCAPE_AFBC, sizeof(MW_ESCAPE_AFBC_DATA) },
    { 0x7fffffff, 64 },
};
#define KINDS (sizeof(kinds) / sizeof(kinds[0]))

/* The decoder's calls a session may make. */
static ULONG vdec_code(uint8_t c)
{
    static const ULONG v[] = { VDEC_KMD_PROBE, IOCTL_VDPU383_GET_INFO, IOCTL_VDPU383_RUN, IOCTL_VDPU383_READ_REGS,
                               IOCTL_VDPU383_WARMUP, IOCTL_VDPU383_IMPORT };

    return v[c % (sizeof(v) / sizeof(v[0]))];
}

#ifdef ESC_TEST

/* Every code, every length around and inside its struct, every operation,
 * with and without a device, as anybody and as an administrator. */
int main(void)
{
    static uint8_t b[32768];
    unsigned long n = 0;
    unsigned chip, k, op, who, fill;
    size_t len;

    for (chip = 0; chip < 3; chip++) {
        world(chip, 0, 0x30);
        for (k = 0; k < KINDS; k++) {
            size_t top = kinds[k].size + 24, step = kinds[k].size > 1024 ? 20 : 1;

            NEED(top <= sizeof(b));
            for (fill = 0; fill < 256; fill += 255)
                for (who = 0; who < 4; who++)
                    for (op = 0; op < 8; op++)
                        for (len = 0; len <= top; len += len + 64 > kinds[k].size ? 1 : step) {
                            memset(b, (int)fill, len);
                            if (len >= 4)
                                memcpy(b, &kinds[k].code, 4);
                            if (len >= 8)
                                memcpy(b + 4, &op, 4);
                            admin = who >> 1;
                            pid = 1 + (int)(op & 1);
                            (void)escape(b, len, who & 1);
                            n++;
                        }
        }
        /* The older, shorter forms of a call that has grown: what fits is
         * answered, and nothing behind it is touched (ASan). */
        for (len = MW_ESCAPE_GPUCLK_V1_SIZE; len <= sizeof(MW_ESCAPE_GPUCLK_DATA); len++) {
            memset(b, 0, len);
            *(mw_u32 *)(void *)b = MW_ESCAPE_GPUCLK;
            admin = 0;
            NEED(NT_SUCCESS(escape(b, len, 0)));
        }
        /* What a process reported before it ended is still there, and another
         * in its place starts from nothing. */
        {
            static MW_ESCAPE_UMDMEM_DATA u;

            memset(&A.UmdMem, 0, sizeof(A.UmdMem));
            memset(&A.UmdMemKept, 0, sizeof(A.UmdMemKept));
            for (pid = 1; pid < 40; pid++) {
                memset(&u, 0, sizeof(u));
                u.Code = MW_ESCAPE_UMDMEM;
                u.Put = 1;
                u.Now.NoRoom = pid == 1 ? 3 : 0;
                u.Now.NoRoomBytes = 4096;
                u.Now.Errors = pid == 2;
                u.Now.LastError = 0x8007000e;
                NEED(NT_SUCCESS(escape(&u, MW_ESCAPE_UMDMEM_PUT_SIZE, 0)));
                NEED(NT_SUCCESS(escape(&u, MW_ESCAPE_UMDMEM_PUT_SIZE, 0)));     /* the same again: no more */
            }
            pid = 1;
            u.Put = 0;
            NEED(NT_SUCCESS(MwEscapeUmdMem(&A, &u, sizeof(u))));    /* escape() keeps its answer */
            NEED(u.Procs == MW_UMDMEM_PROCS && u.Kept.NoRoom == 3 && u.Kept.NoRoomPid == 1);
            NEED(u.Kept.NoRoomBytes == 4096 && u.Kept.Errors == 1 && u.Kept.ErrorPid == 2);
            NEED(u.Kept.LastError == 0x8007000e);
        }
        world_end();
    }
    printf("%lu escapes of every kind and length: no fault\n", n);
    return 0;
}

#else

static VOID revoked(PVOID Context, ULONG64 Cookie) { (void)Context; NEED(Cookie == 7); }

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    static uint8_t b[32768];
    struct in in = { data, size };
    uint8_t chip = get8(&in), how = get8(&in);
    unsigned steps = 0;

    world(chip, get32(&in), how);
    while (in.n && steps++ < 256) {
        uint8_t op = get8(&in), w = get8(&in);

        if (op < 0xc0) {
            unsigned k = op % KINDS;
            size_t n = get16(&in) & 0x1ff, len;
            uint8_t c = get8(&in);

            memset(b, 0, kinds[k].size + 512);
            /* the program's words, all over the struct */
            for (len = 4; len < 4 + n && len < kinds[k].size && in.n; len++)
                b[len] = get8(&in);
            memcpy(b, &kinds[k].code, 4);
            if (w < 0xe0) {
                mw_u32 what = w & 7;

                memcpy(b + 4, &what, 4);
            }
            len = c < 0xa0 ? kinds[k].size : c < 0xd0 ? kinds[k].size + (c & 63) :
                  (size_t)get16(&in) % (kinds[k].size + 32);
            if (kinds[k].code == MW_ESCAPE_ALLOC_INFO || kinds[k].code == MW_ESCAPE_VDEC_EXPORT)
                b[4] = (uint8_t)(w % 6);
            if (kinds[k].code == MW_ESCAPE_VDEC_CALL && w < 0xe0) {
                VDEC_KMD_CALL *v = (VDEC_KMD_CALL *)(void *)b;
                unsigned i = 0, o = 0;

                v->Version = 1 + (w >> 3 & 1);
                v->Ioctl = vdec_code(w & 7);
                (void)v383_session_sizes(v->Ioctl, &i, &o);
                v->InSize = i;
                v->OutSize = o;
            }
            if (kinds[k].code == MW_ESCAPE_CSF && (w & 7) == MW_CSF_OP_DRM && w < 0xe0) {
                MW_ESCAPE_CSF_DATA *d = (MW_ESCAPE_CSF_DATA *)(void *)b;
                size_t used = in.n < 96 ? in.n : 96;
                ULONG nr = 0;

                memset(d + 1, 0, 2048);
                len = EscCsfRequest(in.p, used, (uint8_t *)(d + 1), 2048, &nr);
                in.p += used;
                in.n -= used;
                d->Nr = nr;
                d->Size = (mw_u32)len + (w & 0x80 ? w & 0x18 : 0);
                len += sizeof(*d);
            }
            (void)escape(b, len, c & 1);
            continue;
        }
        switch (op & 15) {
        case 0:
            pid = 1 + (w & 1);
            break;
        case 1:
            admin = w & 1;
            break;
        case 2:
            MwVdecKmdDeviceGone(&devs[w & 1]);
            break;
        case 3:                 /* VidMm takes the pages, or gives them */
            allocs[w & 3].Mapped = (BOOLEAN)(w >> 2 & 1);
            allocs[w & 3].MdlPages = w & 8 ? 1 : allocs[w & 3].Pages;
            MwVdecGone(&A, &allocs[w & 3], MW_VDEC_GONE_UNMAP);
            break;
        case 4:
            MwVdecGone(&A, &allocs[w & 3], MW_VDEC_GONE_DESTROY);
            alloc_gone[w & 3] = w >> 2 & 1;
            break;
        case 5:
        case 6: {
            static PFN_NUMBER pfns[128];
            VDPU383_IMPORT_REQUEST r = { 0 };

            if (!importer_call)
                break;
            r.Version = w >= 0xf0 ? w : VDPU383_IMPORT_VERSION;
            r.Size = w >= 0xe8 && w < 0xf0 ? 8 : sizeof(r);
            r.Token = last_token;
            r.ProcessId = (HANDLE)(ULONG_PTR)pid;
            r.Cookie = 7;
            r.Revoke = revoked;
            r.Pfns = pfns;
            r.MaxPages = w & 1 ? 128 : w & 2 ? 4 : 0;
            importer_call(importer_context, &r, (PVOID)(ULONG_PTR)((op & 15) == 5 ? 1 : 2));
            check(NULL, NULL, 0);
            break;
        }
        case 7:
            answer = w;
            break;
        case 8:
            now += (LONGLONG)w << (get8(&in) & 31);
            break;
        case 9:
            if (A.Csf) {
                size_t used = in.n < 8 ? in.n : 8;

                EscCsfWork(A.Csf, in.p, used);
                in.p += used;
                in.n -= used;
            }
            break;
        case 10:                /* the adapter stops and starts */
            MwVdecStop(&A);
            MwVdecStart(&A);
            break;
        case 11:
            vop[(w & 1 ? 0x7f04 : 0x7e04) / 4] = w >> 1;    /* the IOMMU's status */
            break;
        default:
            break;
        }
        check(NULL, NULL, 0);
    }
    world_end();
    return 0;
}
#endif
